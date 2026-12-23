// MuMu TV - 屏幕虚拟键盘(手柄输入 URL 等 ASCII)
#ifndef MUMU_KBD_H
#define MUMU_KBD_H
#include <switch.h>

#define KBD_MAXLEN 512

typedef struct {
    char text[KBD_MAXLEN];
    int  len;
    int  r, c;         // 光标所在键位
    const char* title;
    int  done;         // 0编辑 1确认 -1取消
} Keyboard;

void kbd_open(Keyboard* kb, const char* title, const char* initial);
// 每帧调用: 绘制并处理按键; 返回 0=编辑中,1=确认,2=取消
int  kbd_update(Keyboard* kb, u64 kDown);

#endif
