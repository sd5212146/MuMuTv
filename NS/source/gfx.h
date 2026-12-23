// MuMu TV - 渲染层: libnx 帧缓冲 + 系统共享字体(FreeType) 文字绘制
#ifndef MUMU_GFX_H
#define MUMU_GFX_H
#include <switch.h>
#include <stdint.h>

#define GFX_WIDTH  1280
#define GFX_HEIGHT 720

// 初始化帧缓冲与系统字体(标准 + 简体中文)
int  gfxInit(void);
void gfxExit(void);

// 每帧: 先 begin 拿到后备缓冲, 绘制, 再 present
void gfxBegin(void);
void gfxPresent(void);
// 取当前后备缓冲(gfxBegin 之后有效): buf 为像素指针, stride 为每行像素数
void gfx_getbuf(uint32_t** buf, uint32_t* stride_pixels);

// 背景/矩形/文字(color = 0xRRGGBB)
void gfxClear(uint32_t color);
void gfxRect(int x, int y, int w, int h, uint32_t color);
void gfxText(int x, int y, const char* utf8, uint32_t color);
void gfxTextf(int x, int y, uint32_t color, const char* fmt, ...);
// 指定字号(磅)绘制, 用于小号版本号等; 画完自动恢复默认字号
void gfxTextSize(int x, int y, const char* utf8, uint32_t color, int pt);
// 文本像素宽度(用于居中/截断)
int  gfx_text_w(const char* utf8);
// 指定字号下的文本像素宽度
int  gfx_text_w_size(const char* utf8, int pt);
// 在 [y_top, y_top+box_h] 内垂直居中当前字体时, gfxText 应使用的基线 y
int  gfx_text_baseline(int y_top, int box_h);
// 按宽度截断(超出加省略号), 结果写入 out
void gfx_text_fit(const char* utf8, int maxpx, char* out, size_t cap);

// 美化图元
void gfxRoundRect(int x, int y, int w, int h, int r, uint32_t color);
// 半透明圆角矩形 (alpha 0~255), 用于播放器 OSD 面板
void gfxRoundRectA(int x, int y, int w, int h, int r, uint32_t color, int alpha);
// 圆角矩形描边(只画框线, 中间透明), thick 为线宽 —— 用于完整选中框
void gfxStrokeRoundRect(int x, int y, int w, int h, int r, int thick, uint32_t color);
void gfxGradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
// 将 RGBA 图缩放到 (x,y,w,h); cover=1 裁剪填满, 0=完整显示(留边)
void gfxImage(int x, int y, int w, int h, const unsigned char* rgba, int iw, int ih, int cover);
// 圆角裁剪版贴图: r 为圆角半径(像素)
void gfxImageRound(int x, int y, int w, int h, const unsigned char* rgba, int iw, int ih, int cover, int r);
// 半透明矩形 (alpha 0~255)
void gfxRectA(int x, int y, int w, int h, uint32_t color, int alpha);
// 直线(Bresenham), thick 为线宽像素
void gfxLine(int x0, int y0, int x1, int y1, uint32_t color, int thick);

#endif
