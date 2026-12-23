// MuMu TV - 播放器: ffmpeg 解复用/解码 -> gfx 出像 + audio 出声
// 三线程: 解复用线程 / 音频解码线程 / 主线程(视频解码+渲染), 以音频为主时钟
#ifndef MUMU_PLAYER_H
#define MUMU_PLAYER_H
#include <stdbool.h>
#include <pthread.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#define PKTQ_MAX 120                 // 每条队列最多缓存的 packet 数

typedef struct {
    AVPacket* buf[PKTQ_MAX];
    int head, count;
    int eof;
} PktQ;

typedef struct {
    AVFormatContext* fmt;
    AVCodecContext*  vctx;
    AVCodecContext*  actx;
    struct SwsContext* sws;
    SwrContext*      swr;
    AVFrame*         vframe;         // 解码输出(硬解时为 NVTEGRA 帧)
    AVFrame*         xframe;         // 硬解帧下载到普通内存的中转
    AVFrame*         aframe;
    int vstream, astream;
    bool have_video, have_audio;
    int16_t* abuf;
    int      abuf_cap;               // frames
    double   duration_sec;           // <=0 表示未知/直播
    double   position_sec;           // 当前播放位置
    bool     is_live;

    pthread_mutex_t mtx;
    PktQ     vq, aq;
    pthread_t dth, ath;
    volatile int state;              // 1=线程运行
    volatile int paused;
    volatile int eof;                // 流结束
    volatile int gen;                // seek/flush 代数
    int      vgen, agen;             // 各解码器已应用的代数
    volatile int seek_req;
    double   seek_sec;
    double   video_pts, audio_pts;   // 相对各自首帧的播放秒
    volatile int apts_ready;
    double   vbase, abase;           // 首帧 pts(绝对秒)
    int      sw_fmt, sw_w, sw_h;     // 当前 sws 源参数
    int      sw_ox, sw_oy, sw_dw, sw_dh;  // 出像矩形(保比例居中)
    int      rect_dirty;             // 矩形变化 -> 需要清屏
    double   stat_t; unsigned stat_shown;
    int      xfer_mode;              // 0=未知 1=av_hwframe_transfer 2=直接映射
    int      hwdec;                  // 本次是否启用 NVDEC
    int      hw_ok;                  // 实际出过 NVTEGRA 硬解帧(界面显示用)
    int      hw_err;                 // 连续解码失败计数(用于回退软解)
    unsigned v_sent;                 // 已送解码器的视频包数
    int      vframe_ready;           // 是否已出过视频帧
    double   vstart;                 // 流的 start_time 推算的视频基准
    double   astart;                 // 流的 start_time 推算的音频基准
    int      astream_n;              // 音轨总数
    int      astream_sel;            // 当前选中音轨序号(0-based)
    int      substream_n;            // 字幕流数量(仅统计)
    unsigned frames_shown, frames_dropped;
    // 渲染耗时统计(微秒累计, log_stats 后清零): gfxBegin / sws_scale / gfxPresent
    unsigned long long beg_us, sws_us, pres_us;
    unsigned timing_n;
} Player;

// 打开片源;headers 可为 NULL 或 "Referer: x\r\nUser-Agent: y\r\n"
int  player_open(Player* p, const char* url, const char* headers);
// 选择音轨(0-based, 下次 player_open 生效) / 开流后跳到指定秒(换音轨等续播)
void player_set_audio_sel(int idx);
int  player_audio_sel(void);
void player_set_start_sec(double sec);
// 暂停时重绘最后一帧+OSD(保证控件/菜单变更可见)
void player_repaint(void);
// 请求打断正在阻塞的 player_open(供加载界面按返回键调用)
void player_cancel(void);
void player_cancel_reset(void);
// 主线程调用:取一帧并按音频时钟同步出像。0=继续 1=结束 2=需改软解重开
int  player_step(Player* p);
void player_close(Player* p);

// 每帧出像前回调(在 gfxBegin 之后、gfxPresent 之前), 用于叠 OSD
typedef void (*PlayerOverlayFn)(void);
void player_set_overlay(PlayerOverlayFn fn);

// 相对 seek(seconds 可为负); 直播/无时长返回 false
bool player_seek(Player* p, double seconds);
// 暂停/继续(1=暂停)
void player_set_paused(Player* p, int on);

// 画面比例: 0=适应 1=拉伸(铺满) 2=裁满(裁源中心 16:9); 下一帧生效
void player_set_aspect(int mode);
int  player_get_aspect(void);

// 输出目标切换: on=1 小窗 PiP 模式(缩放到 w*h 内存 RGBA 帧, 不直接上屏); on=0 恢复全屏直绘
void player_set_pip(int on, int w, int h);
int  player_pip_on(void);
// 取小窗最近一帧 RGBA 像素(仅 pip 模式且已有帧时返回 1); 数据由 player 持有, 下帧覆写
int  player_pip_frame(const unsigned char** rgba, int* w, int* h);

// 硬解开关(全局, 默认开)。player_hwdec_active 返回当前流是否真的在硬解
void player_set_hwdec(int on);
int  player_get_hwdec(void);
int  player_hwdec_active(Player* p);

// 枚举已注册的 ffmpeg 协议到日志(诊断用)
void log_protocols(void);

#endif
