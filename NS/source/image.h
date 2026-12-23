// MuMu TV - 图片: 从内存/URL 解码 JPEG/PNG 为 RGBA, 带小缓存(用于海报预览)
#ifndef MUMU_IMAGE_H
#define MUMU_IMAGE_H
#include <stddef.h>

typedef struct {
    unsigned char* rgba; // w*h*4
    int w, h;
} Image;

// 解码内存中的 jpeg/png; 成功返回0
int  img_decode_mem(const unsigned char* data, size_t len, Image* out);
void img_free(Image* img);

// 通过缓存按 url(支持 http(s):// 与 sdmc:/ 路径)取图; 命中返回指针, 失败返回 NULL
// 返回的 Image 由缓存持有, 调用方不要 free
const Image* img_get_cached(const char* url);
// 仅查缓存(不触发下载); 命中返回指针否则 NULL
// 注意: 绘制海报时请用 img_frame_begin/end 包住整帧, 否则后台线程可能回收正在画的图
const Image* img_peek(const char* url);

// 主线程每帧绘制前后调用(保护缓存不被后台线程就地释放)
void img_frame_begin(void);
void img_frame_end(void);

// 后台预取线程: 入队后异步下载解码, UI 只用 img_peek 取结果
void img_prefetch_start(void);
void img_prefetch_stop(void);
void img_prefetch(const char* url);
void img_prefetch_clear(void);
void img_prefetch_pause(int on);      // 播放时暂停, 不抢带宽

// 清空缓存(切订阅时可调用)
void img_cache_clear(void);

#endif
