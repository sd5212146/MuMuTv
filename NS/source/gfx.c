// MuMu TV - 渲染层实现
#include "gfx.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <ft2build.h>
#include FT_FREETYPE_H

static Framebuffer g_fb;
static u32*        g_buf;      // 当前后备缓冲(RGBA8888)
static u32         g_stride32; // 每行像素数

static FT_Library  g_ft;
static FT_Face     g_faceStd;  // 拉丁/常规
static FT_Face     g_faceCjk;  // 简体中文
static int         g_linesize = 28;

int gfxInit(void)
{
    Result rc = plInitialize(PlServiceType_User);
    if (R_FAILED(rc)) return rc;

    PlFontData f;
    if (R_SUCCEEDED(plGetSharedFontByType(&f, PlSharedFontType_Standard)))
        ; // loaded below
    else { plExit(); return -1; }

    if (FT_Init_FreeType(&g_ft)) { plExit(); return -1; }

    if (FT_New_Memory_Face(g_ft, f.address, f.size, 0, &g_faceStd)) { plExit(); return -1; }
    FT_Set_Char_Size(g_faceStd, 0, 22*64, 96, 96);

    PlFontData fc;
    if (R_SUCCEEDED(plGetSharedFontByType(&fc, PlSharedFontType_ChineseSimplified))) {
        if (FT_New_Memory_Face(g_ft, fc.address, fc.size, 0, &g_faceCjk) == 0)
            FT_Set_Char_Size(g_faceCjk, 0, 22*64, 96, 96);
        else
            g_faceCjk = NULL;
    }

    framebufferCreate(&g_fb, nwindowGetDefault(), GFX_WIDTH, GFX_HEIGHT, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&g_fb);
    return 0;
}

void gfxExit(void)
{
    framebufferClose(&g_fb);
    if (g_faceCjk) FT_Done_Face(g_faceCjk);
    if (g_faceStd) FT_Done_Face(g_faceStd);
    FT_Done_FreeType(g_ft);
    plExit();
}

void gfxBegin(void)
{
    u32 stride;
    g_buf = (u32*)framebufferBegin(&g_fb, &stride);
    g_stride32 = stride / sizeof(u32);
}

void gfxPresent(void)
{
    framebufferEnd(&g_fb);
}

void gfx_getbuf(uint32_t** buf, uint32_t* stride_pixels)
{
    if (buf) *buf = g_buf;
    if (stride_pixels) *stride_pixels = g_stride32;
}

void gfxClear(uint32_t color)
{
    if (!g_buf) return;
    // color 0xRRGGBB -> 内存 RGBA8888 little-endian: 0xAABBGGRR
    u32 px = 0xFF000000u | ((color & 0xFF) << 16) | (color & 0xFF00) | ((color >> 16) & 0xFF);
    for (u32 y = 0; y < GFX_HEIGHT; y++) {
        u32* row = g_buf + (size_t)y * g_stride32;
        for (u32 x = 0; x < GFX_WIDTH; x++) row[x] = px;
    }
}

void gfxRect(int x, int y, int w, int h, uint32_t color)
{
    if (!g_buf) return;
    u32 r = (color>>16)&0xFF, gg=(color>>8)&0xFF, b=color&0xFF;
    for (int j = y; j < y + h; j++) {
        if (j < 0 || j >= GFX_HEIGHT) continue;
        u32* row = g_buf + (size_t)j * g_stride32;
        for (int i = x; i < x + w; i++) {
            if (i < 0 || i >= GFX_WIDTH) continue;
            row[i] = 0xFF000000u | (b<<16) | (gg<<8) | r;
        }
    }
}

static inline u32 packrgb(u32 c)
{
    u32 r=(c>>16)&0xFF, g=(c>>8)&0xFF, b=c&0xFF;
    return 0xFF000000u | (b<<16) | (g<<8) | r;
}

void gfxRectA(int x, int y, int w, int h, uint32_t color, int alpha)
{
    if (!g_buf) return;
    if (alpha >= 255) { gfxRect(x,y,w,h,color); return; }
    if (alpha < 0) alpha = 0;
    u32 cr=(color>>16)&0xFF, cg=(color>>8)&0xFF, cb=color&0xFF;
    for (int j=y;j<y+h;j++){
        if (j<0||j>=GFX_HEIGHT) continue;
        u32* row = g_buf + (size_t)j*g_stride32;
        for (int i=x;i<x+w;i++){
            if(i<0||i>=GFX_WIDTH) continue;
            u32 d=row[i]; u32 dr=d&0xFF,dg=(d>>8)&0xFF,db=(d>>16)&0xFF;
            u32 nr=(cr*alpha+dr*(255-alpha))/255;
            u32 ng=(cg*alpha+dg*(255-alpha))/255;
            u32 nb=(cb*alpha+db*(255-alpha))/255;
            row[i]=0xFF000000u|(nb<<16)|(ng<<8)|nr;
        }
    }
}

void gfxRoundRect(int x, int y, int w, int h, int r, uint32_t color)
{
    if (!g_buf) return;
    u32 px = packrgb(color);
    for (int j=0;j<h;j++){
        int fy=y+j; if(fy<0||fy>=GFX_HEIGHT) continue;
        u32* row=g_buf+(size_t)fy*g_stride32;
        for(int i=0;i<w;i++){
            int fx=x+i; if(fx<0||fx>=GFX_WIDTH) continue;
            int dx=0,dy=0;
            if(i<r && j<r){dx=r-i;dy=r-j;}
            else if(i>=w-r && j<r){dx=i-(w-r-1);dy=r-j;}
            else if(i<r && j>=h-r){dx=r-i;dy=j-(h-r-1);}
            else if(i>=w-r && j>=h-r){dx=i-(w-r-1);dy=j-(h-r-1);}
            if(dx*dx+dy*dy > r*r) continue; // 圆角外跳过
            row[fx]=px;
        }
    }
}

void gfxRoundRectA(int x, int y, int w, int h, int r, uint32_t color, int alpha)
{
    if (!g_buf) return;
    if (alpha >= 255) { gfxRoundRect(x, y, w, h, r, color); return; }
    if (alpha <= 0) return;
    u32 cr = (color >> 16) & 0xFF, cg = (color >> 8) & 0xFF, cb = color & 0xFF;
    for (int j = 0; j < h; j++) {
        int fy = y + j; if (fy < 0 || fy >= GFX_HEIGHT) continue;
        u32* row = g_buf + (size_t)fy * g_stride32;
        for (int i = 0; i < w; i++) {
            int fx = x + i; if (fx < 0 || fx >= GFX_WIDTH) continue;
            if (r > 0) {
                int dx = 0, dy = 0;
                if (i < r && j < r) { dx = r - i; dy = r - j; }
                else if (i >= w - r && j < r) { dx = i - (w - r - 1); dy = r - j; }
                else if (i < r && j >= h - r) { dx = r - i; dy = j - (h - r - 1); }
                else if (i >= w - r && j >= h - r) { dx = i - (w - r - 1); dy = j - (h - r - 1); }
                if (dx * dx + dy * dy > r * r) continue;
            }
            u32 d = row[fx];
            u32 dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
            u32 nr = (cr * (u32)alpha + dr * (u32)(255 - alpha)) / 255;
            u32 ng = (cg * (u32)alpha + dg * (u32)(255 - alpha)) / 255;
            u32 nb = (cb * (u32)alpha + db * (u32)(255 - alpha)) / 255;
            row[fx] = 0xFF000000u | (nb << 16) | (ng << 8) | nr;
        }
    }
}

// 点是否在圆角矩形内
static int in_rr(int pxx, int pyy, int x, int y, int w, int h, int r)
{
    if (pxx < x || pxx >= x + w || pyy < y || pyy >= y + h) return 0;
    if (r <= 0) return 1;
    int lx = x + r, rx = x + w - 1 - r;
    int ty = y + r, by = y + h - 1 - r;
    int cx = pxx, cy = pyy;
    if (pxx < lx) cx = lx; else if (pxx > rx) cx = rx;
    if (pyy < ty) cy = ty; else if (pyy > by) cy = by;
    int dx = pxx - cx, dy = pyy - cy;
    return dx*dx + dy*dy <= r*r;
}

void gfxStrokeRoundRect(int x, int y, int w, int h, int r, int thick, uint32_t color)
{
    if (!g_buf) return;
    if (thick < 1) thick = 1;
    u32 px = packrgb(color);
    int ri = (r > thick) ? r - thick : 0;
    for (int j = y; j < y + h; j++) {
        if (j < 0 || j >= GFX_HEIGHT) continue;
        u32* row = g_buf + (size_t)j * g_stride32;
        for (int i = x; i < x + w; i++) {
            if (i < 0 || i >= GFX_WIDTH) continue;
            if (!in_rr(i, j, x, y, w, h, r)) continue;                 // 外框外跳过
            if (in_rr(i, j, x + thick, y + thick, w - 2*thick, h - 2*thick, ri)) continue; // 内圈挖空
            row[i] = px;
        }
    }
}

void gfxGradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    if (!g_buf) return;
    u32 tr=(top>>16)&0xFF,tg=(top>>8)&0xFF,tb=top&0xFF;
    u32 br=(bottom>>16)&0xFF,bg=(bottom>>8)&0xFF,bb=bottom&0xFF;
    for (int j=0;j<h;j++){
        int fy=y+j; if(fy<0||fy>=GFX_HEIGHT) continue;
        int t = h>1 ? (j*255/(h-1)) : 0;
        u32 r=(tr*(255-t)+br*t)/255, g=(tg*(255-t)+bg*t)/255, b=(tb*(255-t)+bb*t)/255;
        u32 px=0xFF000000u|(b<<16)|(g<<8)|r;
        u32* row=g_buf+(size_t)fy*g_stride32;
        for(int i=0;i<w;i++){int fx=x+i; if(fx<0||fx>=GFX_WIDTH)continue; row[fx]=px;}
    }
}

void gfxImage(int x, int y, int w, int h, const unsigned char* rgba, int iw, int ih, int cover)
{
    if (!g_buf || !rgba || iw<=0 || ih<=0 || w<=0 || h<=0) return;
    // 等比缩放: cover=取较大缩放填满并居中裁剪; 否则取较小缩放完整显示
    double a = (double)w / iw, b = (double)h / ih;
    double s = cover ? (a > b ? a : b) : (a < b ? a : b);
    int sw = (int)(iw * s), sh = (int)(ih * s);
    int offx = (w - sw) / 2, offy = (h - sh) / 2;   // 相对盒子的居中偏移(可为负)
    for (int j = 0; j < h; j++) {
        int fy = y + j; if (fy < 0 || fy >= GFX_HEIGHT) continue;
        int sy2 = j - offy; if (sy2 < 0 || sy2 >= sh) continue;   // 源局部坐标(修复前误减了屏幕 y)
        int srcy = (int)(sy2 / s); if (srcy >= ih) srcy = ih - 1;
        u32* drow = g_buf + (size_t)fy * g_stride32;
        for (int i = 0; i < w; i++) {
            int fx = x + i; if (fx < 0 || fx >= GFX_WIDTH) continue;
            int sx2 = i - offx; if (sx2 < 0 || sx2 >= sw) continue;
            int srcx = (int)(sx2 / s); if (srcx >= iw) srcx = iw - 1;
            const unsigned char* p = rgba + ((size_t)srcy * iw + srcx) * 4;
            u32 sa = p[3];
            if (sa == 0) continue;
            u32 d = drow[fx]; u32 dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
            u32 nr, ng, nb;
            if (sa == 255) { nr = p[0]; ng = p[1]; nb = p[2]; }
            else { nr = (p[0]*sa + dr*(255-sa))/255; ng = (p[1]*sa + dg*(255-sa))/255; nb = (p[2]*sa + db*(255-sa))/255; }
            drow[fx] = 0xFF000000u | (nb << 16) | (ng << 8) | nr;
        }
    }
}

void gfxImageRound(int x, int y, int w, int h, const unsigned char* rgba, int iw, int ih, int cover, int r)
{
    if (!g_buf || !rgba || iw<=0 || ih<=0 || w<=0 || h<=0) return;
    if (r < 0) r = 0;
    if (r*2 > w) r = w/2;
    if (r*2 > h) r = h/2;
    double a = (double)w / iw, b = (double)h / ih;
    double s = cover ? (a > b ? a : b) : (a < b ? a : b);
    int sw = (int)(iw * s), sh = (int)(ih * s);
    int offx = (w - sw) / 2, offy = (h - sh) / 2;
    for (int j = 0; j < h; j++) {
        int fy = y + j; if (fy < 0 || fy >= GFX_HEIGHT) continue;
        int sy2 = j - offy; if (sy2 < 0 || sy2 >= sh) continue;
        int srcy = (int)(sy2 / s); if (srcy >= ih) srcy = ih - 1;
        u32* drow = g_buf + (size_t)fy * g_stride32;
        for (int i = 0; i < w; i++) {
            int fx = x + i; if (fx < 0 || fx >= GFX_WIDTH) continue;
            // 仅四角区域做圆角判定(内部像素直接过)
            if ((i < r || i >= w - r) && (j < r || j >= h - r)) {
                if (!in_rr(fx, fy, x, y, w, h, r)) continue;
            }
            int sx2 = i - offx; if (sx2 < 0 || sx2 >= sw) continue;
            int srcx = (int)(sx2 / s); if (srcx >= iw) srcx = iw - 1;
            const unsigned char* p = rgba + ((size_t)srcy * iw + srcx) * 4;
            u32 sa = p[3];
            if (sa == 0) continue;
            u32 d = drow[fx]; u32 dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
            u32 nr, ng, nb;
            if (sa == 255) { nr = p[0]; ng = p[1]; nb = p[2]; }
            else { nr = (p[0]*sa + dr*(255-sa))/255; ng = (p[1]*sa + dg*(255-sa))/255; nb = (p[2]*sa + db*(255-sa))/255; }
            drow[fx] = 0xFF000000u | (nb << 16) | (ng << 8) | nr;
        }
    }
}

static void blendGlyph(FT_Bitmap* bm, int x, int y, u32 r, u32 g, u32 b)
{
    if (bm->pixel_mode != FT_PIXEL_MODE_GRAY) return;
    u8* src = bm->buffer;
    for (unsigned ty = 0; ty < bm->rows; ty++) {
        int fy = y + (int)ty;
        if (fy < 0 || fy >= GFX_HEIGHT) { src += bm->pitch; continue; }
        u32* row = g_buf + (size_t)fy * g_stride32;
        for (unsigned tx = 0; tx < bm->width; tx++) {
            int fx = x + (int)tx;
            if (fx < 0 || fx >= GFX_WIDTH) continue;
            u32 a = src[tx];
            if (!a) continue;
            u32 dst = row[fx];
            u32 dr = dst & 0xFF, dg = (dst>>8)&0xFF, db = (dst>>16)&0xFF;
            u32 nr = (r*a + dr*(255-a)) / 255;
            u32 ng = (g*a + dg*(255-a)) / 255;
            u32 nb = (b*a + db*(255-a)) / 255;
            row[fx] = 0xFF000000u | (nb<<16) | (ng<<8) | nr;
        }
        src += bm->pitch;
    }
}

void gfxText(int x, int y, const char* utf8, uint32_t color)
{
    if (!g_buf || !utf8) return;
    u32 r=(color>>16)&0xFF, g=(color>>8)&0xFF, b=color&0xFF;
    int penx = x;
    const uint8_t* s = (const uint8_t*)utf8;
    uint32_t cp;
    while (*s) {
        ssize_t n = decode_utf8(&cp, s);
        if (n <= 0) break;
        s += n;
        if (cp == '\n') { penx = x; y += g_linesize; continue; }

        // 选面: 先标准, glyph 缺失则用中文面
        FT_Face face = g_faceStd;
        FT_UInt gi = FT_Get_Char_Index(face, cp);
        if (gi == 0 && g_faceCjk) { face = g_faceCjk; gi = FT_Get_Char_Index(face, cp); }
        if (gi == 0) { penx += 12; continue; } // 缺字给点间距

        if (FT_Load_Glyph(face, gi, FT_LOAD_DEFAULT)) continue;
        if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL)) continue;

        FT_GlyphSlot sl = face->glyph;
        blendGlyph(&sl->bitmap, penx + sl->bitmap_left, y - sl->bitmap_top, r, g, b);
        penx += sl->advance.x >> 6;
    }
}

void gfxTextf(int x, int y, uint32_t color, const char* fmt, ...)
{
    char buf[512];
    va_list va; va_start(va, fmt);
    vsnprintf(buf, sizeof(buf), fmt, va);
    va_end(va);
    gfxText(x, y, buf, color);
}

// 取字符对应字面(先标准面, 缺字用简体面), 与 gfxText 一致
static FT_Face face_for(uint32_t cp, FT_UInt* gi_out)
{
    FT_Face face = g_faceStd;
    FT_UInt gi = face ? FT_Get_Char_Index(face, cp) : 0;
    if (gi == 0 && g_faceCjk) { face = g_faceCjk; gi = FT_Get_Char_Index(face, cp); }
    *gi_out = gi;
    return face;
}

int gfx_text_w(const char* utf8)
{
    if (!utf8 || !g_faceStd) return 0;
    const uint8_t* s = (const uint8_t*)utf8;
    int w = 0;
    uint32_t cp;
    while (*s) {
        ssize_t n = decode_utf8(&cp, s);
        if (n <= 0) break;
        s += n;
        if (cp == '\n') continue;
        FT_UInt gi = 0;
        FT_Face face = face_for(cp, &gi);
        if (gi == 0) { w += 12; continue; }
        if (FT_Load_Glyph(face, gi, FT_LOAD_DEFAULT)) { w += 12; continue; }
        w += face->glyph->advance.x >> 6;
    }
    return w;
}

void gfxTextSize(int x, int y, const char* utf8, uint32_t color, int pt)
{
    if (!g_faceStd) return;
    if (pt < 6) pt = 6;
    FT_Set_Char_Size(g_faceStd, 0, pt*64, 96, 96);
    if (g_faceCjk) FT_Set_Char_Size(g_faceCjk, 0, pt*64, 96, 96);
    gfxText(x, y, utf8, color);
    FT_Set_Char_Size(g_faceStd, 0, 22*64, 96, 96);
    if (g_faceCjk) FT_Set_Char_Size(g_faceCjk, 0, 22*64, 96, 96);
}

int gfx_text_w_size(const char* utf8, int pt)
{
    if (!g_faceStd) return 0;
    if (pt < 6) pt = 6;
    FT_Set_Char_Size(g_faceStd, 0, pt*64, 96, 96);
    if (g_faceCjk) FT_Set_Char_Size(g_faceCjk, 0, pt*64, 96, 96);
    int w = gfx_text_w(utf8);
    FT_Set_Char_Size(g_faceStd, 0, 22*64, 96, 96);
    if (g_faceCjk) FT_Set_Char_Size(g_faceCjk, 0, 22*64, 96, 96);
    return w;
}

int gfx_text_baseline(int y_top, int box_h)
{
    if (!g_faceStd) return y_top + box_h/2;
    long asc  = g_faceStd->size->metrics.ascender  >> 6;      // baseline 上方
    long desc = -(g_faceStd->size->metrics.descender >> 6);   // baseline 下方(descender 为负)
    long total = asc + desc;
    if (total <= 0) return y_top + box_h/2;
    return (int)(y_top + (box_h - total)/2 + asc);
}

void gfx_text_fit(const char* utf8, int maxpx, char* out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!utf8) { out[0] = 0; return; }
    if (gfx_text_w(utf8) <= maxpx) { snprintf(out, cap, "%s", utf8); return; }

    char tmp[256];
    size_t o = 0;
    int ell = gfx_text_w("\u2026");
    int acc = 0;
    const uint8_t* s = (const uint8_t*)utf8;
    uint32_t cp;
    while (*s) {
        ssize_t n = decode_utf8(&cp, s);
        if (n <= 0) break;
        char seg[8];
        if ((size_t)n >= sizeof(seg)) n = (ssize_t)sizeof(seg) - 1;
        memcpy(seg, s, (size_t)n);
        seg[n] = 0;
        s += n;
        int w = gfx_text_w(seg);
        if (acc + w + ell > maxpx) break;
        if (o + (size_t)n >= sizeof(tmp)) break;
        memcpy(tmp + o, seg, (size_t)n);
        o += (size_t)n;
        acc += w;
    }
    tmp[o] = 0;
    snprintf(out, cap, "%s\u2026", tmp);
}

void gfxLine(int x0, int y0, int x1, int y1, uint32_t color, int thick)
{
    if (!g_buf) return;
    u32 px = packrgb(color);
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    int err = adx - ady;
    int t = thick < 1 ? 1 : thick;
    while (1) {
        for (int oy = 0; oy < t; oy++)
            for (int ox = 0; ox < t; ox++) {
                int px2 = x0 + ox, py2 = y0 + oy;
                if (px2 >= 0 && px2 < GFX_WIDTH && py2 >= 0 && py2 < GFX_HEIGHT)
                    g_buf[(size_t)py2 * g_stride32 + px2] = px;
            }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -ady) { err -= ady; x0 += sx; }
        if (e2 <  adx) { err += adx; y0 += sy; }
    }
}
