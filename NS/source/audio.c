// MuMu TV - 流式音频实现(libaudren + 后台线程)
// 缓冲结构对标 averne/mpv 的 audio/out/ao_hos.c(Switch 上已知可用的 audren 输出):
//   - 一整块按页对齐的 mempool, 每个 wavebuf 用 data_raw=pool 基址 + start/end_sample_offset 切片
//   - 多个缓冲(NBUF), 找 Done/Free 的槽填数据后 AddWaveBuf, 每步检查 audrvUpdate 返回值
#include "audio.h"
#include "log.h"
#include <switch.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <malloc.h>

#define ARATE       48000
#define ACH         2
#define FRAMESZ     (ACH * 2)            // 每样本字节数(stereo s16)
#define NBUF        8                    // 缓冲槽数
#define NBUF_SAMP   1024                 // 每槽样本数 ~21ms
#define SLOT_BYTES  (NBUF_SAMP * FRAMESZ)
#define RING_FRAMES (ARATE * 2)          // 2 秒
#define RING_BYTES  (RING_FRAMES * ACH * 2)
// mempool 大小必须按页(0x1000)对齐, 否则 audren 映射失败 -> voice 卡住不推进 -> 无声
#define POOL_BYTES  (((NBUF * SLOT_BYTES) + 0xFFF) & ~0xFFF)

static int      g_run = 0, g_ok = 0;
static volatile float g_vol = 1.0f;
static volatile unsigned g_pushed = 0;
static pthread_t g_th;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned char g_ring[RING_BYTES];
static unsigned g_wr = 0, g_rd = 0;       // 字节位置
static unsigned g_cnt = 0;                // 环内有效字节数
static volatile unsigned g_underrun = 0;  // 取不到数据(饿死)次数
static volatile unsigned g_overrun  = 0;  // 写满覆盖次数

static void*  g_pool = NULL;              // 按页对齐的 mempool
static AudioDriver g_drv;
static AudioDriverWaveBuf g_wb[NBUF];

static void ring_write(const unsigned char* src, unsigned len)
{
    pthread_mutex_lock(&g_lock);
    if (len > RING_BYTES) len = RING_BYTES;
    if (g_cnt + len > RING_BYTES) g_overrun++;
    while (len--) {
        g_ring[g_wr] = *src++;
        g_wr = (g_wr + 1) % RING_BYTES;
        if (g_cnt < RING_BYTES) g_cnt++;   // 满时覆盖最旧(尽力保实时)
        else g_rd = (g_rd + 1) % RING_BYTES;
    }
    pthread_mutex_unlock(&g_lock);
}

static unsigned ring_read(unsigned char* dst, unsigned want)
{
    pthread_mutex_lock(&g_lock);
    unsigned n = want < g_cnt ? want : g_cnt;
    if (n < want) g_underrun++;
    for (unsigned i = 0; i < n; i++) {
        dst[i] = g_ring[g_rd];
        g_rd = (g_rd + 1) % RING_BYTES;
    }
    g_cnt -= n;
    pthread_mutex_unlock(&g_lock);
    return n;
}

void audio_push(const int16_t* interleaved, int frames)
{
    if (!g_ok) return;
    g_pushed += (unsigned)frames;
    ring_write((const unsigned char*)interleaved, (unsigned)(frames * ACH * 2));
}

void audio_set_volume(float v)
{
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    g_vol = v;
}

static volatile int g_inflight_ms = 0;
static volatile unsigned g_resync = 0;

int audio_buffered_ms(void)
{
    if (!g_ok) return 0;
    unsigned cnt;
    pthread_mutex_lock(&g_lock);
    cnt = g_cnt;
    pthread_mutex_unlock(&g_lock);
    return (int)((unsigned long long)cnt * 1000ULL / (ACH * 2ULL * ARATE));
}

int audio_latency_ms(void)
{
    if (!g_ok) return 0;
    return audio_buffered_ms() + g_inflight_ms;
}

void audio_diag(void)
{
    unsigned long long pushed_ms = (unsigned long long)g_pushed * 1000ULL / ARATE;
    mlog("audio diag: pushed=%ums ring=%dms inflight=%dms underrun=%u overrun=%u resync=%u playing=%d",
         (unsigned)pushed_ms, audio_buffered_ms(), g_inflight_ms,
         g_underrun, g_overrun, g_resync,
         g_ok ? (int)audrvVoiceIsPlaying(&g_drv, 0) : -1);
}

void audio_flush(void)
{
    pthread_mutex_lock(&g_lock);
    g_wr = g_rd = g_cnt = 0;
    pthread_mutex_unlock(&g_lock);
}

static void* audio_thread(void* arg)
{
    (void)arg;
    int cur = 0, iter = 0, stuck = 0;
    while (g_run) {
        // 找一个可复用槽(Done/Free), 从 cur 起轮询
        int idx = -1;
        for (int t = 0; t < NBUF; t++) {
            int j = (cur + t) % NBUF;
            if (g_wb[j].state == AudioDriverWaveBufState_Done ||
                g_wb[j].state == AudioDriverWaveBufState_Free) { idx = j; break; }
        }
        if (idx < 0) {
            Result ur = audrvUpdate(&g_drv);   // 刷新各槽状态
            if (R_FAILED(ur) && (iter < 8 || iter % 200 == 0))
                mlog("audrvUpdate rc=0x%x (no-free) iter=%d", (unsigned)ur, iter);
            if (++stuck > 300) {   // ~1s 无空槽 = 渲染器没在消费, 优雅退出
                mlog("audio: no free buffer for ~1s -> stop thread (silent)");
                g_ok = 0;
                break;
            }
            usleep(3000);
            continue;
        }
        stuck = 0;
        cur = (idx + 1) % NBUF;

        // 从环形缓冲取数据填进 pool 里该槽对应的区段
        unsigned char* dst = (unsigned char*)g_pool + (size_t)idx * SLOT_BYTES;
        unsigned got = ring_read(dst, SLOT_BYTES);
        if (got & 3) got -= (got & 3);          // 对齐到整帧
        memset(dst + got, 0, SLOT_BYTES - got); // 欠载补静音
        armDCacheFlush(dst, SLOT_BYTES);

        if (!audrvVoiceAddWaveBuf(&g_drv, 0, &g_wb[idx]) && (iter < 8 || iter % 200 == 0))
            mlog("audrvVoiceAddWaveBuf FAILED idx=%d state=%d", idx, (int)g_wb[idx].state);

        audrvVoiceSetMixFactor(&g_drv, 0, g_vol, 0, 0);
        audrvVoiceSetMixFactor(&g_drv, 0, g_vol, 0, 1);
        // 队列排空后 voice 会自动停, 每轮确保处于播放状态
        if (!audrvVoiceIsPlaying(&g_drv, 0)) {
            audrvVoiceStart(&g_drv, 0);
            g_resync++;
            if (g_resync <= 5 || (g_resync % 100) == 0)
                mlog("voice stopped -> restart #%u (pushed=%u ring=%dms)",
                     g_resync, g_pushed, audio_buffered_ms());
        }
        Result ur = audrvUpdate(&g_drv);
        if (R_FAILED(ur) && (iter < 8 || iter % 200 == 0))
            mlog("audrvUpdate rc=0x%x iter=%d", (unsigned)ur, iter);

        // 已交给硬件但未播完的时长(用于音画同步主时钟)
        int fly = 0;
        for (int i = 0; i < NBUF; i++) {
            AudioDriverWaveBufState st = g_wb[i].state;
            if (st == AudioDriverWaveBufState_Queued ||
                st == AudioDriverWaveBufState_Playing ||
                st == AudioDriverWaveBufState_Waiting) fly += NBUF_SAMP * 1000 / ARATE;
        }
        g_inflight_ms = fly;

        if ((++iter % 40) == 0)
            mlog("audio loop: pushed=%u playing=%d underrun=%u resync=%u",
                 g_pushed, audrvVoiceIsPlaying(&g_drv, 0), g_underrun, g_resync);
    }

    audrvVoiceStop(&g_drv, 0);
    return NULL;
}

int audio_start(void)
{
    static const AudioRendererConfig cfg = {
        .output_rate     = AudioRendererOutputRate_48kHz,
        .num_voices      = 24,
        .num_effects     = 0,
        .num_sinks       = 1,
        .num_mix_objs    = 1,
        .num_mix_buffers = 2,
    };

    Result rc = audrenInitialize(&cfg);
    mlog("audren rc=0x%x", (unsigned)rc);
    if (R_FAILED(rc)) return (int)rc;

    rc = audrvCreate(&g_drv, &cfg, 2);  // 第3参是 final_mix 声道数(立体声=2)
    mlog("audrvCreate rc=0x%x", (unsigned)rc);
    if (R_FAILED(rc)) { audrenExit(); return (int)rc; }

    g_pool = memalign(0x1000, POOL_BYTES);
    if (!g_pool) { audrvClose(&g_drv); audrenExit(); return -1; }
    memset(g_pool, 0, POOL_BYTES);

    // 每个 wavebuf 指向同一 pool 基址, 用 start/end_sample_offset 切片(对标 ao_hos)
    for (int i = 0; i < NBUF; i++) {
        memset(&g_wb[i], 0, sizeof(g_wb[i]));
        g_wb[i].data_raw            = g_pool;
        g_wb[i].size                = POOL_BYTES;
        g_wb[i].start_sample_offset = NBUF_SAMP * i;
        g_wb[i].end_sample_offset   = NBUF_SAMP * (i + 1);
        g_wb[i].is_looping          = false;
    }

    int mpid = audrvMemPoolAdd(&g_drv, g_pool, POOL_BYTES);
    bool att = audrvMemPoolAttach(&g_drv, mpid);
    mlog("mempool mpid=%d attach=%d pool=%dB", mpid, (int)att, POOL_BYTES);

    static const u8 sink_map[] = { 0, 1 };
    int sid = audrvDeviceSinkAdd(&g_drv, AUDREN_DEFAULT_DEVICE_NAME, 2, sink_map);
    mlog("deviceSinkAdd id=%d", sid);

    Result src = audrenStartAudioRenderer();
    mlog("audrenStartAudioRenderer rc=0x%x", (unsigned)src);
    if (R_FAILED(src)) {
        free(g_pool); g_pool = NULL;
        audrvClose(&g_drv); audrenExit();
        return (int)src;
    }

    bool vi = audrvVoiceInit(&g_drv, 0, ACH, PcmFormat_Int16, ARATE);
    audrvVoiceSetDestinationMix(&g_drv, 0, AUDREN_FINAL_MIX_ID);
    audrvVoiceSetMixFactor(&g_drv, 0, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&g_drv, 0, 1.0f, 0, 1);
    mlog("voiceInit=%d", (int)vi);

    audrvVoiceStart(&g_drv, 0);
    Result ur0 = audrvUpdate(&g_drv);
    mlog("start audrvUpdate rc=0x%x", (unsigned)ur0);

    audio_flush();
    g_run = 1;
    if (pthread_create(&g_th, NULL, audio_thread, NULL) != 0) {
        g_run = 0;
        free(g_pool); g_pool = NULL;
        audrvClose(&g_drv); audrenExit();
        return -1;
    }
    g_ok = 1;
    return 0;
}

int audio_running(void) { return g_ok; }

void audio_stop(void)
{
    if (!g_ok) return;
    g_ok = 0;
    g_run = 0;
    pthread_join(g_th, NULL);
    audrvClose(&g_drv);
    audrenExit();
    if (g_pool) { free(g_pool); g_pool = NULL; }
}
