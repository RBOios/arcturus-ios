#pragma once
#include "emu.h"
#define MAX_WND 32
#define MAX_MSGQ 256
typedef struct {
    int used; u32 wndproc, parent, style, exstyle; s32 x, y, w, h; u32 id, userdata; int cls; int invalid; u32 extra[8]; u32 title; int z; u32 rgn; u32 inst;
    u32 dlgproc, dlgres; int dlgend; u32 menu;
} Wnd;
typedef struct { int used; char name[40]; u32 wndproc, style, hcursor, hbr, hicon, menu, extra, inst; } WClass;
typedef struct { u32 hwnd, msg, wp, lp, time; s32 x, y; } Msg;
typedef struct { int used; u32 hwnd, id, interval, proc; double due; } Timer;
typedef struct {
    Wnd w[MAX_WND]; WClass cls[24]; Msg q[MAX_MSGQ]; int qn; Timer t[16];
    u8 keys[256]; s32 cx, cy; int show_count; u32 cursor, focus, capture, main_hwnd, active; int quit; u32 quit_code; int zc; u32 msgpos; int nmsgid; char msgid[16][40];
} UState;
extern UState U;
#define HWND_OF(i) (0x10000u + (u32)(i) * 4)
Wnd *W(u32 h);
u32  user_send(u32 hwnd, u32 msg, u32 wp, u32 lp);
void user_input_push(int type, int a, int b);
void user_pump_input(void);
int  user_key_held(int vk);
void user_screen_rect(u32 hwnd, s32 *x, s32 *y, s32 *w, s32 *h);
void win_invalidate(u32 hwnd);
static inline void win_destroyed(int idx) { (void)idx; }
int guest_format(char *out, int cap, const char *f, u32 va);
u8 vk_to_dik(int vk);
extern char user_msgbox_text[512]; extern volatile int user_msgbox_seq;
