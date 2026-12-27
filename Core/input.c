/* DINPUT (the game only uses a buffered mouse), joystick and mixer stubs, and the registry settings of the game */
#include "emu.h"
#include "state.h"
#include "user.h"
#include "d3d.h"
#include <stdlib.h>
#include <ctype.h>

/* ---------------- mouse ---------------- */
#define CURX 0x6A469Cu          /* pointer position kept by the game */
#define CURY 0x6A46A0u
typedef struct { struct { u32 ofs, data; } q[128]; int n; int abs_on, ax, ay; u32 vt_di, vt_dev, di, dev, seq; } IState;
static IState IS; static volatile int mouse_on;
void mouse_enable(int on) { mouse_on = on; }
int  mouse_enabled(void) { return mouse_on; }
static void put(u32 ofs, u32 data) { if (IS.n < 128) { IS.q[IS.n].ofs = ofs; IS.q[IS.n].data = data; IS.n++; } }
void dinput_rel(int dx, int dy) { if (dx) put(0, (u32)dx); if (dy) put(4, (u32)dy); }
void dinput_button(int right, int down) { put(right ? 0xD : 0xC, down ? 0x80 : 0); }
void dinput_abs(int x, int y) { IS.abs_on = 1; IS.ax = x; IS.ay = y; }
extern void pad_tick(void), pad_init(void);
/* the game's loops (one per kind of screen) all poll the mouse through 4322E1: remember which of them is running */
volatile u32 game_loop; u32 game_loop_bp;    /* frame pointer of the loop's function */
static void find_loop(void) { u32 b = C.r[EBP]; for (int i = 0; i < 8 && gok(b, 8); i++) { u32 r = rd32(b + 4); if (r > 0x401005 && r < 0x629000 && rd8(r - 5) == 0xE8 && r + rd32(r - 4) == 0x4322E1) { game_loop = r - 5; game_loop_bp = rd32(b); return; } u32 n = rd32(b); if (n <= b) return; b = n; } }
static void d_GetDeviceData(void) {
    find_loop(); pad_tick(); { extern void uifix_tick(void), cheat_tick(void), scriptfix_tick(void), minimap_unstuck_tick(void); uifix_tick(); cheat_tick(); scriptfix_tick(); minimap_unstuck_tick(); } user_pump_input(); u32 cb = ARG(1), o = ARG(2), pn = ARG(3), want = rd32(pn), got = 0;
    if (IS.abs_on) { int dx = IS.ax - (s32)rd32(CURX), dy = IS.ay - (s32)rd32(CURY); if (IS.n <= 126) { int k = 0; if (dy) k++; if (dx) k++; memmove(IS.q + k, IS.q, (size_t)IS.n * sizeof IS.q[0]); IS.n += k; if (dx) { IS.q[0].ofs = 0; IS.q[0].data = (u32)dx; } if (dy) { IS.q[k - 1].ofs = 4; IS.q[k - 1].data = (u32)dy; } } IS.abs_on = 0; }
    while (got < want && (int)got < IS.n) { if (o && cb >= 16) { u32 p = o + got * cb; wr32(p, IS.q[got].ofs); wr32(p + 4, IS.q[got].data); wr32(p + 8, vtime_ms()); wr32(p + 12, ++IS.seq); } got++; }
    if (!(ARG(4) & 1)) { IS.n -= (int)got; memmove(IS.q, IS.q + got, (size_t)IS.n * sizeof IS.q[0]); } wr32(pn, got); hle_ret(0);
}
static void d_GetDeviceState(void) { user_pump_input(); u32 n = ARG(1); memset(M + ARG(2), 0, n); if (n >= 16) { wr8(ARG(2) + 12, U.keys[1] & 0x80); wr8(ARG(2) + 13, U.keys[2] & 0x80); } hle_ret(0); }
static void i_CreateDevice(void) { wr32(ARG(2), IS.dev); hle_ret(0); }
static void i_Create(void) { wr32(ARG(2), IS.di); hle_ret(0); }
static void i_QI(void) { wr32(ARG(2), ARG(0)); hle_ret(0); }

/* ---------------- which screen the game is showing (any thread) ---------------- */
const char *game_frame(int *mode) {
    static char none[] = ""; *mode = -1; u32 f = rd32(0x6A4758); if (f < 0x10000 || !gok(f, 0x80)) return none; u32 vt = rd32(f); if (vt < 0x401000 || vt >= 0x940000) return none;
    u32 col = rd32(vt - 4); if (col < 0x401000 || col >= 0x940000) return none; u32 td = rd32(col + 12); if (td < 0x401000 || td >= 0x940000) return none; *mode = (int)rd32(f + 0x64); return (const char *)M + td + 8;      /* run-time type information: .?AVCTitleFrame@@ */
}

/* ---------------- no joystick, no volume control ---------------- */
static void j_none(void) { hle_ret(167); }
static void x_none(void) { hle_ret(2); }

/* ---------------- registry: defaults below, changes are kept in <save>/registry.txt ---------------- */
typedef struct { char key[100], name[40]; u32 type, n; u8 d[256]; } Val;
typedef struct { Val v[64]; int n; char open[32][100]; } RState;
static RState R;
static void low(char *d, int cap, const char *s) { int i = 0; for (; s[i] && i < cap - 1; i++) d[i] = (char)((u8)s[i] < 128 ? tolower((u8)s[i]) : s[i]); while (i && d[i - 1] == '\\') i--; d[i] = 0; }
static Val *rfind(const char *key, const char *name, int make) {
    for (int i = 0; i < R.n; i++) if (!strcmp(R.v[i].key, key) && !strcasecmp(R.v[i].name, name)) return &R.v[i]; if (!make || R.n == 64) return NULL;
    Val *v = &R.v[R.n++]; memset(v, 0, sizeof *v); snprintf(v->key, sizeof v->key, "%s", key); snprintf(v->name, sizeof v->name, "%s", name); return v;
}
static void rset(const char *key, const char *name, u32 type, const void *d, u32 n) { Val *v = rfind(key, name, 1); if (!v) return; v->type = type; v->n = n > 256 ? 256 : n; memcpy(v->d, d, v->n); }
static void rdw(const char *key, const char *name, u32 x) { rset(key, name, 4, &x, 4); }
#define KB "software\\projectarcturus\\arcturus"
static void rpath(char *p, int n) { snprintf(p, n, "%s/registry.txt", cfg.save_dir); }
static void rsave(void) { char p[1100]; rpath(p, sizeof p); FILE *f = fopen(p, "w"); if (!f) return; for (int i = 0; i < R.n; i++) { Val *v = &R.v[i]; fprintf(f, "%s|%s|%u|", v->key, v->name, v->type); for (u32 k = 0; k < v->n; k++) fprintf(f, "%02x", v->d[k]); fputc('\n', f); } fclose(f); }
static void rload(void) {
    char p[1100], l[900]; rpath(p, sizeof p); FILE *f = fopen(p, "r"); if (!f) return;
    while (fgets(l, sizeof l, f)) { char *a = strchr(l, '|'), *b = a ? strchr(a + 1, '|') : NULL, *c = b ? strchr(b + 1, '|') : NULL; if (!c) continue; *a = *b = *c = 0; if (strstr(l, "video setup")) continue; u8 d[256]; u32 n = 0; for (c++; isxdigit((u8)c[0]) && isxdigit((u8)c[1]) && n < 256; c += 2) { unsigned x; sscanf(c, "%2x", &x); d[n++] = (u8)x; } rset(l, a + 1, (u32)atoi(b + 1), d, n); } fclose(f);
}
static const char *rkey(u32 h) { u32 i = (h - 0x500) / 4; return h >= 0x500 && i < 32 ? R.open[i] : ""; }
static void ropen(const char *base, const char *sub, u32 out, int make) {
    char k[100], t[200]; snprintf(t, sizeof t, "%s%s%s", base, *base && *sub ? "\\" : "", sub); low(k, sizeof k, t); int ok = make; size_t l = strlen(k); for (int i = 0; i < R.n && !ok; i++) if (!strncmp(R.v[i].key, k, l) && (!R.v[i].key[l] || R.v[i].key[l] == '\\')) ok = 1;
    if (!ok) { emu_log("registry: no key %s", k); hle_ret(2); return; } for (u32 i = 0; i < 32; i++) if (!R.open[i][0]) { snprintf(R.open[i], 100, "%s", k); wr32(out, 0x500 + 4 * i); hle_ret(0); return; } hle_ret(8);
}
static void r_OpenEx(void) { ropen(rkey(ARG(0)), gstr(ARG(1)), ARG(4), 0); }
static void r_Open(void) { ropen(rkey(ARG(0)), gstr(ARG(1)), ARG(2), 0); }
static void r_CreateEx(void) { if (ARG(8)) wr32(ARG(8), 2); ropen(rkey(ARG(0)), gstr(ARG(1)), ARG(7), 1); }
static void r_Close(void) { u32 i = (ARG(0) - 0x500) / 4; if (ARG(0) >= 0x500 && i < 32) R.open[i][0] = 0; hle_ret(0); }
static void r_Query(void) {
    Val *v = rfind(rkey(ARG(0)), gstr(ARG(1)), 0); if (!v) { emu_log("registry: no value %s\\%s", rkey(ARG(0)), gstr(ARG(1))); hle_ret(2); return; }
    if (ARG(3)) wr32(ARG(3), v->type); u32 cap = ARG(5) ? rd32(ARG(5)) : 0; if (ARG(5)) wr32(ARG(5), v->n); if (ARG(4)) { if (cap < v->n) { hle_ret(234); return; } memcpy(M + ARG(4), v->d, v->n); } hle_ret(0);
}
static void r_Set(void) { const char *k = rkey(ARG(0)); emu_log("registry: set %s\\%s", k, gstr(ARG(1))); if (gok(ARG(4), ARG(5))) rset(k, gstr(ARG(1)), ARG(3), M + ARG(4), ARG(5)); rsave(); hle_ret(0); }
static void r_Delete(void) { hle_ret(0); }

void input_init(void) {
    pad_init();
    memset(&IS, 0, sizeof IS); memset(&R, 0, sizeof R); state_register("input", &IS, sizeof IS); state_register("registry", R.open, sizeof R.open);
    static const char vs[] = KB "\\video setup", ss[] = KB "\\sound setup"; static const u8 hal[16] = { 0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11, 0x81, 0x6f, 0, 0, 0xc0, 0x20, 0x15, 0x6e }, zero[16] = { 0 }; static const char dn[] = "\xc1\xd6 \xb5\xf0\xbd\xba\xc7\xc3\xb7\xb9\xc0\xcc \xb5\xe5\xb6\xf3\xc0\xcc\xb9\xf6";   /* "주 디스플레이 드라이버" */
    rdw(KB, "installed", 1); rdw(vs, "SetWizard", 0xc8); rdw(vs, "isFullScreenMode", 1); rdw(vs, "isLowResTexture", 0); rdw(vs, "isLowResSprite", 0); rdw(vs, "useCompressedTexture", 0); rdw(vs, "Width", (u32)GW); rdw(vs, "Height", (u32)GH); rdw(vs, "BitPerPixel", 16); rdw(vs, "FrameSkip", 1); rdw(vs, "zBufferSort", 0); rdw(vs, "wFogRender", 1); rdw(vs, "Filtering", 1); rdw(vs, "SprFiltering", 1); rdw(vs, "TexelShift", 0); rdw(vs, "SingleDecal", 0);
    rset(vs, "DeviceName", 1, dn, sizeof dn); rset(vs, "GuidDevice", 3, hal, 16); rset(vs, "GuidDriver", 3, zero, 16); rdw(ss, "Use3dSound", 1); rdw(ss, "SoundDriver", 0); rdw(ss, "SoundOutPut", 0); rdw(ss, "UseSound", 1); rload();
    #define ADV(n, a, f) hle_register("ADVAPI32", n, a, f)
    ADV("RegOpenKeyExA", 5, r_OpenEx); ADV("RegOpenKeyA", 3, r_Open); ADV("RegCreateKeyExA", 9, r_CreateEx); ADV("RegCloseKey", 1, r_Close); ADV("RegQueryValueExA", 6, r_Query); ADV("RegSetValueExA", 6, r_Set); ADV("RegDeleteValueA", 2, r_Delete);
    #define WM(n, a, f) hle_register("WINMM", n, a, f)
    WM("joyGetPosEx", 2, j_none); WM("joyGetNumDevs", 0, com_ok); WM("mixerOpen", 5, x_none); WM("mixerClose", 1, com_ok); WM("mixerGetLineInfoA", 3, x_none); WM("mixerGetLineControlsA", 3, x_none); WM("mixerGetControlDetailsA", 3, x_none); WM("mixerSetControlDetails", 3, x_none);
    #define Z com_unimpl
    #define K com_ok
    { int a[] = { 3,1,1,4,5,2,3,3 }; hle_fn f[] = { i_QI, com_one, com_one, i_CreateDevice, Z, K, K, K }; IS.vt_di = hle_vtbl("DINPUT", "IDirectInput", 8, a, f); }
    { int a[] = { 3,1,1,2,4,3,3,1,1,3,5,2,2,3,4,2,3,4 }; hle_fn f[] = { i_QI, com_one, com_one, Z, Z, Z, K, K, K, d_GetDeviceState, d_GetDeviceData, K, K, K, Z, Z, K, K }; IS.vt_dev = hle_vtbl("DINPUT", "IDirectInputDevice", 18, a, f); }
    IS.di = obj_alloc(16); wr32(IS.di, IS.vt_di); IS.dev = obj_alloc(16); wr32(IS.dev, IS.vt_dev); hle_register("DINPUT", "DirectInputCreateA", 4, i_Create);
}
