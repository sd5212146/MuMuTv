// MuMu TV - 虚拟键盘实现
#include "kbd.h"
#include "gfx.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>

#define COLS 10
#define ROWS 5
#define KEY_W 112
#define KEY_H 82
#define KBD_X 40
#define KBD_Y 300

// 哨兵: 0x7F=退格 0x0D=确定
static const char GRID[ROWS][COLS] = {
    {'1','2','3','4','5','6','7','8','9','0'},
    {'q','w','e','r','t','y','u','i','o','p'},
    {'a','s','d','f','g','h','j','k','l','.'},
    {'z','x','c','v','b','n','m','/',':','-'},
    {'@','?','&','_','%',' ','~', 0x7F, 0x0D, '#'}, // ' ' 空格, DEL, OK
};

static void key_label(char k, char* out)
{
    if (k == 0x7F) { snprintf(out, 8, "<= DEL"); return; }
    if (k == 0x0D) { snprintf(out, 8, "OK");      return; }
    if (k == ' ')  { snprintf(out, 8, "SPACE");   return; }
    out[0] = k; out[1] = 0;
}

void kbd_open(Keyboard* kb, const char* title, const char* initial)
{
    memset(kb, 0, sizeof(*kb));
    kb->title = title;
    if (initial) {
        snprintf(kb->text, sizeof(kb->text), "%s", initial);
        kb->len = (int)strlen(kb->text);
    }
    kb->r = 0; kb->c = 0;
    kb->done = 0;
}

static void press(Keyboard* kb, char k)
{
    if (k == 0x7F) { if (kb->len > 0) kb->text[--kb->len] = 0; return; }
    if (k == 0x0D) { kb->done = 1; return; }
    if (kb->len < KBD_MAXLEN-1) { kb->text[kb->len++] = k; kb->text[kb->len] = 0; }
}

int kbd_update(Keyboard* kb, u64 kDown)
{
    if (kDown & HidNpadButton_Up)    kb->r = (kb->r + ROWS - 1) % ROWS;
    if (kDown & HidNpadButton_Down)  kb->r = (kb->r + 1) % ROWS;
    if (kDown & HidNpadButton_Left)  kb->c = (kb->c + COLS - 1) % COLS;
    if (kDown & HidNpadButton_Right) kb->c = (kb->c + 1) % COLS;

    if (kDown & HidNpadButton_X) { if (kb->len > 0) kb->text[--kb->len] = 0; }      // X 也当退格
    if (kDown & HidNpadButton_Y) { kb->len = 0; kb->text[0] = 0; }                  // Y 清空
    if (kDown & HidNpadButton_A) press(kb, GRID[kb->r][kb->c]);
    if (kDown & HidNpadButton_B) { kb->done = -1; }

    // 绘制
    gfxBegin();
    gfxClear(0x0E1219);
    gfxTextf(40, 60, 0xFFFFFF, "%s", kb->title ? kb->title : "Input");
    // 输入框
    gfxRect(40, 84, GFX_WIDTH - 80, 60, 0x1A222E);
    gfxTextf(56, 124, 0x4FC3F7, "%s", kb->text);

    char buf[8];
    for (int r = 0; r < ROWS; r++) {
        for (int c = 0; c < COLS; c++) {
            int x = KBD_X + c * KEY_W;
            int y = KBD_Y + r * KEY_H;
            int sel = (r == kb->r && c == kb->c);
            gfxRect(x+4, y+4, KEY_W-8, KEY_H-8, sel ? 0x2D5F8A : 0x1E2836);
            key_label(GRID[r][c], buf);
            // 居中一点绘制
            int tw = (int)strlen(buf) * 13;
            gfxTextf(x + (KEY_W - tw)/2, y + KEY_H/2 + 8,
                     sel ? 0xFFFFFF : 0xC4CDD6, buf);
        }
    }
    gfxTextf(40, GFX_HEIGHT - 30, 0x6C7A89,
             "D-pad:move  A/X:input/del  Y:clear  B:cancel");
    gfxPresent();
    usleep(80000);

    if (kb->done == 1)  return 1;
    if (kb->done == -1) return 2;
    return 0;
}
