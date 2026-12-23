// MuMu TV - 播放器实现
// 线程模型:
//   demux 线程 : av_read_frame -> 视频包队列 / 音频包队列 (满则阻塞, 形成背压)
//   audio 线程 : 音频包 -> 解码 -> swr -> audio_push, 并按"领先视频多少"自我节流
//   主  线程   : 视频包 -> 解码(可走 NVDEC 硬解) -> 以音频为主时钟做丢帧/等待 -> 出像
// 这样音频不会再被视频 usleep 饿死(旧版单线程是卡顿+无声的根因)
#include "player.h"
#include "gfx.h"
#include "audio.h"
#include "log.h"
#include "https_proxy.h"
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libavutil/hwcontext.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>

static PlayerOverlayFn g_overlay = NULL;
void player_set_overlay(PlayerOverlayFn fn) { g_overlay = fn; }

// ---- 加载中断: 供 UI 在打开流时按返回键打断阻塞的 ffmpeg 调用 ----
static volatile int g_cancel = 0;
void player_cancel(void) { g_cancel = 1; }
void player_cancel_reset(void) { g_cancel = 0; }
static int interrupt_cb(void* unused) { (void)unused; return g_cancel; }

// ---- 硬解(NVDEC / ffmpeg nvtegra hwaccel)全局开关与设备上下文 ----
static int          g_hwdec_wanted = 1;
static int          g_aspect = 0;        // 画面比例: 0=适应 1=拉伸 2=裁满
void player_set_aspect(int mode) { mode %= 3; if (mode < 0) mode += 3; g_aspect = mode; mlog("aspect=%d", g_aspect); }
int  player_get_aspect(void) { return g_aspect; }

// ---- 输出目标: 全屏直绘(默认) 或 PiP 小窗内存帧(选集页左上角小播放窗) ----
static int g_view_w = GFX_WIDTH, g_view_h = GFX_HEIGHT;
static int g_pip_on = 0;
static unsigned char* g_pip_buf = NULL;
static int g_pip_w = 0, g_pip_h = 0;
static int g_pip_ready = 0;

void player_set_pip(int on, int w, int h)
{
    if (on) {
        if (w < 16) w = 16;
        if (h < 16) h = 16;
        w &= ~1; h &= ~1;
        if (!g_pip_buf || g_pip_w != w || g_pip_h != h) {
            free(g_pip_buf);
            g_pip_buf = (unsigned char*)malloc((size_t)w * (size_t)h * 4);
            g_pip_w = w; g_pip_h = h;
        }
        g_pip_ready = 0;
        g_pip_on = 1;
        g_view_w = g_pip_w; g_view_h = g_pip_h;
    } else {
        g_pip_on = 0;
        g_pip_ready = 0;
        g_view_w = GFX_WIDTH; g_view_h = GFX_HEIGHT;
    }
    mlog("player pip=%d %dx%d", g_pip_on, g_view_w, g_view_h);
}
int player_pip_on(void) { return g_pip_on; }
int player_pip_frame(const unsigned char** rgba, int* w, int* h)
{
    if (!g_pip_on || !g_pip_buf || !g_pip_ready) return 0;
    if (rgba) *rgba = g_pip_buf;
    if (w) *w = g_pip_w;
    if (h) *h = g_pip_h;
    return 1;
}

// ---- 音轨选择 / 续播起点 / 暂停重绘 (v0.1.81) ----
static int      g_audio_sel = 0;
static double   g_start_sec = 0.0;
static uint32_t* g_last_frame = NULL;     // 全屏最近一帧(无 OSD), 供暂停时重绘
void player_set_audio_sel(int idx) { g_audio_sel = idx < 0 ? 0 : idx; }
int  player_audio_sel(void) { return g_audio_sel; }
void player_set_start_sec(double sec) { g_start_sec = sec > 0.0 ? sec : 0.0; }
static AVBufferRef* g_hwdev     = NULL;
static int          g_hwdev_tried = 0;

void player_set_hwdec(int on) { g_hwdec_wanted = on ? 1 : 0; mlog("hwdec want=%d", g_hwdec_wanted); }
int  player_get_hwdec(void)   { return g_hwdec_wanted; }
int  player_hwdec_active(Player* p) { return p ? p->hw_ok : 0; }

static AVBufferRef* hwdev_get(void)
{
    if (g_hwdev_tried) return g_hwdev;
    g_hwdev_tried = 1;
    AVBufferRef* ref = NULL;
    int rc = av_hwdevice_ctx_create(&ref, AV_HWDEVICE_TYPE_NVTEGRA, NULL, NULL, 0);
    mlog("nvtegra hwdevice rc=%d ref=%p", rc, (void*)ref);
    if (rc < 0 || !ref) { g_hwdev = NULL; if (ref) av_buffer_unref(&ref); return NULL; }
    g_hwdev = ref;
    return g_hwdev;
}

// 枚举并记录本 ffmpeg 构建已注册的协议(诊断网络可用性)
void log_protocols(void)
{
    const char* name = NULL; void* it = NULL;
    while ((name = avio_enum_protocols(&it, 0))) mlog("proto in : %s", name);
}

// ---------------- 包队列 ----------------
static void q_flush(Player* p, PktQ* q)
{
    pthread_mutex_lock(&p->mtx);
    while (q->count > 0) {
        av_packet_free(&q->buf[q->head]);
        q->head = (q->head + 1) % PKTQ_MAX;
        q->count--;
    }
    q->eof = 0;
    pthread_mutex_unlock(&p->mtx);
}

static void q_push(Player* p, PktQ* q, AVPacket* pkt)
{
    while (p->state) {
        pthread_mutex_lock(&p->mtx);
        if (q->count < PKTQ_MAX) {
            q->buf[(q->head + q->count) % PKTQ_MAX] = pkt;
            q->count++;
            pthread_mutex_unlock(&p->mtx);
            return;
        }
        pthread_mutex_unlock(&p->mtx);
        usleep(8000);
    }
    av_packet_free(&pkt);
}

static AVPacket* q_pop(Player* p, PktQ* q)
{
    pthread_mutex_lock(&p->mtx);
    AVPacket* pkt = NULL;
    if (q->count > 0) {
        pkt = q->buf[q->head];
        q->head = (q->head + 1) % PKTQ_MAX;
        q->count--;
    }
    pthread_mutex_unlock(&p->mtx);
    return pkt;
}

static int q_ended(Player* p, PktQ* q)
{
    pthread_mutex_lock(&p->mtx);
    int e = q->eof && q->count == 0;
    pthread_mutex_unlock(&p->mtx);
    return e;
}

static void q_mark_eof(Player* p)
{
    pthread_mutex_lock(&p->mtx);
    p->vq.eof = 1; p->aq.eof = 1;
    pthread_mutex_unlock(&p->mtx);
}

// ---------------- 时间轴工具 ----------------
static double frame_sec(AVFrame* f, AVRational tb)
{
    int64_t pts = f->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) pts = f->pts;
    if (pts == AV_NOPTS_VALUE || tb.den <= 0) return -1.0;
    return (double)pts * (double)tb.num / (double)tb.den;
}

static double stream_start_sec(AVFormatContext* fmt, int idx)
{
    if (idx < 0 || (unsigned)idx >= fmt->nb_streams) return -1.0;
    AVStream* st = fmt->streams[idx];
    if (st->start_time != AV_NOPTS_VALUE && st->time_base.den > 0)
        return (double)st->start_time * st->time_base.num / st->time_base.den;
    return -1.0;
}

// ---------------- 解复用线程 ----------------
static void* demux_thread(void* arg)
{
    Player* p = (Player*)arg;
    AVPacket* pkt = av_packet_alloc();
    int errs = 0;

    while (p->state) {
        if (p->seek_req) {
            double t = p->seek_sec;
            int rc = av_seek_frame(p->fmt, -1, (int64_t)(t * (double)AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
            q_flush(p, &p->vq);
            q_flush(p, &p->aq);
            audio_flush();
            pthread_mutex_lock(&p->mtx);
            p->gen++;
            p->abase = p->astart;
            p->vbase = p->vstart;
            p->apts_ready = 0;
            p->video_pts = 0;
            p->seek_req = 0;
            pthread_mutex_unlock(&p->mtx);
            mlog("seek done rc=%d t=%.1f", rc, t);
            errs = 0;
            continue;
        }

        if (!pkt) pkt = av_packet_alloc();
        int ret = av_read_frame(p->fmt, pkt);
        if (ret < 0) {
            if (ret == AVERROR_EOF) { q_mark_eof(p); }
            else if (++errs > 30) { q_mark_eof(p); mlog("demux too many errors rc=%d", ret); }
            usleep(40000);
            continue;
        }
        errs = 0;
        if ((unsigned)pkt->stream_index == (unsigned)p->vstream && p->have_video) {
            q_push(p, &p->vq, pkt);
            pkt = NULL;                       // 所有权交给队列
        } else if ((unsigned)pkt->stream_index == (unsigned)p->astream && p->have_audio) {
            q_push(p, &p->aq, pkt);
            pkt = NULL;
        } else {
            av_packet_unref(pkt);
        }
    }
    if (pkt) av_packet_free(&pkt);
    return NULL;
}

// 音频解码领先视频太多时等一等, 避免把环形缓冲冲爆(否则声音变哑)
static void gate_audio(Player* p)
{
    int spins = 0;
    while (p->state && !p->paused && spins < 400) {
        double ap, vp; int ready;
        pthread_mutex_lock(&p->mtx);
        ready = p->apts_ready; ap = p->audio_pts; vp = p->video_pts;
        pthread_mutex_unlock(&p->mtx);
        if (!ready || ap - vp <= 0.70) break;
        usleep(10000);
        spins++;
    }
}

// ---------------- 音频线程 ----------------
static void* audio_thread(void* arg)
{
    Player* p = (Player*)arg;
    while (p->state) {
        int g;
        pthread_mutex_lock(&p->mtx); g = p->gen; pthread_mutex_unlock(&p->mtx);
        if (g != p->agen) {
            p->agen = g;
            if (p->actx) avcodec_flush_buffers(p->actx);
        }
        if (p->paused) { usleep(20000); continue; }

        AVPacket* pkt = q_pop(p, &p->aq);
        if (!pkt) { usleep(8000); continue; }

        if (avcodec_send_packet(p->actx, pkt) == 0) {
            while (avcodec_receive_frame(p->actx, p->aframe) == 0) {
                AVRational tb = p->fmt->streams[p->astream]->time_base;
                double ap = frame_sec(p->aframe, tb);
                if (p->abase < 0 && ap >= 0) {
                    pthread_mutex_lock(&p->mtx); p->abase = ap; pthread_mutex_unlock(&p->mtx);
                }
                int out = swr_convert(p->swr, (uint8_t*[]){ (uint8_t*)p->abuf, NULL },
                                      p->abuf_cap,
                                      (const uint8_t**)p->aframe->data, p->aframe->nb_samples);
                if (out > 0) audio_push(p->abuf, out);
                if (ap >= 0) {
                    pthread_mutex_lock(&p->mtx);
                    p->audio_pts = ap - (p->abase < 0 ? 0 : p->abase);
                    p->apts_ready = 1;
                    pthread_mutex_unlock(&p->mtx);
                }
                av_frame_unref(p->aframe);
            }
        }
        av_packet_free(&pkt);
        gate_audio(p);
    }
    return NULL;
}

// ---------------- 出像 ----------------
static void fit_rect(int w, int h, int* dw, int* dh)
{
    int VW = g_view_w, VH = g_view_h;
    if (w <= 0 || h <= 0) { *dw = VW; *dh = VH; return; }
    if (g_aspect != 0 && !g_pip_on) { *dw = VW; *dh = VH; return; }   // 拉伸/裁满: 满屏输出
    double s = (double)VW / (double)w;
    if (s * (double)h > (double)VH) s = (double)VH / (double)h;
    int W = (int)(w * s) & ~1, H = (int)(h * s) & ~1;
    if (W < 16) W = 16;
    if (H < 16) H = 16;
    if (W > VW) W = VW & ~1;
    if (H > VH) H = VH & ~1;
    *dw = W; *dh = H;
}

static int ensure_sws(Player* p, int w, int h, int fmt)
{
    int dw, dh;
    fit_rect(w, h, &dw, &dh);
    int ox = (g_view_w - dw) / 2, oy = (g_view_h - dh) / 2;
    if (p->sws && p->sw_w == w && p->sw_h == h && p->sw_fmt == fmt &&
        p->sw_dw == dw && p->sw_dh == dh && p->sw_ox == ox && p->sw_oy == oy) return 1;
    if (p->sws) { sws_freeContext(p->sws); p->sws = NULL; }
    p->sws = sws_getContext(w, h, (enum AVPixelFormat)fmt, dw, dh, AV_PIX_FMT_RGBA,
                            SWS_FAST_BILINEAR, NULL, NULL, NULL);
    p->sw_w = w; p->sw_h = h; p->sw_fmt = fmt;
    p->sw_dw = dw; p->sw_dh = dh; p->sw_ox = ox; p->sw_oy = oy;
    p->rect_dirty = 1;
    mlog("sws: %dx%d fmt=%d -> %dx%d @(%d,%d) RGBA%s", w, h, fmt, dw, dh, ox, oy, g_pip_on ? " [pip]" : "");
    return p->sws ? 1 : 0;
}

static void draw_frame(Player* p, AVFrame* f)
{
    int64_t t0 = av_gettime_relative();
    uint32_t* buf; uint32_t stride;
    if (g_pip_on) {                       // PiP: 画到内存帧, 由选集页主循环取走绘制
        if (!g_pip_buf || g_pip_w <= 0 || g_pip_h <= 0) return;
        buf = (uint32_t*)g_pip_buf;
        stride = (uint32_t)g_pip_w;
    } else {
        gfxBegin();
        gfx_getbuf(&buf, &stride);
    }
    int64_t t1 = av_gettime_relative();
    if (p->rect_dirty) {
        if (g_pip_on) memset(g_pip_buf, 0, (size_t)g_pip_w * (size_t)g_pip_h * 4);
        else gfxClear(0x000000);
        p->rect_dirty = 0;
    } else if (!g_pip_on && (p->sw_ox > 0 || p->sw_oy > 0 || p->sw_dw < g_view_w || p->sw_dh < g_view_h)) {
        gfxClear(0x000000);   // 有黑边: 每帧清底, 否则上一帧 OSD 像素会在黑边区残留(控件"不隐藏")
    }
    uint8_t* base = (uint8_t*)buf + (size_t)p->sw_oy * stride * 4 + (size_t)p->sw_ox * 4;
    uint8_t* dst[4] = { base, NULL, NULL, NULL };
    int dstp[4] = { (int)(stride * 4), 0, 0, 0 };

    // 裁满模式: sws 源指向 16:9 中心裁剪窗口(ensure_sws 已用裁剪后尺寸建上下文)
    const uint8_t* sdata[4] = { f->data[0], f->data[1], f->data[2], f->data[3] };
    int sls[4] = { f->linesize[0], f->linesize[1], f->linesize[2], f->linesize[3] };
    int sh = f->height;
    if (!g_pip_on && g_aspect == 2 && p->sw_w > 0 && p->sw_h > 0 && (p->sw_w != f->width || p->sw_h != f->height)) {
        int sx = ((f->width - p->sw_w) / 2) & ~1;
        int sy = ((f->height - p->sw_h) / 2) & ~1;
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
        sdata[0] += (size_t)sy * sls[0] + (size_t)sx;
        if (p->sw_fmt == AV_PIX_FMT_NV12) {
            sdata[1] += (size_t)(sy / 2) * sls[1] + (size_t)(sx & ~1);
        } else {
            sdata[1] += (size_t)(sy / 2) * sls[1] + (size_t)(sx / 2);
            sdata[2] += (size_t)(sy / 2) * sls[2] + (size_t)(sx / 2);
        }
        sh = p->sw_h;
    }
    sws_scale(p->sws, sdata, sls, 0, sh, dst, dstp);
    int64_t t2 = av_gettime_relative();
    if (g_pip_on) {
        // sws RGBA 的 alpha 未定义; 统一刷 255 供 gfxImage 混合
        unsigned char* q = g_pip_buf;
        size_t n = (size_t)g_pip_w * (size_t)g_pip_h;
        for (size_t i = 0; i < n; i++) q[i * 4 + 3] = 255;
        g_pip_ready = 1;
    } else {
        // 保存无 OSD 底帧(供暂停时重绘控件/菜单)
        if (!g_last_frame) g_last_frame = (uint32_t*)malloc((size_t)GFX_WIDTH * GFX_HEIGHT * 4);
        if (g_last_frame) {
            for (u32 y = 0; y < GFX_HEIGHT; y++)
                memcpy(g_last_frame + (size_t)y * GFX_WIDTH, buf + (size_t)y * stride, GFX_WIDTH * 4);
        }
        if (g_overlay) g_overlay();
        gfxPresent();
    }
    int64_t t3 = av_gettime_relative();
    p->beg_us  += (unsigned long long)(t1 - t0);
    p->sws_us  += (unsigned long long)(t2 - t1);
    p->pres_us += (unsigned long long)(t3 - t2);
    p->timing_n++;
}

void player_repaint(void)
{
    if (!g_last_frame || g_pip_on) return;
    gfxBegin();
    uint32_t* buf; uint32_t stride;
    gfx_getbuf(&buf, &stride);
    for (u32 y = 0; y < GFX_HEIGHT; y++)
        memcpy(buf + (size_t)y * stride, g_last_frame + (size_t)y * GFX_WIDTH, GFX_WIDTH * 4);
    if (g_overlay) g_overlay();
    gfxPresent();
}

// 硬解帧 -> 可供 sws 使用的帧(返回实际使用的帧与像素格式)
static AVFrame* cpu_frame(Player* p, AVFrame* src, int* fmt)
{
    *fmt = src->format;
    if (src->format != AV_PIX_FMT_NVTEGRA) return src;
    p->hw_ok = 1;

    if (p->xfer_mode == 0) {
        int rc = av_hwframe_transfer_data(p->xframe, src, 0);
        if (rc >= 0 && p->xframe->data[0]) {
            p->xfer_mode = 1;
            mlog("nvtegra: hwframe_transfer ok fmt=%s", av_get_pix_fmt_name(p->xframe->format));
        } else {
            p->xfer_mode = 2;
            mlog("nvtegra: hwframe_transfer rc=%d -> 直接按 NV12 读映射内存", rc);
        }
    }
    if (p->xfer_mode == 1) {
        if (av_hwframe_transfer_data(p->xframe, src, 0) < 0) return NULL;
        *fmt = p->xframe->format;
        return p->xframe;
    }
    *fmt = AV_PIX_FMT_NV12;
    return src;
}

static void log_stats(Player* p)
{
    double now = av_gettime_relative() / 1000000.0;
    if (p->stat_t <= 0) { p->stat_t = now; p->stat_shown = p->frames_shown; return; }
    double dt = now - p->stat_t;
    if (dt < 0.05) return;
    int vq, aq;
    pthread_mutex_lock(&p->mtx); vq = p->vq.count; aq = p->aq.count; pthread_mutex_unlock(&p->mtx);
    mlog("play fps=%.1f drop=%u vq=%d aq=%d abuf=%dms pos=%.1f hwdec=%d xfer=%d | beg=%.1f sws=%.1f pres=%.1f ms/f",
         (double)(p->frames_shown - p->stat_shown) / dt, p->frames_dropped,
         vq, aq, audio_buffered_ms(), p->position_sec, p->hw_ok, p->xfer_mode,
         p->timing_n ? (double)p->beg_us / p->timing_n / 1000.0 : 0.0,
         p->timing_n ? (double)p->sws_us / p->timing_n / 1000.0 : 0.0,
         p->timing_n ? (double)p->pres_us / p->timing_n / 1000.0 : 0.0);
    p->beg_us = p->sws_us = p->pres_us = 0; p->timing_n = 0;
    audio_diag();
    p->stat_t = now; p->stat_shown = p->frames_shown;
}

// 处理一个刚解出来的视频帧: 同步 -> (丢弃 | 等待 -> 出像)
static void present_frame(Player* p, int dur_us)
{
    int fmt = 0;
    AVFrame* f = cpu_frame(p, p->vframe, &fmt);
    if (!f || !f->data[0] || f->width <= 0) { p->hw_err++; return; }

    AVRational tb = p->fmt->streams[p->vstream]->time_base;
    double v = frame_sec(p->vframe, tb);
    if (v >= 0) {
        if (p->vbase < 0) { pthread_mutex_lock(&p->mtx); p->vbase = v; pthread_mutex_unlock(&p->mtx); }
        p->position_sec = v;
    }
    double vr = (v >= 0 && p->vbase >= 0) ? v - p->vbase : -1.0;

    long wait_us = dur_us;
    int drop = 0;
    if (p->have_audio && audio_running()) {
        int ready; double ap;
        pthread_mutex_lock(&p->mtx);
        ready = p->apts_ready; ap = p->audio_pts;
        pthread_mutex_unlock(&p->mtx);
        if (ready && vr >= 0) {
            double aclk = ap - audio_latency_ms() / 1000.0;   // 已经播出去的音频位置
            double d = vr - aclk;
            if (d < -0.08) drop = 1;                          // 落后太多 -> 丢帧追
            else wait_us = (d > 0.005) ? (long)(d * 1000000.0) : 0;
        }
    }

    if (drop) { p->frames_dropped++; return; }

    pthread_mutex_lock(&p->mtx);
    p->video_pts = (vr >= 0) ? vr : (p->video_pts + dur_us / 1000000.0);
    p->vframe_ready = 1;
    pthread_mutex_unlock(&p->mtx);

    if (wait_us > 200000) wait_us = 200000;
    while (wait_us > 0 && p->state && !p->paused) {
        long s = wait_us > 15000 ? 15000 : wait_us;
        usleep((unsigned)s);
        wait_us -= s;
    }
    if (!p->state) return;

    {
        int sw_pw = f->width, sw_ph = f->height;
        if (g_aspect == 2) {          // 裁满: 源上取 16:9 中心窗口(偶数对齐)
            int64_t a = (int64_t)sw_pw * 9, b = (int64_t)sw_ph * 16;
            if (a > b) sw_pw = (sw_ph * 16 / 9) & ~1;
            else if (a < b) sw_ph = (sw_pw * 9 / 16) & ~1;
            if (sw_pw < 16) sw_pw = 16;
            if (sw_ph < 16) sw_ph = 16;
        }
        if (!ensure_sws(p, sw_pw, sw_ph, fmt)) { p->hw_err++; return; }
    }
    draw_frame(p, f);
    p->frames_shown++;
    p->hw_err = 0;
    if ((p->frames_shown % 90) == 0) log_stats(p);
}

// ---------------- 打开 / 关闭 ----------------
static int open_decoder_stream(Player* p, int idx, int is_video)
{
    AVStream* st = p->fmt->streams[idx];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return -1;
    int try_hw = (is_video && g_hwdec_wanted && hwdev_get()) ? 1 : 0;

    for (int attempt = 0; attempt < (try_hw ? 2 : 1); attempt++) {
        int use_hw = (attempt == 0 && try_hw);
        AVCodecContext* ctx = avcodec_alloc_context3(dec);
        if (!ctx) return -1;
        if (avcodec_parameters_to_context(ctx, st->codecpar) < 0) { avcodec_free_context(&ctx); return -1; }

        if (is_video) {
            ctx->thread_count = 4;
            ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
            if (use_hw) {
                ctx->hw_device_ctx = av_buffer_ref(hwdev_get());
                p->hwdec = ctx->hw_device_ctx ? 1 : 0;
            }
        }
        int rc = avcodec_open2(ctx, dec, NULL);
        if (rc >= 0) {
            if (is_video) {
                p->vctx = ctx; p->vstream = idx;
                mlog("video opened codec=%s pixfmt=%d hw=%d", dec->name, (int)ctx->pix_fmt, p->hwdec);
            } else {
                p->actx = ctx; p->astream = idx;
            }
            return 0;
        }
        char e[128]; av_strerror(rc, e, sizeof(e));
        mlog("avcodec_open2 fail(%s): %s id=%d hw=%d", is_video ? "video" : "audio", e,
             (int)st->codecpar->codec_id, use_hw);
        avcodec_free_context(&ctx);
        if (is_video && use_hw) { p->hwdec = 0; mlog("hwdec open failed -> retry software"); continue; }
        return -1;
    }
    return -1;
}

int player_open(Player* p, const char* url, const char* headers)
{
    memset(p, 0, sizeof(*p));
    p->vstream = p->astream = -1;
    pthread_mutex_init(&p->mtx, NULL);
    long p_open_t0 = (long)(av_gettime_relative() / 1000);

    AVDictionary* opts = NULL;
    if (headers && *headers) av_dict_set(&opts, "headers", headers, 0);
    // 与 net_fetch 一致伪装浏览器, 避免部分源站拦截非浏览器 UA
    av_dict_set(&opts, "user_agent",
        "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.5 Mobile/15E148 Safari/604.1", 0);
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "2", 0);
    av_dict_set(&opts, "allowed_extensions", "ALL", 0);  // 代理 URL 里 .ts 被编码, ffmpeg 默认拒绝
    av_dict_set_int(&opts, "rw_timeout", 60000000, 0);      // 单次读写 60s 上限(代理首次可能慢)
    av_dict_set_int(&opts, "probesize", 2 * 1024 * 1024, 0);        // 探测字节上限, 防慢源久卡
    av_dict_set_int(&opts, "analyzeduration", 5000000, 0);          // 探测时长上限 5s

    // 本地路径(sdmc: 等)会被 ffmpeg 误当成未知协议, 显式加 file: 前缀走文件协议
    static char fileurl[800];
    const char* target = url;
    if (strncmp(url, "http", 4) != 0 && strncmp(url, "rtmp", 4) != 0 &&
        strncmp(url, "file:", 5) != 0 && strncmp(url, "rtp:", 4) != 0 &&
        strncmp(url, "udp:", 4) != 0) {
        snprintf(fileurl, sizeof(fileurl), "file:%s", url);
        target = fileurl;
    }

    // https 流: 预编译 ffmpeg 无 https 协议, 改走本地代理(http 127.0.0.1)
    static char prox[3072];
    if (proxy_rewrite(target, prox, sizeof(prox))) target = prox;

    // 预分配 AVFormatContext 以挂中断回调, 让 player_open 可被外部打断
    p->fmt = avformat_alloc_context();
    if (!p->fmt) { av_dict_free(&opts); return -1; }
    p->fmt->interrupt_callback.callback = interrupt_cb;
    p->fmt->interrupt_callback.opaque = NULL;

    int oret = avformat_open_input(&p->fmt, target, NULL, &opts);
    if (oret < 0) {
        // 重试: 强制 HLS 格式
        AVInputFormat* ifmt = av_find_input_format("hls");
        if (ifmt) {
            mlog("retry with forced hls format...");
            av_dict_free(&opts);
            av_dict_set(&opts, "allowed_extensions", "ALL", 0);
            av_dict_set(&opts, "user_agent", "Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15", 0);
            av_dict_set_int(&opts, "rw_timeout", 60000000, 0);
            av_dict_set_int(&opts, "probesize", 500000, 0);
            av_dict_set_int(&opts, "analyzeduration", 2000000, 0);
            p->fmt = avformat_alloc_context();
            p->fmt->interrupt_callback.callback = interrupt_cb;
            oret = avformat_open_input(&p->fmt, target, ifmt, &opts);
            mlog("retry hls rc=%d", oret);
        }
    }
    if (oret < 0) {
        av_dict_free(&opts);
        char e[128]; av_strerror(oret, e, sizeof(e));
        mlog("avformat_open_input fail: %s (target=%s)", e, target);
        return -1;
    }
    av_dict_free(&opts);
    mlog("player_open: avformat_open_input took %ldms", (long)(av_gettime_relative() / 1000) - p_open_t0);
    long fsi0 = (long)(av_gettime_relative() / 1000);
    if (avformat_find_stream_info(p->fmt, NULL) < 0) return -1;
    mlog("player_open: find_stream_info done t=%ldms", (long)(av_gettime_relative() / 1000) - fsi0);

    p->vstart = -1; p->astart = -1;
    {
        int aud_total = 0;
        p->substream_n = 0;
        for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
            enum AVMediaType t = p->fmt->streams[i]->codecpar->codec_type;
            if (t == AVMEDIA_TYPE_AUDIO) aud_total++;
            else if (t == AVMEDIA_TYPE_SUBTITLE) p->substream_n++;
        }
        p->astream_n = aud_total;
        p->astream_sel = (g_audio_sel < aud_total) ? g_audio_sel : 0;
        int aud_seen = 0;
        for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
            enum AVMediaType t = p->fmt->streams[i]->codecpar->codec_type;
            if (t == AVMEDIA_TYPE_VIDEO && p->vstream < 0) {
                if (open_decoder_stream(p, (int)i, 1) == 0) { p->have_video = true; p->vstart = stream_start_sec(p->fmt, (int)i); }
            }
            if (t == AVMEDIA_TYPE_AUDIO) {
                int ord = aud_seen++;
                if (ord == p->astream_sel && p->astream < 0) {
                    if (open_decoder_stream(p, (int)i, 0) == 0) { p->have_audio = true; p->astart = stream_start_sec(p->fmt, (int)i); }
                }
            }
        }
        mlog("audio tracks=%d sel=%d subs=%d", p->astream_n, p->astream_sel, p->substream_n);
    }
    if (!p->have_video && !p->have_audio) return -1;
    p->vbase = p->vstart;
    p->abase = p->astart;
    p->xframe = av_frame_alloc();
    p->vframe = av_frame_alloc();
    p->aframe = av_frame_alloc();

    if (p->have_audio) {
        AVChannelLayout outl = AV_CHANNEL_LAYOUT_STEREO;
        int err = swr_alloc_set_opts2(&p->swr, &outl, AV_SAMPLE_FMT_S16, 48000,
                    &p->actx->ch_layout, p->actx->sample_fmt, p->actx->sample_rate, 0, NULL);
        if (err || swr_init(p->swr) < 0) {
            if (p->swr) swr_free(&p->swr);
            p->have_audio = false;
        } else {
            p->abuf_cap = 61440;
            p->abuf = (int16_t*)malloc((size_t)p->abuf_cap * 2 * sizeof(int16_t));
            if (!p->abuf) p->have_audio = false;
        }
    }

    if (p->fmt->duration > 0)
        p->duration_sec = (double)p->fmt->duration / (double)AV_TIME_BASE;
    else
        p->duration_sec = 0.0;
    p->is_live = (p->duration_sec <= 0.5);

    if (g_start_sec > 0.5) {                 // 换音轨等重开: 移到上次播放位置
        int64_t ts = (int64_t)(g_start_sec * (double)AV_TIME_BASE);
        int sret = av_seek_frame(p->fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
        mlog("player_open: resume seek %.1fs rc=%d", g_start_sec, sret);
    }
    g_start_sec = 0.0;

    p->state = 1;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 512 * 1024);
    pthread_t ta = 0, td = 0;
    if (p->have_audio && pthread_create(&ta, &at, audio_thread, p) == 0) p->ath = ta;
    if (p->have_audio && !p->ath) p->state = 0;
    if (p->state && pthread_create(&td, &at, demux_thread, p) == 0) p->dth = td;
    if (!p->dth) p->state = 0;
    pthread_attr_destroy(&at);

    mlog("open ok: video=%d audio=%d hwdec=%d live=%d dur=%.1f threads=%d",
         p->have_video, p->have_audio, p->hwdec, p->is_live, p->duration_sec, p->state);
    if (!p->state) return -1;
    return 0;
}

int player_step(Player* p)
{
    if (!p->fmt) return 1;
    if (!p->have_video) {
        if (q_ended(p, &p->aq)) return 1;
        usleep(30000);
        return 0;
    }
    if (p->paused) { usleep(20000); return 0; }

    int g;
    pthread_mutex_lock(&p->mtx); g = p->gen; pthread_mutex_unlock(&p->mtx);
    if (g != p->vgen) {
        p->vgen = g;
        if (p->vctx) avcodec_flush_buffers(p->vctx);
        p->xfer_mode = 0;
        pthread_mutex_lock(&p->mtx);
        p->vbase = p->vstart; p->video_pts = 0;
        pthread_mutex_unlock(&p->mtx);
    }

    AVPacket* pkt = q_pop(p, &p->vq);
    if (!pkt) {
        if (q_ended(p, &p->vq)) { mlog("video stream end shown=%u", p->frames_shown); return 1; }
        usleep(6000);
        return 0;
    }

    // 帧时长(优先 packet duration, 退回帧率, 再退回 33ms)
    int dur_us = 33000;
    AVStream* vst = p->fmt->streams[p->vstream];
    if (pkt->duration > 0 && vst->time_base.den)
        dur_us = (int)av_rescale_q(pkt->duration, vst->time_base, (AVRational){1, 1000000});
    else {
        AVRational fr = av_guess_frame_rate(p->fmt, vst, NULL);
        if (fr.num > 0) dur_us = (int)(1000000LL * fr.den / fr.num);
    }

    p->v_sent++;
    int ret = avcodec_send_packet(p->vctx, pkt);
    av_packet_free(&pkt);

    int got = 0;
    if (ret == 0 || ret == AVERROR(EAGAIN)) {
        while (avcodec_receive_frame(p->vctx, p->vframe) == 0) {
            got = 1;
            present_frame(p, dur_us);
            av_frame_unref(p->vframe);
        }
    }
    if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) p->hw_err++;

    // 硬解回退: 连续出错, 或送了几十个包一帧不出
    if (p->hwdec && (p->hw_err >= 6 || (!p->vframe_ready && p->v_sent > 40))) {
        mlog("hwdec fallback: err=%d sent=%u got=%d", p->hw_err, p->v_sent, p->vframe_ready);
        return 2;
    }
    (void)got;
    return 0;
}

void player_set_paused(Player* p, int on)
{
    if (!p) return;
    p->paused = on ? 1 : 0;
    if (on) audio_flush();
    mlog("paused=%d", on);
}

bool player_seek(Player* p, double seconds)
{
    if (!p->fmt || p->is_live || p->seek_req) return false;
    double t = p->position_sec + seconds;
    if (t < 0) t = 0;
    if (p->duration_sec > 0 && t > p->duration_sec - 1.0) t = p->duration_sec - 1.0;
    p->seek_sec = t;
    p->seek_req = 1;
    p->position_sec = t;
    return true;
}

void player_close(Player* p)
{
    p->state = 0;
    p->seek_req = 0;
    // 置中断标志: 让阻塞在 av_read_frame 的 demux 线程立刻返回, 避免 join 卡死
    g_cancel = 1;
    if (p->ath) pthread_join(p->ath, NULL);
    if (p->dth) pthread_join(p->dth, NULL);
    p->ath = p->dth = 0;
    g_cancel = 0;

    q_flush(p, &p->vq);
    q_flush(p, &p->aq);
    if (p->sws) { sws_freeContext(p->sws); p->sws = NULL; }
    if (p->swr) swr_free(&p->swr);
    if (p->vctx) avcodec_free_context(&p->vctx);
    if (p->actx) avcodec_free_context(&p->actx);
    if (p->fmt)  avformat_close_input(&p->fmt);
    if (p->vframe) av_frame_free(&p->vframe);
    if (p->aframe) av_frame_free(&p->aframe);
    if (p->xframe) av_frame_free(&p->xframe);
    if (p->abuf) { free(p->abuf); p->abuf = NULL; }
    pthread_mutex_destroy(&p->mtx);
    mlog("player closed: shown=%u dropped=%u hwdec=%d", p->frames_shown, p->frames_dropped, p->hwdec);
    memset(p, 0, sizeof(*p));
}
