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
static int patch_call(u32 at, u32 orig, const char *name) {
    u32 t = hle_lookup("arcexe", name);
    if (!t || rd8(at) != 0xE8) return -1;
    u32 to = at + 5 + rd32(at + 1);
    if (to != orig && (to < THUNK_BASE || to >= THUNK_BASE + MAX_THUNKS * 4)) return -1;
    if (to != t) { wr32(at + 1, t - at - 5); return 1; }
    return 0;
}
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
    int rx = patch_call(GO_MX, 0x44CCF0, "ui_go_mx");
    int ry = patch_call(GO_MY, 0x604E70, "ui_go_my");
    if (rx > 0 || ry > 0) changed = 1;
    if (rx < 0 || ry < 0) emu_log("uifix: game over menu not as expected");
    if (changed) jit_flush();
}
static int uifix_was_over, uifix_looked, uifix_prev = -1;
extern volatile int uifix_request;
static void on_load(void) { uifix_was_over = uifix_looked = 0; uifix_prev = -1; uifix_request = 0; apply(); }

/* "마지막 장소로" on the game over menu goes back to the save slot last saved or loaded in the game ([LAST]); with none
   (someone who only used the app's saves) it does nothing. Then it takes the newest save file in the game, and with no
   such file the app is asked to load its own newest save. */
#define LAST 0x930178u
volatile int uifix_request;
/* LAST is the zero-based row in index.sav, not the numeric filename.
   Keep a valid in-game selection. Recover stale rows from old quick saves. */
static u32 save_le32(const u8 *p) {
    return p[0] | ((u32)p[1]<<8) | ((u32)p[2]<<16) | ((u32)p[3]<<24);
}
static int game_save_row(u32 current) {
    extern s64 host_mtime(const char *);
    VFile *idx = vfs_open("save/index.sav");
    if (!idx) return -1;
    u8 hdr[4], rec[100];
    int best = -1;
    s64 best_time = -2;
    if (vfs_read(idx, 0, hdr, 4) != 4) goto done;
    u32 count = save_le32(hdr);
    if (count > 10000 || vfs_size(idx) < 4 + count * 100) goto done;
    for (u32 i=0; i<count; ++i) {
        if (vfs_read(idx, 4 + i*100, rec, sizeof rec) != sizeof rec) { best=-1; break; }
        u32 id = save_le32(rec+0x5c);
        if (id > 999999999u) continue;
        char rel[64], path[1400];
        snprintf(rel, sizeof rel, "save/%u.sav", id);
        u32 size = 0;
        if (vfs_stat(rel, &size) != 1 || !size) continue;
        if (i == current) { best=(int)i; break; }
        snprintf(path, sizeof path, "%s/files/%s", cfg.save_dir, rel);
        s64 t = host_mtime(path);
        if (best < 0 || t > best_time) { best=(int)i; best_time=t; }
    }
done:
    vfs_close(idx);
    return best;
}
void uifix_tick(void) {
    int over = over_menu();
    if (!over) { uifix_was_over = uifix_looked = 0; uifix_prev = -1; return; }
    if (!uifix_was_over) { uifix_was_over = 1; uifix_looked = 0; uifix_prev = -1; }
    if (!uifix_looked) {
        uifix_looked = 1;
        u32 previous = rd32(LAST);
        int row = game_save_row(previous);
        if ((u32)row != previous) {
            wr32(LAST, (u32)row);
            emu_log("uifix: last place row %d", row);
        }
    }
    if (rd32(LAST) != 0xffffffffu) return;
    u32 m = rd32(rd32(0x6A4758) + 0xb54); if (!m) return;
    int ch = (s32)rd32(m + 0x65c);
    if (ch == 0 && uifix_prev != 0) { uifix_request = 1; emu_log("uifix: no last place, asking the app"); }
    uifix_prev = ch;
}
void uifix_init(void) {
    hle_register("arcexe", "ui_go_mx", 0, go_mx);
    hle_register("arcexe", "ui_go_my", 0, go_my);
    state_on_load(on_load); apply();
    emu_log("uifix: %dx%d", GW, GH);
}
int emu_ui_request(void) { if (!uifix_request) return 0; uifix_request = 0; return 1; }
