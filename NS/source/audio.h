// MuMu TV - 流式音频输出(libaudren), 48kHz 立体声 s16, 后台线程 + 环形缓冲
#ifndef MUMU_AUDIO_H
#define MUMU_AUDIO_H
#include <stdint.h>

// 初始化成功返回 0;失败返回非 0(调用方可忽略音频继续放像)
int  audio_start(void);
// 写入交织的 s16 立体声帧(frames = 每声道样本数)。满时按 drop 处理,不长期阻塞。
void audio_push(const int16_t* interleaved, int frames);
// 清空缓冲(切源/停止时调用)
void audio_flush(void);
void audio_stop(void);
int  audio_running(void);
// 音量 0.0~1.0(在音频线程内应用, 线程安全)
void audio_set_volume(float v);
// 当前缓冲区内音频时长(毫秒), 用于视频对齐主时钟
int  audio_buffered_ms(void);
// 环形缓冲 + 已交给硬件但未播完的总延迟(毫秒), 音画同步用它更准
int  audio_latency_ms(void);
// 打印音频链路计数到日志(排障: 到底是没送数据, 还是 voice 没播)
void audio_diag(void);

#endif
