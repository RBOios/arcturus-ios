/* Windows the game made for 640x480, on a larger screen. The game draws them blown up to the screen's height and centred
   (s = GH / 480 when the screen is wider than 4:3), but two kinds of them test the mouse as if they were not:
     - the yes / no box (quit the game, back to the title: 0x49FF92, 0x5FBD80, 0x6089C0) turns the mouse into 640x480 by
       stretching each axis on its own (x * 640 / GW), so on a 16:9 screen "no" falls inside the "yes" rectangle;
     - the game over menu (frame mode 10, widget 0x60323E) places its lines at the screen's centre less 320 / 240 without
       any scaling, and compares the raw mouse with that, so nothing that is drawn can be clicked.
   The first is mended by moving the rectangles (immediates of the four "mov [ebp-..], imm32" per box) to where the
   boxes are drawn; the second by giving that widget's two reads of the mouse a pointer moved from where things are drawn
   to where it looks for them. Code bytes are only written when they are what we expect, outside translated code. */
#include "emu.h"
#include "api.h"
#include "state.h"
#include "vfs.h"
#include <string.h>

/* where a point of the 640x480 layout is drawn on the game's screen */
void ui_scale(float *s, float *ox, float *oy) {
    float k = (float)GW / 640.0f, l = (float)GH / 480.0f; *s = k < l ? k : l;
    *ox = ((float)GW - 640.0f * *s) / 2; *oy = ((float)GH - 480.0f * *s) / 2;
}
int ui_x(int x) { float s, ox, oy; ui_scale(&s, &ox, &oy); return (int)(x * s + ox + 0.5f); }
int ui_y(int y) { float s, ox, oy; ui_scale(&s, &ox, &oy); return (int)(y * s + oy + 0.5f); }
int ui_x640(int x) { float s, ox, oy; ui_scale(&s, &ox, &oy); return (int)((x - ox) / s + 0.5f); }
int ui_y640(int y) { float s, ox, oy; ui_scale(&s, &ox, &oy); return (int)((y - oy) / s + 0.5f); }

/* yes / no boxes: the C7 45 xx imm32 of left, top, right, bottom of "yes" and of "no" */
static const u32 BOX[3] = { 0x49FFF0, 0x5FBDA8, 0x6089F2 };
static const s8 DISP[8] = { -0x28, -0x24, -0x20, -0x1C, -0x14, -0x10, -0x0C, -0x08 };
static const u16 RECT[8] = { 0x1BE, 0x169, 0x1E9, 0x18A, 0x1F7, 0x16B, 0x22E, 0x187 };
static int box_at(u32 a, int *step) {
    /* the eight stores, with "mov [ebp-0x18], 1" and "mov [ebp-4], 0" (7 bytes each) after the fourth and the eighth */
    u32 p = a;
    for (int i = 0; i < 8; i++) {
        if (rd8(p) != 0xC7 || rd8(p + 1) != 0x45 || (s8)rd8(p + 2) != DISP[i]) return 0;
        step[i] = (int)(p + 3); p += 7; if (i == 3) p += 7;
    }
    return 1;
}
/* the game over widget's reads of the mouse: call 0x44CCF0 (x) and call 0x604E70 (y) */
#define GO_MX 0x60324Cu
#define GO_MY 0x603259u
static int call_to(u32 a, u32 t) { return rd8(a) == 0xE8 && a + 5 + rd32(a + 1) == t; }
static u32 thunk_x, thunk_y;
static int over_menu(void) { u32 f = rd32(0x6A4758); return f && rd32(f + 0x64) == 10; }
static void go_mx(void) {
    s32 x = (s32)rd32(C.r[ECX] + 0x14);
    if (over_menu()) x = ui_x640(x) + (s32)rd32(0x9349E0);     /* drawn at (x - ox) / s in the 640 layout, looked for at layout + centre - 320 */
    hle_ret((u32)x);
}
static void go_my(void) {
    s32 y = (s32)rd32(C.r[ECX] + 0x18);
    if (over_menu()) y = ui_y640(y) + (s32)rd32(0x9349DC);
    hle_ret((u32)y);
}

static void apply(void) {
    int changed = 0;
    for (int b = 0; b < 3; b++) {
        int at[8]; if (!box_at(BOX[b], at)) { emu_log("uifix: yes/no box %x not as expected", BOX[b]); continue; }
        for (int i = 0; i < 8; i++) {
            /* the game compares x * 640 / GW and y * 480 / GH with these */
            int v = i % 2 == 0 ? ui_x(RECT[i]) * 640 / GW : ui_y(RECT[i]) * 480 / GH;
            if (rd32((u32)at[i]) != (u32)v) { wr32((u32)at[i], (u32)v); changed = 1; }
        }
    }
    if (thunk_x) {
        if (call_to(GO_MX, 0x44CCF0)) { wr32(GO_MX + 1, thunk_x - GO_MX - 5); changed = 1; }
        if (call_to(GO_MY, 0x604E70)) { wr32(GO_MY + 1, thunk_y - GO_MY - 5); changed = 1; }
        if (!call_to(GO_MX, thunk_x) || !call_to(GO_MY, thunk_y)) emu_log("uifix: game over menu not as expected");
    }
    if (changed) jit_flush();
}
static void on_load(void) { apply(); }

/* "마지막 장소로" on the game over menu goes back to the save last saved or loaded in the game ([LAST], a row of
   save/index.sav: a row count, then 100-byte rows whose +0x5c is the save number); with none (someone who only
   used the app's saves) it does nothing. On entering the menu the newest save file in the game is taken instead,
   and with no such file the app is asked to load its own newest save. */
#define LAST 0x930178u
volatile int uifix_request;
static int newest_index_row(void) {
    extern s64 host_mtime(const char *);
    VFile *v = vfs_open("save/index.sav"); if (!v) return -1;
    u32 size = vfs_size(v), count = 0;
    if (size < 4 || vfs_read(v, 0, &count, 4) != 4 || count > 10000) { vfs_close(v); return -1; }
    s32 cur = (s32)rd32(LAST);
    int best = -1; s64 bt = -2;
    for (u32 row = 0; row < count; row++) {
        u32 off = 4 + row * 100, no = 0;
        if (off + 100 > size) break;
        if ((s32)row == cur) continue;
        if (vfs_read(v, off + 0x5c, &no, 4) != 4 || no > 999999999u) continue;
        char rel[64], hp[1400]; u32 sz = 0;
        snprintf(rel, sizeof rel, "save/%u.sav", no);
        if (vfs_stat(rel, &sz) != 1 || !sz) continue;
        snprintf(hp, sizeof hp, "%s/files/%s", cfg.save_dir, rel);
        s64 t = host_mtime(hp);
        if (t > bt) { bt = t; best = (int)row; }
    }
    vfs_close(v);
    return best;
}
void uifix_tick(void) {
    static int was_over, looked, prev = -1;
    int over = over_menu();
    if (!over) { was_over = looked = 0; prev = -1; return; }
    if (!was_over) { was_over = 1; looked = 0; prev = -1; }
    if (!looked) {
        looked = 1;
        int row = newest_index_row();
        if (row >= 0 && row != (s32)rd32(LAST)) { wr32(LAST, (u32)row); emu_log("uifix: last place row %d", row); }
    }
    if ((s32)rd32(LAST) != -1) return;
    u32 m = rd32(rd32(0x6A4758) + 0xb54); if (!m) return;
    int ch = (s32)rd32(m + 0x65c);
    if (ch == 0 && prev != 0) { uifix_request = 1; emu_log("uifix: no last place, asking the app"); }
    prev = ch;
}
void uifix_init(void) {
    thunk_x = hle_thunk_addr(hle_register("arcexe", "ui_go_mx", 0, go_mx));
    thunk_y = hle_thunk_addr(hle_register("arcexe", "ui_go_my", 0, go_my));
    state_on_load(on_load); apply();
    emu_log("uifix: %dx%d", GW, GH);
}
int emu_ui_request(void) { if (!uifix_request) return 0; uifix_request = 0; return 1; }
