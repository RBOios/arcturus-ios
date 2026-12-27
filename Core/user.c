/* USER32: windows, messages, timers, input */
#include "emu.h"
#include "user.h"
#include "state.h"
#include <stdlib.h>
#include <ctype.h>
#include <pthread.h>

UState U;
Wnd *W(u32 h) { if (h < 0x10000 || h >= 0x10000 + MAX_WND * 4 || (h & 3)) return NULL; Wnd *w = &U.w[(h - 0x10000) / 4]; return w->used ? w : NULL; }
u32 user_main_hwnd(void) { return U.main_hwnd; }
static u32 thunk_defwnd;
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u

void user_screen_rect(u32 hwnd, s32 *x, s32 *y, s32 *w, s32 *h) {
    Wnd *n = W(hwnd); if (!n) { *x = *y = 0; *w = GW; *h = GH; return; }
    s32 ax = n->x, ay = n->y;
    if ((n->style & WS_CHILD) && n->parent) { s32 a, b, c, d; user_screen_rect(n->parent, &a, &b, &c, &d); ax += a; ay += b; }
    *x = ax; *y = ay; *w = n->w; *h = n->h;
}

/* ---------------- input from the frontend ---------------- */
typedef struct { int type, a, b; } InEv;
static InEv inq[256]; static int inq_n; static pthread_mutex_t in_mx = PTHREAD_MUTEX_INITIALIZER;
void user_input_push(int type, int a, int b) {
    pthread_mutex_lock(&in_mx);
    if (type == 1 && inq_n && inq[inq_n - 1].type == 1) { inq[inq_n - 1].a = a; inq[inq_n - 1].b = b; }
    else if (inq_n < 256) { inq[inq_n].type = type; inq[inq_n].a = a; inq[inq_n].b = b; inq_n++; }
    pthread_mutex_unlock(&in_mx);
}
static void post(u32 hwnd, u32 msg, u32 wp, u32 lp) {
    if (U.qn >= MAX_MSGQ) { memmove(U.q, U.q + 1, (MAX_MSGQ - 1) * sizeof(Msg)); U.qn--; }
    Msg *m = &U.q[U.qn++]; m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp; m->time = vtime_ms(); m->x = U.cx; m->y = U.cy;
}
void user_post_message(u32 h, u32 m, u32 w, u32 l) { post(h, m, w, l); }
int user_key_held(int vk) { return U.keys[vk & 255] >> 7; }

int (*user_hit_test)(u32 hwnd, int x, int y);      /* window region test (gdi) */
static u32 hit_window(s32 x, s32 y, s32 *cx, s32 *cy) {
    u32 best = 0; int bz = -1; s32 wx, wy, ww, wh;
    if (U.capture && W(U.capture)) best = U.capture;
    else for (int i = 0; i < MAX_WND; i++) {
        Wnd *w = &U.w[i]; if (!w->used || !(w->style & WS_VISIBLE)) continue;
        user_screen_rect(HWND_OF(i), &wx, &wy, &ww, &wh);
        if (x < wx || y < wy || x >= wx + ww || y >= wy + wh || w->z < bz) continue;
        if (user_hit_test && !user_hit_test(HWND_OF(i), x - wx, y - wy)) continue;
        bz = w->z; best = HWND_OF(i);
    }
    if (best) { user_screen_rect(best, &wx, &wy, &ww, &wh); *cx = x - wx; *cy = y - wy; }
    return best;
}
static u8 scan_of(int vk);
void dinput_abs(int x, int y); void dinput_rel(int dx, int dy); void dinput_button(int right, int down);
/* The game samples held keys once per tick, so a press shorter than a few ticks would be lost; releases are delayed
   until the key has been down for MIN_HOLD virtual ms. vk 1/2 are the mouse buttons. */
#define MIN_HOLD 60.0
static double key_tm[256]; static int rep_vk; static double rep_due;
static void move_cursor(s32 x, s32 y, u32 mk) {
    s32 cx = 0, cy = 0; if (x < 0) x = 0; if (y < 0) y = 0; if (x > GW - 1) x = GW - 1; if (y > GH - 1) y = GH - 1;
    if (x == U.cx && y == U.cy) return;
    U.cx = x; U.cy = y; u32 h = hit_window(x, y, &cx, &cy); if (h) post(h, 0x200, mk, (u32)(cx & 0xffff) | ((u32)cy << 16));
}
/* after loading a state: keys that were held when it was saved are released. Presses still waiting in the queue were meant
   for the screen that has just been replaced (F5 pressed right before loading opened the area map of the loaded game). */
static void user_input_reset(void) {
    pthread_mutex_lock(&in_mx); int n = 0; for (int i = 0; i < inq_n; i++) if (inq[i].type != 0 && inq[i].type != 2) inq[n++] = inq[i]; inq_n = n; pthread_mutex_unlock(&in_mx);
    memset(key_tm, 0, sizeof key_tm); rep_vk = 0; for (int k = 1; k < 256; k++) if (U.keys[k] & 0x80) { if (k <= 2) user_input_push(2, k - 1, 0); else user_input_push(0, k, 0); }
}
void user_pump_input(void) {
    InEv ev[256], keep[256]; int n, nk = 0; double now = vtime_msf();
    pthread_mutex_lock(&in_mx); n = inq_n; memcpy(ev, inq, n * sizeof(InEv)); inq_n = 0; pthread_mutex_unlock(&in_mx);
    u8 held[256] = { 0 };   /* later events of a key whose release is being delayed must wait too */
    for (int i = 0; i < n; i++) {
        InEv *e = &ev[i]; s32 cx = 0, cy = 0;
        if (e->type == 0 || e->type == 2) {
            int k = e->type == 0 ? e->a & 0xff : (e->a ? 2 : 1);
            if (held[k] || (!e->b && (U.keys[k] & 0x80) && now >= key_tm[k] && now - key_tm[k] < MIN_HOLD)) { held[k] = 1; keep[nk++] = *e; continue; }
            if (e->b) { if (!(U.keys[k] & 0x80)) key_tm[k] = now; if (e->type == 0) { rep_vk = k; rep_due = now + 500; } } else if (rep_vk == k) rep_vk = 0;
        }
        u32 mk = (U.keys[1] & 0x80 ? 1 : 0) | (U.keys[2] & 0x80 ? 2 : 0);
        if (e->type == 0) {
            int vk = e->a & 0xff, was = U.keys[vk] & 0x80;
            if (e->b) { U.keys[vk] |= 0x80; if (!was) U.keys[vk] ^= 1; } else U.keys[vk] &= ~0x80;
            u32 t = W(U.focus) ? U.focus : U.main_hwnd, lp = 1 | ((u32)scan_of(vk) << 16) | (was ? 0x40000000u : 0) | (e->b ? 0 : 0xC0000000u);
            int sys = vk == 0x79 || vk == 0x12;   /* F10 / Alt arrive as WM_SYSKEY* */
            if (t) post(t, (e->b ? 0x100 : 0x101) + (sys ? 4 : 0), (u32)vk, lp);
        } else if (e->type == 1) {
            dinput_abs(e->a, e->b); move_cursor(e->a, e->b, mk);
        } else if (e->type == 3) {
            dinput_rel(e->a, e->b); move_cursor(U.cx + e->a, U.cy + e->b, mk);
        } else if (e->type == 4) {
            extern void mouse_enable(int on); mouse_enable(e->a);
        } else if (e->type == 2) {
            int vk = e->a ? 2 : 1; dinput_button(e->a, e->b); if (e->b) U.keys[vk] |= 0x80; else U.keys[vk] &= ~0x80;
            mk = (U.keys[1] & 0x80 ? 1 : 0) | (U.keys[2] & 0x80 ? 2 : 0);
            u32 h = hit_window(U.cx, U.cy, &cx, &cy); if (h) post(h, (e->a ? 0x204 : 0x201) + (e->b ? 0 : 1), mk, (u32)(cx & 0xffff) | ((u32)cy << 16));
        }
    }
    if (nk) { pthread_mutex_lock(&in_mx); int m = inq_n; if (m > 256 - nk) m = 256 - nk; memmove(inq + nk, inq, m * sizeof(InEv)); memcpy(inq, keep, nk * sizeof(InEv)); inq_n = nk + m; pthread_mutex_unlock(&in_mx); }
    if (rep_vk && (U.keys[rep_vk] & 0x80) && now >= rep_due) {       /* keyboard auto-repeat (Windows defaults) */
        rep_due = now + 33; int sys = rep_vk == 0x79 || rep_vk == 0x12; u32 t = W(U.focus) ? U.focus : U.main_hwnd;
        if (t && U.qn < 8) post(t, 0x100 + (sys ? 4 : 0), (u32)rep_vk, 0x40000001u | ((u32)scan_of(rep_vk) << 16));
    }
}

/* ---------------- message retrieval ---------------- */
static int in_range(u32 m, u32 a, u32 b) { return (!a && !b) || (m >= a && m <= b); }
static void write_msg(u32 p, Msg *m) { wr32(p, m->hwnd); wr32(p + 4, m->msg); wr32(p + 8, m->wp); wr32(p + 12, m->lp); wr32(p + 16, m->time); wr32(p + 20, (u32)m->x); wr32(p + 24, (u32)m->y); U.msgpos = (u32)(m->x & 0xffff) | ((u32)m->y << 16); }
static void mk_msg(Msg *o, u32 h, u32 msg, u32 wp, u32 lp) { memset(o, 0, sizeof *o); o->hwnd = h; o->msg = msg; o->wp = wp; o->lp = lp; o->time = vtime_ms(); o->x = U.cx; o->y = U.cy; }
static int get_next(Msg *o, u32 hwnd, u32 mn, u32 mx, int remove) {
    user_pump_input();
    for (int i = 0; i < U.qn; i++) {
        if ((hwnd && U.q[i].hwnd != hwnd) || !in_range(U.q[i].msg, mn, mx)) continue;
        *o = U.q[i]; if (remove) { memmove(&U.q[i], &U.q[i + 1], (U.qn - i - 1) * sizeof(Msg)); U.qn--; } return 1;
    }
    if (in_range(0xF, mn, mx)) for (int i = 0; i < MAX_WND; i++) {
        Wnd *w = &U.w[i]; if (!w->used || !w->invalid || !(w->style & WS_VISIBLE) || (hwnd && HWND_OF(i) != hwnd)) continue;
        mk_msg(o, HWND_OF(i), 0xF, 0, 0); if (remove) w->invalid = 0; return 1;
    }
    if (in_range(0x113, mn, mx)) {
        double now = vtime_msf();
        for (int i = 0; i < 16; i++) {
            Timer *t = &U.t[i]; if (!t->used || now < t->due || (hwnd && t->hwnd != hwnd)) continue;
            mk_msg(o, t->hwnd, 0x113, t->id, t->proc); if (remove) t->due = now + (t->interval ? t->interval : 1); return 1;
        }
    }
    return 0;
}
static void u_GetMessageA(void) {
    u32 p = ARG(0); Msg m;
    if (get_next(&m, ARG(1), ARG(2), ARG(3), 1)) { write_msg(p, &m); hle_ret(m.msg != 0x12); return; }
    if (U.quit || emu_exit_req) { mk_msg(&m, 0, 0x12, U.quit_code, 0); write_msg(p, &m); hle_ret(0); return; }
    host_sleep_us(1500); hle_retry();
}
static void u_PeekMessageA(void) {
    winmm_poll();
    u32 p = ARG(0); Msg m;
    if (get_next(&m, ARG(1), ARG(2), ARG(3), ARG(4) & 1)) { write_msg(p, &m); hle_ret(1); return; }
    if (U.quit) { if (ARG(4) & 1) U.quit = 0; mk_msg(&m, 0, 0x12, U.quit_code, 0); write_msg(p, &m); hle_ret(1); return; }
    idle_hint(0); hle_ret(0);
}
static u32 procof(u32 h) { Wnd *w = W(h); return w ? w->wndproc : 0; }
static void u_DispatchMessageA(void) {
    u32 p = ARG(0), h = rd32(p), msg = rd32(p + 4), wp = rd32(p + 8), lp = rd32(p + 12);
    if (msg == 0x113 && lp) { u32 a[4] = { h, msg, wp, vtime_ms() }; hle_tailcall(lp, 4, a); return; }
    u32 pr = procof(h); if (!pr) { hle_ret(0); return; }
    u32 a[4] = { h, msg, wp, lp }; hle_tailcall(pr, 4, a);
}
static void u_TranslateMessage(void) {
    u32 p = ARG(0), wp = rd32(p + 8); if (rd32(p + 4) != 0x100) { hle_ret(0); return; }
    int ch = 0; if (wp == 13 || wp == 27 || wp == 32 || wp == 8 || wp == 9) ch = (int)wp; else if (wp >= 'A' && wp <= 'Z') ch = (U.keys[0x10] & 0x80) ? (int)wp : (int)wp + 32; else if (wp >= '0' && wp <= '9') ch = (int)wp;
    if (ch) post(rd32(p), 0x102, (u32)ch, rd32(p + 12)); hle_ret(1);
}
static void u_PostMessageA(void) { post(ARG(0), ARG(1), ARG(2), ARG(3)); hle_ret(1); }
static void u_PostQuitMessage(void) { U.quit = 1; U.quit_code = ARG(0); emu_log("PostQuitMessage from %s", mod_describe(rd32(C.r[ESP]))); }
u32 user_send(u32 h, u32 msg, u32 wp, u32 lp) { u32 pr = procof(h); if (!pr) return 0; u32 a[4] = { h, msg, wp, lp }; return guest_call(pr, 4, a); }
static void u_GetDlgItem0(void) { hle_ret(0); }   /* debug log window of the game */
static void u_SendMessageA(void) { u32 h = ARG(0), pr = procof(h); if (!pr) { hle_ret(0); return; } u32 a[4] = { h, ARG(1), ARG(2), ARG(3) }; hle_tailcall(pr, 4, a); }
static void u_CallWindowProcA(void) { u32 a[4] = { ARG(1), ARG(2), ARG(3), ARG(4) }; if (!ARG(0)) { hle_ret(0); return; } hle_tailcall(ARG(0), 4, a); }

static void destroy_window(u32 h) {
    Wnd *w = W(h); if (!w || (w->extra[7] & 1)) return; w->extra[7] |= 1;
    for (int i = 0; i < MAX_WND; i++) if (U.w[i].used && U.w[i].parent == h && i != (int)(w - U.w)) destroy_window(HWND_OF(i));
    user_send(h, 2, 0, 0); user_send(h, 0x82, 0, 0);
    for (int i = 0; i < 16; i++) if (U.t[i].used && U.t[i].hwnd == h) U.t[i].used = 0;
    w = W(h); if (w) { win_destroyed((int)(w - U.w)); w->used = 0; }
    if (U.focus == h) U.focus = 0; if (U.capture == h) U.capture = 0; if (U.main_hwnd == h) U.main_hwnd = 0;
}
static void u_DefWindowProcA(void) {
    u32 h = ARG(0), msg = ARG(1);
    switch (msg) { case 0x10: destroy_window(h); break; case 0x0F: { Wnd *w = W(h); if (w) w->invalid = 0; break; } case 0x81: case 0x14: hle_ret(1); break; case 0x0D: { Wnd *w = W(h); if (w && w->title) { gstrcpy_out(ARG(3), gstr(w->title)); hle_ret((u32)gstrlen(w->title)); } break; } }
}

/* ---------------- classes / windows ---------------- */
static int find_class(u32 nm) {
    if (nm < 0x10000) { int i = (int)nm - 0xC100; return i >= 0 && i < 24 && U.cls[i].used ? i : -1; }
    for (int i = 0; i < 24; i++) if (U.cls[i].used && !strcasecmp(U.cls[i].name, gstr(nm))) return i; return -1;
}
static void reg_class(u32 p, int ex) {
    u32 o = ex ? p + 4 : p; u32 nm = rd32(o + 36); int i = find_class(nm); if (i < 0) for (i = 0; i < 24; i++) if (!U.cls[i].used) break;
    if (i == 24) { hle_ret(0); return; }
    WClass *c = &U.cls[i]; memset(c, 0, sizeof *c); c->used = 1; snprintf(c->name, sizeof c->name, "%s", gstr(nm));
    c->style = rd32(o); c->wndproc = rd32(o + 4); c->inst = rd32(o + 16); c->hicon = rd32(o + 20); c->hcursor = rd32(o + 24); c->hbr = rd32(o + 28);
    hle_ret(0xC100 + (u32)i);
}
static void u_RegisterClassA(void) { reg_class(ARG(0), 0); }
static void u_RegisterClassExA(void) { reg_class(ARG(0), 1); }
static void u_UnregisterClassA(void) { int i = find_class(ARG(0)); if (i >= 0) U.cls[i].used = 0; hle_ret(1); }
static void u_GetClassInfoA(void) { int i = find_class(ARG(1)); if (i < 0) { hle_ret(0); return; } WClass *c = &U.cls[i]; u32 p = ARG(2); memset(M + p, 0, 40); wr32(p, c->style); wr32(p + 4, c->wndproc); wr32(p + 16, c->inst); wr32(p + 24, c->hcursor); wr32(p + 28, c->hbr); hle_ret(1); }

u32 win_create(int cls, u32 exstyle, u32 title, u32 style, s32 x, s32 y, s32 w, s32 h, u32 parent, u32 menu, u32 inst, u32 param, int send) {
    int i; for (i = 0; i < MAX_WND; i++) if (!U.w[i].used) break; if (i == MAX_WND) return 0;
    Wnd *n = &U.w[i]; memset(n, 0, sizeof *n); n->used = 1; n->cls = cls; n->wndproc = cls >= 0 ? U.cls[cls].wndproc : thunk_defwnd; n->exstyle = exstyle; n->style = style; n->parent = parent; n->id = menu; n->inst = inst;
    if (x == (s32)0x80000000) x = 0; if (y == (s32)0x80000000) y = 0; if (w == (s32)0x80000000) w = GW; if (h == (s32)0x80000000) h = GH;
    n->x = x; n->y = y; n->w = w; n->h = h; n->z = ++U.zc;
    if (title >= 0x10000) { int l = gstrlen(title); n->title = gheap_alloc((u32)l + 1, 0); memcpy(M + n->title, M + title, l + 1); }
    u32 hw = HWND_OF(i); if (!U.main_hwnd && !(style & WS_CHILD)) U.main_hwnd = hw;
    if (!send) return hw;
    u32 cs = guest_alloca(48); u32 v[12] = { param, inst, menu, parent, (u32)h, (u32)w, (u32)y, (u32)x, style, title, 0, exstyle }; for (int k = 0; k < 12; k++) wr32(cs + 4 * k, v[k]);
    if (!user_send(hw, 0x81, 0, cs)) { n->used = 0; return 0; }
    if (user_send(hw, 1, 0, cs) == 0xffffffffu) { n->used = 0; return 0; }
    user_send(hw, 5, 0, (u32)(w & 0xffff) | ((u32)h << 16)); user_send(hw, 3, 0, (u32)(x & 0xffff) | ((u32)y << 16));
    if (W(hw) && (n->style & WS_VISIBLE)) n->invalid = 1;
    return W(hw) ? hw : 0;
}
static void u_CreateWindowExA(void) {
    int c = find_class(ARG(1)); emu_log("CreateWindowEx(%s, '%s', style %x, %d,%d %dx%d)", ARG(1) < 0x10000 ? "#" : gstr(ARG(1)), gstr(ARG(2)), ARG(3), (s32)ARG(4), (s32)ARG(5), (s32)ARG(6), (s32)ARG(7));
    u32 a[12]; for (int i = 0; i < 12; i++) a[i] = ARG(i);
    u32 h = win_create(c, a[0], a[2], a[3], (s32)a[4], (s32)a[5], (s32)a[6], (s32)a[7], a[8], a[9], a[10], a[11], 1);
    if (h && (a[3] & WS_VISIBLE) && !(a[3] & WS_CHILD)) { U.focus = U.active = h; user_post_message(h, 0x1C, 1, 0); user_post_message(h, 6, 1, 0); user_post_message(h, 7, 0, 0); }
    hle_ret(h);
}
static void u_DestroyWindow(void) { destroy_window(ARG(0)); hle_ret(1); }
void win_invalidate(u32 h) { Wnd *w = W(h); if (w) w->invalid = 1; }
static void u_ShowWindow(void) {
    Wnd *w = W(ARG(0)); if (!w) { hle_ret(0); return; } u32 was = w->style & WS_VISIBLE;
    if (ARG(1)) { w->style |= WS_VISIBLE; if (!was) { w->invalid = 1; if (!(w->style & WS_CHILD)) { u32 h = ARG(0); U.focus = U.active = h; post(h, 0x1C, 1, 0); post(h, 6, 1, 0); post(h, 7, 0, 0); } } } else w->style &= ~WS_VISIBLE;
    hle_ret(was != 0);
}
static void u_UpdateWindow(void) { Wnd *w = W(ARG(0)); if (w && w->invalid && (w->style & WS_VISIBLE)) { w->invalid = 0; u32 a[4] = { ARG(0), 0xF, 0, 0 }; hle_tailcall(w->wndproc, 4, a); return; } hle_ret(1); }
static void u_InvalidateRect(void) { if (ARG(0)) win_invalidate(ARG(0)); hle_ret(1); }
static void u_ValidateRect(void) { Wnd *w = W(ARG(0)); if (w) w->invalid = 0; hle_ret(1); }
static void move_win(u32 h, s32 x, s32 y, s32 cw, s32 ch) { Wnd *w = W(h); if (!w) return; int sz = w->w != cw || w->h != ch, mv = w->x != x || w->y != y; w->x = x; w->y = y; w->w = cw; w->h = ch; if (sz) { w->invalid = 1; user_send(h, 5, 0, (u32)(cw & 0xffff) | ((u32)ch << 16)); } if (mv) user_send(h, 3, 0, (u32)(x & 0xffff) | ((u32)y << 16)); }
static void u_MoveWindow(void) { move_win(ARG(0), (s32)ARG(1), (s32)ARG(2), (s32)ARG(3), (s32)ARG(4)); hle_ret(1); }
static void u_SetWindowPos(void) {
    Wnd *w = W(ARG(0)); if (!w) { hle_ret(0); return; } u32 f = ARG(6), h = ARG(0);
    s32 x = f & 2 ? w->x : (s32)ARG(2), y = f & 2 ? w->y : (s32)ARG(3), cw = f & 1 ? w->w : (s32)ARG(4), ch = f & 1 ? w->h : (s32)ARG(5);
    if (!(f & 4)) { if (ARG(1) == 1) w->z = 0; else w->z = ++U.zc; } if (f & 0x40) { if (!(w->style & WS_VISIBLE)) w->invalid = 1; w->style |= WS_VISIBLE; } if (f & 0x80) w->style &= ~WS_VISIBLE;
    move_win(h, x, y, cw, ch); hle_ret(1);
}
static void wrect(u32 p, s32 l, s32 t, s32 r, s32 b) { wr32(p, (u32)l); wr32(p + 4, (u32)t); wr32(p + 8, (u32)r); wr32(p + 12, (u32)b); }
static void u_GetClientRect(void) { Wnd *w = W(ARG(0)); wrect(ARG(1), 0, 0, w ? w->w : GW, w ? w->h : GH); hle_ret(1); }
static void u_GetWindowRect(void) { s32 x, y, w, h; user_screen_rect(ARG(0), &x, &y, &w, &h); wrect(ARG(1), x, y, x + w, y + h); hle_ret(1); }
static void u_ClientToScreen(void) { s32 x, y, w, h; user_screen_rect(ARG(0), &x, &y, &w, &h); wr32(ARG(1), rd32(ARG(1)) + (u32)x); wr32(ARG(1) + 4, rd32(ARG(1) + 4) + (u32)y); hle_ret(1); }
static void u_ScreenToClient(void) { s32 x, y, w, h; user_screen_rect(ARG(0), &x, &y, &w, &h); wr32(ARG(1), rd32(ARG(1)) - (u32)x); wr32(ARG(1) + 4, rd32(ARG(1) + 4) - (u32)y); hle_ret(1); }
static u32 *wl(Wnd *w, s32 i) { switch (i) { case -4: return &w->wndproc; case -8: return &w->parent; case -12: return &w->id; case -16: return &w->style; case -20: return &w->exstyle; case -21: return &w->userdata; case -6: return &w->inst; case 4: return &w->dlgproc; case 8: return &w->extra[2]; case 0: return &w->extra[0]; } return NULL; }
static void u_GetWindowLongA(void) { Wnd *w = W(ARG(0)); u32 *p = w ? wl(w, (s32)ARG(1)) : NULL; hle_ret(p ? *p : 0); }
static void u_SetWindowLongA(void) { Wnd *w = W(ARG(0)); u32 *p = w ? wl(w, (s32)ARG(1)) : NULL; if (p) { u32 o = *p; *p = ARG(2); if ((s32)ARG(1) == -16) { u32 vis = o & WS_VISIBLE; (void)vis; } hle_ret(o); } }
static void u_GetParent(void) { Wnd *w = W(ARG(0)); hle_ret(w ? w->parent : 0); }
static void u_IsWindow(void) { hle_ret(W(ARG(0)) != NULL); }
static void u_IsWindowVisible(void) { Wnd *w = W(ARG(0)); hle_ret(w && (w->style & WS_VISIBLE)); }
static void u_GetDesktopWindow(void) { hle_ret(0x1FFF0); }
static void u_FindWindowA(void) { int c = ARG(0) ? find_class(ARG(0)) : -1; for (int i = 0; i < MAX_WND; i++) if (U.w[i].used && (ARG(0) ? U.w[i].cls == c && c >= 0 : U.w[i].title && !strcmp(gstr(U.w[i].title), gstr(ARG(1))))) { hle_ret(HWND_OF(i)); return; } hle_ret(0); }
static void u_SetWindowTextA(void) { Wnd *w = W(ARG(0)); if (w) { gheap_free(w->title); int l = gstrlen(ARG(1)); w->title = gheap_alloc((u32)l + 1, 1); if (l) memcpy(M + w->title, M + ARG(1), l); } hle_ret(1); }
static void u_GetWindowTextA(void) { Wnd *w = W(ARG(0)); char b[300]; snprintf(b, sizeof b, "%s", w && w->title ? gstr(w->title) : ""); if (ARG(2) && strlen(b) >= ARG(2)) b[ARG(2) - 1] = 0; if (ARG(2)) gstrcpy_out(ARG(1), b); hle_ret((u32)strlen(b)); }
static void u_GetClassNameA(void) { Wnd *w = W(ARG(0)); const char *s = w && w->cls >= 0 ? U.cls[w->cls].name : ""; if (ARG(2) > strlen(s)) gstrcpy_out(ARG(1), s); hle_ret((u32)strlen(s)); }
static void u_focus(void) { u32 o = U.focus; U.focus = ARG(0); hle_ret(o); }
static void u_GetFocus(void) { hle_ret(U.focus); }
static void u_active(void) { hle_ret(U.active); }
static void u_SetActive(void) { u32 o = U.active; U.active = ARG(0); if (W(ARG(0))) W(ARG(0))->z = ++U.zc; hle_ret(o ? o : 1); }
static void u_SetCapture(void) { u32 o = U.capture; U.capture = ARG(0); hle_ret(o); }
static void u_ReleaseCapture(void) { U.capture = 0; hle_ret(1); }
static void u_GetCapture(void) { hle_ret(U.capture); }
static void u_SetTimer(void) {
    u32 h = ARG(0), id = ARG(1); int s = -1; for (int i = 0; i < 16; i++) { if (U.t[i].used && U.t[i].hwnd == h && U.t[i].id == id) { s = i; break; } if (!U.t[i].used && s < 0) s = i; }
    if (s < 0) { hle_ret(0); return; } Timer *t = &U.t[s]; t->used = 1; t->hwnd = h; t->id = h ? id : 0x100u + s; t->interval = ARG(2); t->proc = ARG(3); t->due = vtime_msf() + t->interval; hle_ret(t->id ? t->id : 1);
}
static void u_KillTimer(void) { for (int i = 0; i < 16; i++) if (U.t[i].used && U.t[i].hwnd == ARG(0) && U.t[i].id == ARG(1)) U.t[i].used = 0; hle_ret(1); }
static void u_GetCursorPos(void) { user_pump_input(); wr32(ARG(0), (u32)U.cx); wr32(ARG(0) + 4, (u32)U.cy); hle_ret(1); }
static void u_SetCursorPos(void) { move_cursor((s32)ARG(0), (s32)ARG(1), (U.keys[1] & 0x80 ? 1 : 0) | (U.keys[2] & 0x80 ? 2 : 0)); hle_ret(1); }
static void u_ShowCursor(void) { U.show_count += ARG(0) ? 1 : -1; hle_ret((u32)U.show_count); }
static void u_SetCursor(void) { u32 o = U.cursor; U.cursor = ARG(0); hle_ret(o); }
static void u_LoadImg(void) { hle_ret(0x60000000u | (ARG(1) & 0xffff)); }

static void u_GetAsyncKeyState(void) { user_pump_input(); hle_ret(U.keys[ARG(0) & 255] & 0x80 ? 0x8001 : 0); }
static void u_GetKeyState(void) { u8 k = U.keys[ARG(0) & 255]; hle_ret((k & 0x80 ? 0xff80 : 0) | (k & 1)); }
static void u_GetKeyboardState(void) { memcpy(M + ARG(0), U.keys, 256); hle_ret(1); }
static void u_GetSystemMetrics(void) { switch (ARG(0)) { case 0: case 16: hle_ret((u32)GW); break; case 1: case 17: hle_ret((u32)GH); break; case 11: case 12: case 13: case 14: hle_ret(32); break; case 49: case 50: hle_ret(16); break; case 2: case 3: hle_ret(16); break; case 42: hle_ret(1); break; case 19: hle_ret(1); break; default: hle_ret(0); } }
static void u_GetSysColor(void) { hle_ret(ARG(0) == 5 ? 0xffffff : ARG(0) == 8 ? 0 : 0xc0c0c0); }
static void u_GetSysColorBrush(void) { hle_ret(0x50000000u | 0xc0c0c0); }
static void u_AdjustWindowRectEx(void) { hle_ret(1); }
static void u_wsprintfA(void) { char b[1100]; int n = guest_format(b, 1024, gstr(ARG(1)), C.r[ESP] + 12); gstrcpy_out(ARG(0), b); hle_ret((u32)n); }
char user_msgbox_text[512]; volatile int user_msgbox_seq;
static void u_MessageBoxA(void) {
    emu_log("MessageBox '%s': %s (type %x) from %s", gstr(ARG(2)), gstr(ARG(1)), ARG(3), mod_describe(rd32(C.r[ESP])));
    snprintf(user_msgbox_text, sizeof user_msgbox_text, "%s", gstr(ARG(1))); user_msgbox_seq++;
    u32 t = ARG(3) & 15; hle_ret(t == 0 || t == 1 ? 1 : 6);
}
static void u_LoadStringA(void) {
    u32 sz, id = ARG(1), a = pe_find_resource(ARG(0), 6, (id >> 4) + 1, &sz); u32 out = ARG(2), cap = ARG(3); if (cap) wr8(out, 0); if (!a) { hle_ret(0); return; }
    for (u32 i = 0; i < (id & 15); i++) a += 2 + 2 * rd16(a); u32 l = rd16(a), n = 0; a += 2;
    for (u32 i = 0; i < l && n + 1 < cap; i++) wr8(out + n++, (u8)rd16(a + 2 * i)); if (cap) wr8(out + n, 0); hle_ret(n);
}
static void u_RegisterWindowMessageA(void) { for (int i = 0; i < U.nmsgid; i++) if (!strcmp(U.msgid[i], gstr(ARG(0)))) { hle_ret(0xC000 + i); return; } if (U.nmsgid < 16) { snprintf(U.msgid[U.nmsgid], 40, "%s", gstr(ARG(0))); hle_ret(0xC000 + (u32)U.nmsgid++); } else hle_ret(0xC0FF); }
static void u_PtInRect(void) { u32 r = ARG(0); s32 x = (s32)ARG(1), y = (s32)ARG(2); hle_ret(x >= (s32)rd32(r) && x < (s32)rd32(r + 8) && y >= (s32)rd32(r + 4) && y < (s32)rd32(r + 12)); }
static void u_CopyRect(void) { memmove(M + ARG(0), M + ARG(1), 16); hle_ret(1); }
static void u_SetRect(void) { for (int i = 0; i < 4; i++) wr32(ARG(0) + 4 * i, ARG(1 + i)); hle_ret(1); }
static void u_GetMessagePos(void) { hle_ret(U.msgpos); }
static void u_GetMessageTime(void) { hle_ret(vtime_ms()); }
static void u_one(void) { hle_ret(1); }
static void u_zero(void) { hle_ret(0); }
static void u_CharNextA(void) { u32 p = ARG(0); u8 c = rd8(p); hle_ret(c ? p + (c >= 0x81 && rd8(p + 1) ? 2 : 1) : p); }
static void u_SPI(void) { if (ARG(0) == 0x30 && ARG(2)) wrect(ARG(2), 0, 0, GW, GH); hle_ret(1); }

void user_init(void) {
    memset(&U, 0, sizeof U); U.cx = GW / 2; U.cy = GH / 2; inq_n = 0;
    state_register("user", &U, sizeof U); state_on_load(user_input_reset);
#define U32_(n, a, f) hle_register("USER32", n, a, f)
    thunk_defwnd = hle_thunk_addr(U32_("DefWindowProcA", 4, u_DefWindowProcA));
    U32_("GetDlgItem", 2, u_GetDlgItem0); U32_("GetMessageA", 4, u_GetMessageA); U32_("PeekMessageA", 5, u_PeekMessageA); U32_("DispatchMessageA", 1, u_DispatchMessageA); U32_("TranslateMessage", 1, u_TranslateMessage); U32_("PostMessageA", 4, u_PostMessageA); U32_("PostQuitMessage", 1, u_PostQuitMessage); U32_("SendMessageA", 4, u_SendMessageA); U32_("CallWindowProcA", 5, u_CallWindowProcA);
    U32_("RegisterClassA", 1, u_RegisterClassA); U32_("RegisterClassExA", 1, u_RegisterClassExA); U32_("UnregisterClassA", 2, u_UnregisterClassA); U32_("GetClassInfoA", 3, u_GetClassInfoA); U32_("CreateWindowExA", 12, u_CreateWindowExA); U32_("DestroyWindow", 1, u_DestroyWindow);
    U32_("ShowWindow", 2, u_ShowWindow); U32_("UpdateWindow", 1, u_UpdateWindow); U32_("InvalidateRect", 3, u_InvalidateRect); U32_("ValidateRect", 2, u_ValidateRect); U32_("MoveWindow", 6, u_MoveWindow); U32_("SetWindowPos", 7, u_SetWindowPos);
    U32_("GetClientRect", 2, u_GetClientRect); U32_("GetWindowRect", 2, u_GetWindowRect); U32_("ClientToScreen", 2, u_ClientToScreen); U32_("ScreenToClient", 2, u_ScreenToClient); U32_("GetWindowLongA", 2, u_GetWindowLongA); U32_("SetWindowLongA", 3, u_SetWindowLongA);
    U32_("GetParent", 1, u_GetParent); U32_("IsWindow", 1, u_IsWindow); U32_("IsWindowVisible", 1, u_IsWindowVisible); U32_("IsIconic", 1, u_zero); U32_("IsWindowEnabled", 1, u_one); U32_("EnableWindow", 2, u_zero); U32_("GetDesktopWindow", 0, u_GetDesktopWindow); U32_("FindWindowA", 2, u_FindWindowA);
    U32_("SetWindowTextA", 2, u_SetWindowTextA); U32_("GetWindowTextA", 3, u_GetWindowTextA); U32_("GetClassNameA", 3, u_GetClassNameA); U32_("SetFocus", 1, u_focus); U32_("GetFocus", 0, u_GetFocus); U32_("GetActiveWindow", 0, u_active); U32_("GetForegroundWindow", 0, u_active); U32_("SetActiveWindow", 1, u_SetActive); U32_("SetForegroundWindow", 1, u_SetActive); U32_("GetLastActivePopup", 1, u_active);
    U32_("SetCapture", 1, u_SetCapture); U32_("ReleaseCapture", 0, u_ReleaseCapture); U32_("GetCapture", 0, u_GetCapture); U32_("SetTimer", 4, u_SetTimer); U32_("KillTimer", 2, u_KillTimer);
    U32_("GetCursorPos", 1, u_GetCursorPos); U32_("SetCursorPos", 2, u_SetCursorPos); U32_("ShowCursor", 1, u_ShowCursor); U32_("SetCursor", 1, u_SetCursor); U32_("LoadCursorA", 2, u_LoadImg); U32_("LoadIconA", 2, u_LoadImg); U32_("LoadImageA", 6, u_LoadImg); U32_("LoadBitmapA", 2, u_LoadImg); U32_("LoadAcceleratorsA", 2, u_zero); U32_("DestroyIcon", 1, u_one); U32_("DestroyCursor", 1, u_one);
    U32_("GetAsyncKeyState", 1, u_GetAsyncKeyState); U32_("GetKeyState", 1, u_GetKeyState); U32_("GetKeyboardState", 1, u_GetKeyboardState);
    U32_("GetSystemMetrics", 1, u_GetSystemMetrics); U32_("GetSysColor", 1, u_GetSysColor); U32_("GetSysColorBrush", 1, u_GetSysColorBrush); U32_("AdjustWindowRectEx", 4, u_AdjustWindowRectEx); U32_("SystemParametersInfoA", 4, u_SPI);
    U32_("wsprintfA", 0, u_wsprintfA); U32_("MessageBoxA", 4, u_MessageBoxA); U32_("LoadStringA", 4, u_LoadStringA); U32_("RegisterWindowMessageA", 1, u_RegisterWindowMessageA); U32_("PtInRect", 3, u_PtInRect); U32_("CopyRect", 2, u_CopyRect); U32_("SetRect", 5, u_SetRect);
    U32_("GetMessagePos", 0, u_GetMessagePos); U32_("GetMessageTime", 0, u_GetMessageTime); U32_("SetWindowsHookExA", 4, u_one); U32_("UnhookWindowsHookEx", 1, u_one); U32_("CallNextHookEx", 4, u_zero); U32_("GetMenuCheckMarkDimensions", 0, u_zero); U32_("CharNextA", 1, u_CharNextA); U32_("WINNLSEnableIME", 2, u_zero); U32_("GetMenu", 1, u_zero); U32_("GetPropA", 2, u_zero); U32_("SetPropA", 3, u_one); U32_("RemovePropA", 2, u_zero); U32_("GetTopWindow", 1, u_zero); U32_("DialogBoxParamA", 5, u_one); U32_("DialogBoxIndirectParamA", 5, u_one); U32_("EndDialog", 2, u_one); U32_("SendDlgItemMessageA", 5, u_zero); U32_("OpenClipboard", 1, u_zero); U32_("EmptyClipboard", 0, u_one); U32_("CloseClipboard", 0, u_one); U32_("SetClipboardData", 2, u_zero); U32_("DrawMenuBar", 1, u_one); U32_("RedrawWindow", 4, u_one);
}

/* virtual key -> DirectInput scan code (also WM_KEY lParam) */
u8 vk_to_dik(int vk) {
    static const char top[] = "QWERTYUIOP", mid[] = "ASDFGHJKL", low[] = "ZXCVBNM"; const char *p;
    if (vk >= 'A' && vk <= 'Z') { if ((p = strchr(top, vk))) return (u8)(0x10 + (p - top)); if ((p = strchr(mid, vk))) return (u8)(0x1E + (p - mid)); if ((p = strchr(low, vk))) return (u8)(0x2C + (p - low)); }
    if (vk >= '1' && vk <= '9') return (u8)(2 + vk - '1'); if (vk == '0') return 0x0B;
    if (vk >= 0x70 && vk <= 0x79) return (u8)(0x3B + vk - 0x70); if (vk == 0x7A) return 0x57; if (vk == 0x7B) return 0x58;
    static const u8 np[10] = { 0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49 }; if (vk >= 0x60 && vk <= 0x69) return np[vk - 0x60];
    switch (vk) { case 0x1B: return 1; case 8: return 0x0E; case 9: return 0x0F; case 13: return 0x1C; case 0x11: case 0xA2: return 0x1D; case 0xA3: return 0x9D; case 0x10: case 0xA0: return 0x2A; case 0xA1: return 0x36; case 0x12: case 0xA4: return 0x38; case 0xA5: return 0xB8; case 0x20: return 0x39; case 0x14: return 0x3A;
    case 0x26: return 0xC8; case 0x28: return 0xD0; case 0x25: return 0xCB; case 0x27: return 0xCD; case 0x24: return 0xC7; case 0x23: return 0xCF; case 0x21: return 0xC9; case 0x22: return 0xD1; case 0x2D: return 0xD2; case 0x2E: return 0xD3;
    case 0x6A: return 0x37; case 0x6B: return 0x4E; case 0x6D: return 0x4A; case 0x6E: return 0x53; case 0x6F: return 0xB5; case 0xBD: return 0x0C; case 0xBB: return 0x0D; case 0xDB: return 0x1A; case 0xDD: return 0x1B; case 0xBA: return 0x27; case 0xDE: return 0x28; case 0xC0: return 0x29; case 0xDC: return 0x2B; case 0xBC: return 0x33; case 0xBE: return 0x34; case 0xBF: return 0x35; }
    return 0;
}
static u8 scan_of(int vk) { return vk_to_dik(vk) & 0x7f; }
