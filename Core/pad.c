/* Controller: turns "functions" (arrows, confirm, cancel, camera ...) into what the screen that is showing understands.
   Some of the game's screens only listen to the mouse (diary, shops, save/load, world map): there the arrows and the stick move
   the pointer and confirm clicks. Everything else is played with the keys of the preset chosen in the game. */
#include "emu.h"
#include "api.h"
#include "user.h"
#include "state.h"
#include <math.h>
#include <stdlib.h>

extern volatile u32 game_loop; extern const char *game_frame(int *mode); extern int mouse_enabled(void); extern void state_on_load(void (*)(void));
/* the game draws its 640x480 windows blown up to the screen's height and centred: spots are given for 640x480 (uifix.c) */
extern int ui_x(int x), ui_y(int y), ui_x640(int x), ui_y640(int y);
static volatile u32 btn, latch; static volatile float ax[4]; static volatile float ptr_speed = 400;
/* latch: presses the game has not seen yet, set before btn so that one press is never taken for two */
void emu_pad_button(int f, int down) { if (f < 0 || f >= PAD_COUNT) return; if (down) { if (!(btn >> f & 1)) __atomic_or_fetch(&latch, 1u << f, __ATOMIC_SEQ_CST); __atomic_or_fetch(&btn, 1u << f, __ATOMIC_SEQ_CST); } else __atomic_and_fetch(&btn, ~(1u << f), __ATOMIC_SEQ_CST); }
void emu_pad_sticks(float lx, float ly, float rx, float ry) { ax[0] = lx; ax[1] = ly; ax[2] = rx; ax[3] = ry; }
void emu_pad_release(void) { btn = latch = 0; ax[0] = ax[1] = ax[2] = ax[3] = 0; }
void emu_pad_speed(float px_per_s) { ptr_speed = px_per_s; }

enum { S_KEYS, S_FIELD, S_BATTLE, S_WINDOW, S_AREAMAP, S_QUIT, S_TITLELOAD, S_WORLDMAP };
static int screen(void) {
    switch (game_loop) { case 0x49FF1D: case 0x4A018A: case 0x608B8C: return S_QUIT; case 0x5FCDB6: return S_TITLELOAD; case 0x6080F9: return S_WORLDMAP; case 0x49ACE4: break; default: return S_KEYS; }
    int m; game_frame(&m); switch (m) { case 0: case 6: return S_FIELD; case 1: case 4: case 7: case 9: case 10: return S_WINDOW; case 2: case 3: return S_BATTLE; case 8: return S_AREAMAP; } return S_KEYS;
}
/* 1 while only the mouse works: the app shows the difference in its help */
int emu_pad_pointer(void) { return screen() >= S_WINDOW && screen() != S_AREAMAP; }

/* keys of the game's six presets: confirm, cancel, camera left/right, camera up/down */
static const u8 preset[6][6] = { { 0x11, 0x12, 0x51, 0x57, 0x41, 0x5A }, { 0x5A, 0x58, 0x51, 0x57, 0x41, 0x53 }, { 0x11, 0x12, 0x25, 0x27, 0x26, 0x28 }, { 0x11, 0x0D, 0x2E, 0x22, 0x24, 0x23 }, { 0x11, 0x12, 0x2D, 0x24, 0x23, 0x2E }, { 0x2E, 0x22, 0x2D, 0x21, 0x24, 0x23 } };
static int ctl(int i) { u32 p = rd32(0x9306C0); if (p < 1 || p > 6) p = 1; return preset[p - 1][i]; }

static u8 sent[256]; static int sent_l, sent_r, ok_mode, ok_vk, no_mode, no_vk, x_mode, seq; static u64 seq_t, last_us; static float fx, fy, ramp; static u32 prev;
static int cx_, cy_;
static void on_load(void) { memset(sent, 0, sizeof sent); sent_l = sent_r = 0; ok_mode = no_mode = x_mode = seq = 0; latch = 0; prev = btn; }
void pad_init(void) { on_load(); prev = 0; state_on_load(on_load); }
/* world map: the arrows jump from one place that can be visited to the next */
extern u32 game_loop_bp;
static int map_this(void) { u32 t = game_loop_bp ? rd32(game_loop_bp - 0x80) : 0; return t > 0x10000 && t < 0x1C000000 ? (int)t : 0; }
static int map_jump(int dx, int dy, int only_if_free) {
    u32 t = (u32)map_this(), v = t ? rd32(t + 0x30) : 0; if (!t || v < 0x10000 || v >= 0x1C000000) return 0;
    int n = (int)rd32(0x934EF0), sx = (int)rd32(t + 0x38), sy = (int)rd32(t + 0x3C), w = (int)rd32(v + 0x18), h = (int)rd32(v + 0x1C); if (n < 0 || n > 200 || w <= 0 || h <= 0) return 0;
    int px = (int)rd32(0x6A469C) + sx, py = (int)rd32(0x6A46A0) + sy, best = -1, here = 0; double bd = 1e18;
    for (int pass = 0; pass < 3; pass++) {
        if (pass && (best >= 0 || here)) break;          /* nothing that way: the nearest one on that side, then any, unless the pointer is on a place already */
        for (int i = 0; i < n; i++) {
            u32 id = rd32(0x934EF8 + 4 * (u32)i); if (id > 200 || rd32(0x935400 + id * 0x5C) == 2) continue;
            int x = (int)rd32(0x9353B8 + id * 0x5C) - px, y = (int)rd32(0x9353BC + id * 0x5C) - py;
            if (x >= -20 && x <= 20 && y >= -15 && y <= 15) {
                here = 1;                                /* between two places close together, an arrow still goes to the one it points at */
                if ((!dx && !dy) || (x >= -4 && x <= 4 && y >= -4 && y <= 4)) continue;
            }
            double a = x * dx + y * dy, o = fabs((double)(x * dy - y * dx)), d = pass == 1 && a <= 0 ? 1e18 : pass || (!dx && !dy) ? sqrt((double)(x * x + y * y)) : a <= 0 || o > a * 1.8 ? 1e18 : a + o * 1.5;
            if (d < bd) { bd = d; best = (int)id; }
        }
    }
    if (here && only_if_free) return 0;
    if (best < 0 || bd >= 1e18) return 0;
    int x = (int)rd32(0x9353B8 + (u32)best * 0x5C), y = (int)rd32(0x9353BC + (u32)best * 0x5C); sx = x - w / 2; sy = y - h / 2;
    if (sx > 1280 - w) sx = 1280 - w; if (sy > 1024 - h) sy = 1024 - h; if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    wr32(t + 0x38, (u32)sx); wr32(t + 0x3C, (u32)sy); user_input_push(1, x - sx, y - sy); return 1;
}
/* "choose" in a talk: up and down move the bar, but while the pointer lies on the choices the game sets the bar back to it in every
   frame (0x5A8C6D). Left there from the bag, a shop or the world map, it held the arrows fast: move it off, beside the box. */
static void off_choices(void) {
    u32 f = rd32(0x6A4758); if (!f) return; int n = (s32)rd32(f + 0x87C); if (n < 1 || n > 20) return;
    int x = (s32)rd32(f + 0x88C), y = (s32)rd32(f + 0x890), w = (s32)rd32(f + 0x888), px = (s32)rd32(0x6A469C), py = (s32)rd32(0x6A46A0);
    if (px > x && px < x + w + 10 && py > y && py < y + n * 20 + 8) user_input_push(1, x > 12 ? x - 12 : x + w + 22, py);
}
/* choice of the scenario on the map of the continent: the arrows jump between the two regions on offer */
static int scen_jump(int dx, int dy, int only_if_free) {
    static const u8 at[3][2] = { { 33, 63 }, { 65, 60 }, { 67, 33 } };
    u32 f = rd32(0x6A4758); if (!gok(f, 0x84)) return 0;
    u32 v = rd32(f + 0x30); if (!gok(v, 0x20) || v >= 0x1C000000) return 0;
    int w = (int)rd32(v + 0x18), h = (int)rd32(v + 0x1C), px = (int)rd32(0x6A469C), py = (int)rd32(0x6A46A0), r = rd32(f + 0x80) == 2 ? 2 : 1, cur = -1;
    if (w <= 0 || h <= 0) return 0;
    for (int i = 0; i < 2; i++) { int k = i ? r : 0; if (abs(px * 100 / w - at[k][0]) < 7 && abs(py * 100 / h - at[k][1]) < 12) cur = i; }
    if (only_if_free && cur >= 0) return 0;
    int to = cur < 0 ? dx > 0 || dy < 0 : dx ? dx > 0 : !cur; if (to) to = r;
    user_input_push(1, at[to][0] * w / 100, at[to][1] * h / 100); return 1;
}
/* the three lines of the game over menu */
static int over_jump(int dx, int dy, int only_if_free) {
    int px = ui_x640((int)rd32(0x6A469C)), py = ui_y640((int)rd32(0x6A46A0)), cur = abs(px - 320) < 80 && py >= 367 && py < 427 ? (py - 367) / 20 : -1; if (only_if_free && cur >= 0) return 0;
    int to = cur < 0 ? 0 : (cur + (dy > 0) + 2 * (dy < 0)) % 3; (void)dx; user_input_push(1, ui_x(300), ui_y(377 + 20 * to)); return 1;
}
static void click_at(int x, int y) { cx_ = ui_x(x); cy_ = ui_y(y); seq = 1; seq_t = host_ms(); }

/* called once per game frame, before the input events are handled */
void pad_tick(void) {
    static const u8 fkeys[][2] = { { PAD_ESC, 0x1B }, { PAD_F1, 0x70 }, { PAD_F2, 0x71 }, { PAD_F3, 0x72 }, { PAD_F4, 0x73 }, { PAD_F5, 0x74 }, { PAD_SPACE, 0x20 } };
    /* let go and pressed again within one slow frame: show the release first and the press in the next frame, or fast tapping looks like holding */
    u32 l = __atomic_exchange_n(&latch, 0, __ATOMIC_SEQ_CST), again = l & prev; if (again) __atomic_or_fetch(&latch, again, __ATOMIC_SEQ_CST);
    /* the world map takes a while to load: a confirm pressed meanwhile was not meant for a place on it, and would lead straight back */
    static int shown; int s = screen(); if (s != shown && s == S_WORLDMAP) { l = again = 0; latch = 0; prev = btn; } shown = s;
    u32 b = (btn | l) & ~again, edge = b & ~prev; prev = b; u8 want[256] = { 0 }; int wl = 0, wr = 0;
    #define B(f) (b >> (f) & 1)
    u64 now = host_us(); float dt = last_us ? (float)(now - last_us) / 1e6f : 0; if (dt > 0.05f) dt = 0.05f; last_us = now;
    float lx = ax[0], ly = ax[1], rx = ax[2], ry = ax[3], vx = 0, vy = 0; int mouse = mouse_enabled(), ptr = s >= S_WINDOW && s != S_AREAMAP;
    /* confirm and cancel keep the meaning they had when they were pressed, so that a press never spills over into the next screen */
    int fm = -1; if (s == S_WINDOW) game_frame(&fm); int (*jump)(int, int, int) = s == S_WORLDMAP ? map_jump : fm == 9 ? scen_jump : fm == 10 ? over_jump : NULL;
    if (edge >> PAD_OK & 1 && jump && jump(0, 0, 1)) ok_mode = 4;            /* first onto a place, then choose it */
    /* in the field the first key jumps and the second one examines / talks: confirm talks when someone is in reach */
    else if (edge >> PAD_OK & 1) { extern int talk_near(void); ok_mode = ptr ? 2 : 1; ok_vk = s == S_FIELD && !ptr && talk_near() ? ctl(1) : ctl(0); }
    if (!B(PAD_OK)) ok_mode = 0;
    if (ok_mode == 1) want[ok_vk] = 1; else if (ok_mode == 2) wl = 1;
    if (edge >> PAD_CANCEL & 1) {
        no_mode = 1; no_vk = s == S_WINDOW || s == S_AREAMAP ? 0x70 : ctl(1);
        if (s == S_BATTLE) no_mode = 3; else if (s == S_QUIT) { no_mode = 2; click_at(535, 377); } else if (s == S_TITLELOAD) { no_mode = 2; click_at(240, 454); }
    }
    if (!B(PAD_CANCEL)) no_mode = 0;
    if (no_mode & 1) want[no_vk] = 1;
    if (no_mode == 3) want[0x20] = 1;
    /* X: opens and closes the diary where walking about, right mouse button everywhere else */
    if (edge >> PAD_DIARY & 1) { int m; game_frame(&m); x_mode = s == S_FIELD ? 0x71 : s == S_WINDOW && m == 1 ? 0x70 : 1; }
    if (!B(PAD_DIARY)) x_mode = 0;
    if (x_mode > 1) want[x_mode] = 1;
    for (int i = 0; i < 7; i++) if (B(fkeys[i][0])) want[fkeys[i][1]] = 1;
    for (int i = 0; i < 4; i++) if (B(PAD_CAML + i)) want[ctl(2 + i)] = 1;
    wl |= B(PAD_LCLICK); wr = B(PAD_RCLICK) | x_mode == 1;

    float dx = (float)B(PAD_RIGHT) - (float)B(PAD_LEFT), dy = (float)B(PAD_DOWN) - (float)B(PAD_UP);
    if (jump) { if (edge & (1u << PAD_LEFT | 1u << PAD_RIGHT | 1u << PAD_UP | 1u << PAD_DOWN)) jump((int)dx, (int)dy, 0); }
    else if (ptr) {
        if (dx || dy) { if (ramp < 0.35f) ramp = 0.35f; else if (ramp < 1) ramp += dt * 1.1f; } else ramp = 0;      /* a tap moves a little, holding speeds up */
        vx = dx * ramp; vy = dy * ramp;
    } else { if (dx < 0) want[0x25] = 1; if (dx > 0) want[0x27] = 1; if (dy < 0) want[0x26] = 1; if (dy > 0) want[0x28] = 1; }
    if (ptr || mouse) { float l = sqrtf(lx * lx + ly * ly); vx += lx * l; vy += ly * l; }
    else { if (lx < -0.4f) want[0x25] = 1; if (lx > 0.4f) want[0x27] = 1; if (ly < -0.4f) want[0x26] = 1; if (ly > 0.4f) want[0x28] = 1; }
    if (ptr || mouse || wr || s != S_FIELD) { float l = sqrtf(rx * rx + ry * ry); vx += rx * l; vy += ry * l; }
    else { if (rx < -0.4f) want[ctl(2)] = 1; if (rx > 0.4f) want[ctl(3)] = 1; if (ry < -0.5f) want[ctl(4)] = 1; if (ry > 0.5f) want[ctl(5)] = 1; }
    if (s == S_FIELD && (want[0x26] || want[0x28])) off_choices();
    if (vx || vy) { fx += vx * ptr_speed * dt; fy += vy * ptr_speed * dt; int ix = (int)fx, iy = (int)fy; fx -= (float)ix; fy -= (float)iy; if (ix || iy) user_input_push(3, ix, iy); } else fx = fy = 0;

    if (seq) {          /* point and click on a button of the game's window */
        u64 t = host_ms() - seq_t; if (seq == 1) { user_input_push(1, cx_, cy_); seq = 2; } if (t > 80 && t < 180) wl = 1; if (t >= 180) seq = 0;
    }
    for (int k = 3; k < 256; k++) if (want[k] != sent[k]) { user_input_push(0, k, want[k]); sent[k] = want[k]; }
    if (wl != sent_l) { user_input_push(2, 0, wl); sent_l = wl; } if (wr != sent_r) { user_input_push(2, 1, wr); sent_r = wr; }
}