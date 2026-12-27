#include <math.h>
/* DDRAW: DirectDraw 4 surfaces and Direct3D 3 (DirectX 6) devices on top of gfx.c.
   The game transforms everything itself and only uses IDirect3DDevice3::DrawPrimitive with screen coordinates. */
#include "emu.h"
#include "state.h"
#include "gfx.h"
#include "d3d.h"
#include <stdlib.h>

typedef struct { u32 flags, bpp, r, g, b, a; } Fmt;        /* DDPIXELFORMAT flags and masks */
typedef struct { int used; u32 refs, w, h, pitch, bits, caps, ck_on, ck_lo, ck_hi; Fmt f; int back, zbuf, front; u32 lockflags; } Surf;
typedef struct {
    Surf s[MAX_SURF]; int hint; u32 objs, vt_s4, vt_t2, vt_dd, vt_d3d, vt_dev, vt_vp, dd, d3d, dev, vp, clip, vt_clip; int primary, target;
    u32 rs[256], tss[8][32]; int tex[8]; u32 vpdata[11]; u32 mat[8][16]; u32 refs[4];
} DState;
static DState D;
static int gs_dirty = 1; static GState G;
static u16 *locked_copy;        /* back buffer as it was when the game locked it */

static const Fmt F565 = { 0x40, 16, 0xf800, 0x7e0, 0x1f, 0 }, F1555 = { 0x41, 16, 0x7c00, 0x3e0, 0x1f, 0x8000 }, F4444 = { 0x41, 16, 0xf00, 0xf0, 0xf, 0xf000 }, FZ16 = { 0x400, 16, 0, 0xffff, 0, 0 };

/* ---------------- helpers ---------------- */
u32 hle_vtbl(const char *dll, const char *iface, int n, const int *na, hle_fn *f) {
    u32 vt = obj_alloc((u32)n * 4); for (int k = 0; k < n; k++) { char nm[40]; snprintf(nm, sizeof nm, "%s::%d", iface, k); wr32(vt + 4 * (u32)k, hle_thunk_addr(hle_register(dll, nm, na[k], f[k]))); } return vt;
}
extern const char *hle_cur_name(void);
void com_unimpl(void) { static int n; if (n++ < 60) emu_log("unimplemented %s from %s", hle_cur_name(), mod_describe(rd32(C.r[ESP]))); hle_ret(0x80004001u); }
void com_ok(void) { hle_ret(0); }
void com_one(void) { hle_ret(1); }
static int sidx(u32 ifc) { if (ifc < D.objs || ifc >= D.objs + MAX_SURF * 32) return -1; int i = (int)rd32(ifc + 4); return i >= 0 && i < MAX_SURF && D.s[i].used ? i : -1; }
static u32 sobj(int i) { return D.objs + (u32)i * 32; }
static void put_fmt(u32 p, const Fmt *f) { memset(M + p, 0, 32); wr32(p, 32); wr32(p + 4, f->flags); wr32(p + 12, f->bpp); wr32(p + 16, f->r); wr32(p + 20, f->g); wr32(p + 24, f->b); wr32(p + 28, f->a); }
static void get_fmt(u32 p, Fmt *f) { f->flags = rd32(p + 4); f->bpp = rd32(p + 12); f->r = rd32(p + 16); f->g = rd32(p + 20); f->b = rd32(p + 24); f->a = f->flags & 1 ? rd32(p + 28) : 0; }
/* -1 when the surface cannot be made. A picture that is missing from the game's data leaves its size unset, so sizes no card
   ever offered do arrive here (red240.bmp on the way to Sizz's mind, chapter 3): Windows answers with an error and the game goes on. */
static int new_surf(u32 w, u32 h, const Fmt *f, u32 caps) {
    if (!w || !h || w > 4096 || h > 4096) { emu_log("surface %ux%u refused", w, h); return -1; }
    int i = -1; for (int k = 0; k < MAX_SURF; k++) { int j = (D.hint + k) % MAX_SURF; if (!D.s[j].used) { i = j; break; } } if (i < 0) { emu_log("out of surfaces"); return -1; }
    D.hint = (i + 1) % MAX_SURF; Surf *s = &D.s[i]; memset(s, 0, sizeof *s); s->used = 1; s->refs = 1; s->w = w; s->h = h; s->f = *f; s->caps = caps; s->pitch = (w * f->bpp / 8 + 7) & ~7u; s->back = s->zbuf = s->front = -1;
    if (!(caps & 0x20000)) { s->bits = gheap_alloc(s->pitch * h, 1); if (!s->bits) { s->used = 0; emu_log("out of memory for surface %ux%u", w, h); return -1; } }
    u32 o = sobj(i); wr32(o, D.vt_s4); wr32(o + 4, (u32)i); wr32(o + 16, D.vt_t2); wr32(o + 20, (u32)i); gfx_tex_dirty(i); return i;
}
static void free_surf(int i) { Surf *s = &D.s[i]; if (s->bits) gheap_free(s->bits); gfx_tex_free(i); for (int k = 0; k < 8; k++) if (D.tex[k] == i + 1) { D.tex[k] = 0; gs_dirty = 1; } if (D.primary == i) D.primary = -1; if (D.target == i) D.target = -1; s->used = 0; }
static void rel_surf(int i) { Surf *s = &D.s[i]; if (--s->refs == 0) { int b = s->back, z = s->zbuf; free_surf(i); if (b >= 0 && D.s[b].used) rel_surf(b); (void)z; } }
static int is_target(int i) { return i >= 0 && (i == D.primary || (D.primary >= 0 && i == D.s[D.primary].back)); }
u32 d3d_make_surface(u32 w, u32 h) { int i = new_surf(w, h, &F565, 0x1800 & ~0x1000u); return i < 0 ? 0 : sobj(i); }
int d3d_surface_info(u32 ifc, u32 *bits, u32 *pitch, u32 *w, u32 *h) { int i = sidx(ifc); if (i < 0) return 0; *bits = D.s[i].bits; *pitch = D.s[i].pitch; *w = D.s[i].w; *h = D.s[i].h; return 1; }
void d3d_surface_changed(u32 ifc) { int i = sidx(ifc); if (i >= 0) gfx_tex_dirty(i); }

/* RGBA8 copy of a surface for the renderer; colour-keyed texels become transparent and take over the colour of their neighbours */
static u32 x565[65536], x1555[65536], x4444[65536]; static int xready;
static void xinit(void) {
    xready = 1; for (u32 i = 0; i < 65536; i++) {
        u32 r = i >> 11, g = i >> 5 & 63, b = i & 31; x565[i] = (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16 | 0xff000000u;
        r = i >> 10 & 31; g = i >> 5 & 31; x1555[i] = (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | (i & 0x8000 ? 0xff000000u : 0);
        x4444[i] = (i >> 8 & 15) * 17 | ((i >> 4 & 15) * 17) << 8 | ((i & 15) * 17) << 16 | (i >> 12) * 17u << 24;
    }
}
int d3d_surface_rgba(int i, u32 **pix, int *w, int *h) {
    static u32 *buf; static u32 cap; Surf *s = &D.s[i]; if (!s->used || !s->bits) return 0; if (!xready) xinit(); u32 n = s->w * s->h; if (n > cap) { cap = n; buf = realloc(buf, n * 4); }
    if (s->f.bpp == 32) { for (u32 y = 0; y < s->h; y++) { const u32 *q = (const u32 *)(M + s->bits + y * s->pitch); for (u32 x = 0; x < s->w; x++) { u32 c = q[x]; buf[y * s->w + x] = (c & 0xff00ff00u) | (c >> 16 & 255) | (c & 255) << 16 | (s->f.a ? 0 : 0xff000000u); } } }
    else { const u32 *t = s->f.a == 0xf000 ? x4444 : s->f.a == 0x8000 || s->f.r == 0x7c00 ? x1555 : x565; u32 oa = s->f.r == 0x7c00 && !s->f.a ? 0xff000000u : 0;
        for (u32 y = 0; y < s->h; y++) { const u16 *q = (const u16 *)(M + s->bits + y * s->pitch); u32 *o = buf + y * s->w; for (u32 x = 0; x < s->w; x++) o[x] = t[q[x]] | oa; } }
    if (s->ck_on && s->f.bpp == 16) {
        for (u32 y = 0; y < s->h; y++) { const u16 *q = (const u16 *)(M + s->bits + y * s->pitch); u32 *o = buf + y * s->w; for (u32 x = 0; x < s->w; x++) if (q[x] >= s->ck_lo && q[x] <= s->ck_hi) o[x] = 0; }
        for (int y = 0; y < (int)s->h; y++) for (int x = 0; x < (int)s->w; x++) { u32 *o = &buf[y * s->w + x]; if (*o >> 24) continue; u32 r = 0, g = 0, b = 0, c = 0; for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) { int X = x + dx, Y = y + dy; if (X < 0 || Y < 0 || X >= (int)s->w || Y >= (int)s->h) continue; u32 v = buf[Y * s->w + X]; if (v >> 24 == 255) { r += v & 255; g += v >> 8 & 255; b += v >> 16 & 255; c++; } } if (c) *o = r / c | (g / c) << 8 | (b / c) << 16; }
    }
    *pix = buf; *w = (int)s->w; *h = (int)s->h; return 1;
}

/* ---------------- drawing ---------------- */
static float fl(u32 v) { float f; memcpy(&f, &v, 4); return f; }
static void build_state(void) {
    GState *g = &G; memset(g, 0, sizeof *g); u32 *r = D.rs, *t = D.tss[0]; g->tex = (u32)D.tex[0]; gs_dirty = 0;
    g->blend = r[27] != 0; g->sblend = (u8)r[19]; g->dblend = (u8)r[20]; g->ztest = r[7] != 0; g->zwrite = r[14] != 0; g->zfunc = (u8)r[23]; g->atest = r[15] != 0; g->afunc = (u8)r[25]; g->aref = (u8)r[24]; g->cull = (u8)r[22]; g->specular = r[29] != 0; g->zbias = (u8)r[47];
    if (!g->ztest) { g->zwrite = g->zfunc = 0; } if (!g->blend) g->sblend = g->dblend = 0; if (!g->atest) g->afunc = g->aref = 0;
    g->cop = (u8)t[1]; g->carg1 = (u8)t[2]; g->carg2 = (u8)t[3]; g->aop = (u8)t[4]; g->aarg1 = (u8)t[5]; g->aarg2 = (u8)t[6]; g->magf = (u8)t[16]; g->minf = (u8)t[17]; g->addru = (u8)t[13]; g->addrv = (u8)t[14]; g->tfactor = r[60];
    if (g->tex) { Surf *s = &D.s[g->tex - 1]; g->texalpha = s->f.a != 0; g->ckey = r[41] && s->ck_on; }
    if (r[28]) { g->fogcolor = r[34] & 0xffffff; u32 m = r[35]; g->fog = m == 0 ? 1 : m == 3 ? 2 : m == 1 ? 3 : 4; if (m) { g->fogstart = fl(r[36]); g->fogend = fl(r[37]); g->fogdens = fl(r[38]); g->wfog = fl(D.mat[3][11]) != 0 && fl(D.mat[3][11]) != 1; } }
}
static GVert tv[8192];
static void rd_vert(GVert *o, const u8 *p, u32 fvf) { memset(o, 0, sizeof *o); memcpy(o, p, 16); p += 16; o->diff = 0xffffffffu; o->spec = 0xff000000u; if (fvf & 0x40) { memcpy(&o->diff, p, 4); p += 4; } if (fvf & 0x80) { memcpy(&o->spec, p, 4); p += 4; } if ((fvf & 0xf00) >= 0x100) memcpy(&o->u, p, 8); }
static void quad_line(const GVert *a, const GVert *b, GVert *o) {         /* one original pixel wide */
    float dx = b->x - a->x, dy = b->y - a->y; int steep = (dy < 0 ? -dy : dy) > (dx < 0 ? -dx : dx); GVert p[4] = { *a, *b, *b, *a };
    if (steep) { if (dy < 0) { p[0].y += 1; p[3].y += 1; } else { p[1].y += 0; } p[2].x += 1; p[3].x += 1; } else { p[2].y += 1; p[3].y += 1; }
    o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = p[0]; o[4] = p[2]; o[5] = p[3];
}
int d3d_trace;
/* Direct3D 6 has the centres of the pixels at whole coordinates, OpenGL half a pixel further. Rectangles keep their corners (they
   must cover whole pixels at any target size) and get their texture moved instead; the rest is moved by half a target pixel.
   Rectangles that show a texture pixel by pixel are not filtered. Returns 1 for those. */
static int align(GVert *v, u32 type, u32 n) {
    if (type == 5 && n == 4 && v[0].y == v[1].y && v[2].y == v[3].y && v[0].x == v[2].x && v[1].x == v[3].x) {
        if (!G.tex) return 0; const Surf *s = &D.s[G.tex - 1]; float dx = v[3].x - v[0].x, dy = v[3].y - v[0].y; if (dx == 0 || dy == 0) return 0;
        float w = (float)s->w, h = (float)s->h, kx = (v[3].u - v[0].u) / dx, ky = (v[3].v - v[0].v) / dy, sx = kx * 0.5f, sy = ky * 0.5f;
        int one = fabsf(fabsf(kx) * w - 1) < 0.004f && fabsf(fabsf(ky) * h - 1) < 0.004f && v[0].x == floorf(v[0].x) && v[0].y == floorf(v[0].y);
        if (one) { float a = v[0].u * w, b = v[0].v * h; if (fabsf(a - floorf(a) - 0.5f) > 0.3f) sx = 0; if (fabsf(b - floorf(b) - 0.5f) > 0.3f) sy = 0; }
        for (int i = 0; i < 4; i++) { v[i].u -= sx; v[i].v -= sy; } return one;
    }
    float d = 0.5f / (float)gfx_scale(); for (u32 i = 0; i < n; i++) { v[i].x += d; v[i].y += d; } return 0;
}
static void v_DrawPrimitive(void) {
    u32 type = ARG(1), fvf = ARG(2), vp = ARG(3), n = ARG(4); hle_ret(0); if (n > 2048) n = 2048; if (!n) return;
    if ((fvf & 0xe) != 4) { static int k; if (k++ < 5) emu_log("DrawPrimitive: untransformed vertices %x", fvf); return; }
    u32 st = 16 + (fvf & 0x40 ? 4 : 0) + (fvf & 0x80 ? 4 : 0) + (fvf >> 8 & 15) * 8; if (!gok(vp, n * st)) return; const u8 *p = M + vp;
    if (gs_dirty) build_state();
    static GVert in[2048]; if (fvf == 0x1c4) memcpy(in, p, n * 32); else for (u32 i = 0; i < n; i++) rd_vert(&in[i], p + i * st, fvf);
    if (d3d_trace) { Surf *s = G.tex ? &D.s[G.tex - 1] : NULL; emu_log("draw t%u fvf %x n%u tex %d %ux%u a%x ck%d blend %d %d/%d z %d%d at %d f%d r%d fog %d filt %d%d adr %d cop %d,%x,%x aop %d,%x,%x spec %d ret %s", type, fvf, n, G.tex, s ? s->w : 0, s ? s->h : 0, s ? s->f.a : 0, G.ckey, G.blend, G.sblend, G.dblend, G.ztest, G.zwrite, G.atest, G.afunc, G.aref, G.fog, G.magf, G.minf, G.addru, G.cop, G.carg1, G.carg2, G.aop, G.aarg1, G.aarg2, G.specular, mod_describe(rd32(C.r[ESP]))); for (u32 i = 0; i < n && i < 4; i++) emu_log("   %.3f %.3f z%.5f w%.6f %08x %08x  %.5f %.5f", in[i].x, in[i].y, in[i].z, in[i].rhw, in[i].diff, in[i].spec, in[i].u, in[i].v); }
    int one = align(in, type, n); GVert *o = tv; int flat = D.rs[9] == 1;
    switch (type) {
    case 4: n -= n % 3; memcpy(o, in, n * 32); if (flat) for (u32 i = 0; i < n; i++) { o[i].diff = in[i - i % 3].diff; } o += n; break;
    case 5: for (u32 i = 0; i + 2 < n; i++, o += 3) { o[0] = in[i + (i & 1)]; o[1] = in[i + 1 - (i & 1)]; o[2] = in[i + 2]; if (flat) o[0].diff = o[1].diff = o[2].diff = in[i].diff; } break;
    case 6: for (u32 i = 1; i + 1 < n; i++, o += 3) { o[0] = in[0]; o[1] = in[i]; o[2] = in[i + 1]; if (flat) o[0].diff = o[1].diff = o[2].diff = in[i].diff; } break;
    case 1: for (u32 i = 0; i < n && o < tv + 8180; i++, o += 6) { GVert a = in[i], b = a; b.x += 1; quad_line(&a, &b, o); } break;
    case 2: for (u32 i = 0; i + 1 < n; i += 2, o += 6) quad_line(&in[i], &in[i + 1], o); break;
    case 3: for (u32 i = 0; i + 1 < n && o < tv + 8180; i++, o += 6) quad_line(&in[i], &in[i + 1], o); break;
    }
    if (one && G.magf > 1) { u8 m = G.magf, i = G.minf; G.magf = G.minf = 1; gfx_draw(&G, tv, (int)(o - tv)); G.magf = m; G.minf = i; } else gfx_draw(&G, tv, (int)(o - tv));
}
static void v_SetRenderState(void) { u32 k = ARG(1), v = ARG(2); hle_ret(0); if (k >= 256 || D.rs[k] == v) return; D.rs[k] = v; gs_dirty = 1;
    /* old style texture states are the same as those of stage 0 */
    if (k == 3) D.tss[0][12] = D.tss[0][13] = D.tss[0][14] = v; else if (k == 44) D.tss[0][13] = v; else if (k == 45) D.tss[0][14] = v; else if (k == 17) D.tss[0][16] = v == 2 ? 2 : 1; else if (k == 18) D.tss[0][17] = v == 2 || v == 4 || v == 6 ? 2 : 1;
    else if (k == 21) { u32 *t = D.tss[0]; t[2] = 2; t[3] = 1; t[5] = 2; t[6] = 1; switch (v) { case 1: case 7: t[1] = 2; t[4] = 2; break; case 3: t[1] = 13; t[4] = 3; break; case 4: t[1] = 4; t[4] = 4; break; case 8: t[1] = 7; t[4] = 2; break; default: t[1] = 4; t[4] = 2; } } }
static void v_GetRenderState(void) { wr32(ARG(2), ARG(1) < 256 ? D.rs[ARG(1)] : 0); hle_ret(0); }
static void v_SetTSS(void) { u32 s = ARG(0 + 1), k = ARG(2), v = ARG(3); hle_ret(0); if (s >= 8 || k >= 32 || D.tss[s][k] == v) return; if (s && k == 1 && v > 1) { static int n; if (n++ < 5) emu_log("texture stage %u used (op %u)", s, v); } D.tss[s][k] = v; if (k == 12) D.tss[s][13] = D.tss[s][14] = v; gs_dirty = 1; }
static void v_GetTSS(void) { wr32(ARG(3), ARG(1) < 8 && ARG(2) < 32 ? D.tss[ARG(1)][ARG(2)] : 0); hle_ret(0); }
static void v_SetTexture(void) { u32 s = ARG(1); int i = sidx(ARG(2)); hle_ret(0); if (s >= 8) return; if (s && i >= 0) { static int n; if (n++ < 5) emu_log("texture in stage %u", s); } if (D.tex[s] != i + 1) { D.tex[s] = i + 1; gs_dirty = 1; } }
static void v_GetTexture(void) { u32 s = ARG(1); int i = s < 8 ? D.tex[s] - 1 : -1; wr32(ARG(2), i >= 0 ? sobj(i) + 16 : 0); if (i >= 0) D.s[i].refs++; hle_ret(0); }
static void v_SetTransform(void) { u32 k = ARG(1); if (k < 8 && gok(ARG(2), 64)) { memcpy(D.mat[k], M + ARG(2), 64); gs_dirty = 1; } hle_ret(0); }
static void v_GetTransform(void) { u32 k = ARG(1); if (k < 8) memcpy(M + ARG(2), D.mat[k], 64); hle_ret(0); }
static void v_SetRenderTarget(void) { int i = sidx(ARG(1)); static int n; if (!is_target(i) && n++ < 5) emu_log("SetRenderTarget: texture target"); hle_ret(0); }
static void v_GetRenderTarget(void) { int i = D.target; wr32(ARG(1), i >= 0 ? sobj(i) : 0); if (i >= 0) D.s[i].refs++; hle_ret(0); }
static void v_SetCurrentViewport(void) { hle_ret(0); }
static void v_GetCurrentViewport(void) { wr32(ARG(1), D.vp); hle_ret(0); }
static void v_GetDirect3D(void) { wr32(ARG(1), D.d3d); hle_ret(0); }
static void v_ValidateDevice(void) { if (ARG(1)) wr32(ARG(1), 1); hle_ret(0); }
static void v_EnumTextureFormats(void) { u32 cb = ARG(1), cx = ARG(2), p = gheap_alloc(32, 1); static const Fmt *f[] = { &F565, &F1555, &F4444 }; for (int i = 0; i < 3; i++) { put_fmt(p, f[i]); u32 a[2] = { p, cx }; if (!guest_call(cb, 2, a)) break; } gheap_free(p); hle_ret(0); }
static void dev_desc(u32 p, int hw) {
    u32 sz = rd32(p); if (sz < 100 || sz > 252) sz = 252; u8 b[252]; memset(b, 0, sizeof b); u32 *d = (u32 *)b; d[0] = sz;
    d[1] = 0x7ff; d[2] = hw ? 2 : 0; d[3] = 0x1 | 0x10 | 0x40 | 0x100 | 0x200 | 0x400 | 0x800 | 0x1000; d[4] = 8; d[5] = 1; d[6] = 1; d[7] = 16; d[8] = 7; d[9] = 1; d[10] = 8;
    u32 pc[14] = { 56, 0x72, 0x1 | 0x10 | 0x80 | 0x100 | 0x2000 | 0x100000 | 0x10 /* dither, ztest, fog vertex/table, mip bias, w-fog */, 0xff, 0x1fff, 0x1fff, 0xff, 0x7fffff & 0x3ffff, 0x1 | 0x4 | 0x8 | 0x20 /* perspective, alpha, transparency */, 0x3f | 0x3000300, 0xff, 0x1f, 32, 32 };
    memcpy(d + 11, pc, 56); memcpy(d + 25, pc, 56); d[39] = 0x400 | 0x100; d[40] = 0x400; d[43] = 1; d[44] = 1; d[45] = 1024; d[46] = 1024; d[47] = d[49] = 1; d[48] = d[50] = 32; d[51] = 2048; d[52] = 1024; d[53] = 1;
    float g = 32768; float ng = -g; memcpy(d + 54, &ng, 4); memcpy(d + 55, &ng, 4); memcpy(d + 56, &g, 4); memcpy(d + 57, &g, 4); d[60] = 8; d[61] = 0x3fffff & 0xffffff; d[62] = 8 | 2 << 16; if (!hw) d[1] = 0;
    memcpy(M + p, b, sz);
}
static void v_GetCaps(void) { if (ARG(1)) dev_desc(ARG(1), 1); if (ARG(2)) dev_desc(ARG(2), 0); hle_ret(0); }
static void v_AddRef(void) { hle_ret(2); }
static void v_Release(void) { hle_ret(1); }
static void dev_defaults(void) {
    memset(D.rs, 0, sizeof D.rs); memset(D.tss, 0, sizeof D.tss); memset(D.tex, 0, sizeof D.tex); u32 *r = D.rs; r[7] = 1; r[8] = 3; r[9] = 2; r[14] = 1; r[19] = 2; r[20] = 1; r[22] = 3; r[23] = 4; r[25] = 8; r[60] = 0xffffffffu; float one = 1; memcpy(&r[37], &one, 4); memcpy(&r[38], &one, 4);
    for (int s = 0; s < 8; s++) { u32 *t = D.tss[s]; t[1] = s ? 1 : 4; t[2] = 2; t[3] = 1; t[4] = s ? 1 : 2; t[5] = 2; t[6] = 1; t[12] = t[13] = t[14] = 1; t[16] = t[17] = t[18] = 1; } gs_dirty = 1;
}

/* ---------------- viewport ---------------- */
static void p_SetViewport2(void) { memcpy(D.vpdata, M + ARG(1), 44); hle_ret(0); }
static void p_GetViewport2(void) { memcpy(M + ARG(1), D.vpdata, 44); wr32(ARG(1), 44); hle_ret(0); }
static void p_Clear2(void) {
    u32 n = ARG(1), rc = ARG(2), f = ARG(3), c = ARG(4); float z = fl(ARG(5)); hle_ret(0); float r = (c >> 16 & 255) / 255.0f, g = (c >> 8 & 255) / 255.0f, b = (c & 255) / 255.0f;
    if (!n || !rc) { gfx_clear(f & 1, f >> 1 & 1, r, g, b, z, 0, 0, GW, GH); return; } for (u32 i = 0; i < n; i++, rc += 16) gfx_clear(f & 1, f >> 1 & 1, r, g, b, z, (s32)rd32(rc), (s32)rd32(rc + 4), (s32)rd32(rc + 8), (s32)rd32(rc + 12));
}
static void p_Clear(void) { u32 n = ARG(1), rc = ARG(2), f = ARG(3); hle_ret(0); for (u32 i = 0; i < n; i++, rc += 16) gfx_clear(f & 1, f >> 1 & 1, 0, 0, 0, 1, (s32)rd32(rc), (s32)rd32(rc + 4), (s32)rd32(rc + 8), (s32)rd32(rc + 12)); }

/* ---------------- Direct3D ---------------- */
static const u8 HALGUID[16] = { 0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11, 0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e };
static void e_EnumDevices(void) {
    u32 cb = ARG(1), cx = ARG(2), m = gheap_alloc(1024, 1); memcpy(M + m, HALGUID, 16); gstrcpy_out(m + 32, "Direct3D HAL"); gstrcpy_out(m + 64, "Direct3D HAL"); wr32(m + 256, 252); wr32(m + 512, 252); dev_desc(m + 256, 1); dev_desc(m + 512, 0);
    u32 a[6] = { m, m + 32, m + 64, m + 256, m + 512, cx }; guest_call(cb, 6, a); gheap_free(m); hle_ret(0);
}
static void e_FindDevice(void) { u32 o = ARG(2); memset(M + o + 4, 0, 520); memcpy(M + o + 4, HALGUID, 16); wr32(o + 20, 252); wr32(o + 272, 252); dev_desc(o + 20, 1); dev_desc(o + 272, 0); hle_ret(0); }
static void e_CreateViewport(void) { wr32(ARG(1), D.vp); hle_ret(0); }
static void e_CreateDevice(void) { D.target = sidx(ARG(2)); dev_defaults(); wr32(ARG(3), D.dev); emu_log("Direct3D device created"); hle_ret(0); }
static void e_EnumZ(void) { u32 cb = ARG(2), cx = ARG(3), p = gheap_alloc(32, 1); put_fmt(p, &FZ16); u32 a[2] = { p, cx }; guest_call(cb, 2, a); gheap_free(p); hle_ret(0); }

/* ---------------- DirectDraw ---------------- */
static int qi_common(u32 iid) {
    switch (iid) { case 0x6c14db80: case 0xb3a6f3e0: case 0x9c59509a: case 0: return (int)D.dd; case 0xbb223240: case 0x3bba0080: case 0x6aae1ec1: return (int)D.d3d; } return 0;
}
static void q_QI(void) { u32 r = (u32)qi_common(rd32(ARG(1))); wr32(ARG(2), r); if (!r) emu_log("QueryInterface %08x from %s", rd32(ARG(1)), mod_describe(rd32(C.r[ESP]))); hle_ret(r ? 0 : 0x80004002u); }
static void put_desc(int i, u32 p) {
    Surf *s = &D.s[i]; u32 sz = rd32(p); if (sz < 108 || sz > 124) sz = 124; memset(M + p, 0, sz); wr32(p, sz); wr32(p + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | (s->ck_on ? 0x10000 : 0)); wr32(p + 8, s->h); wr32(p + 12, s->w); wr32(p + 16, s->pitch);
    if (s->ck_on) { wr32(p + 64, s->ck_lo); wr32(p + 68, s->ck_hi); } put_fmt(p + 72, &s->f); wr32(p + 104, s->caps); if (s->back >= 0) wr32(p + 20, 1);
}
static void c_CreateSurface(void) {
    u32 d = ARG(1), fl_ = rd32(d + 4), caps = fl_ & 1 ? rd32(d + 104) : 0x40; u32 w = fl_ & 4 ? rd32(d + 12) : (u32)GW, h = fl_ & 2 ? rd32(d + 8) : (u32)GH; Fmt f = F565;
    if (caps & 0x200) {
        int p = new_surf((u32)GW, (u32)GH, &F565, 0x200 | 0x4000 | 0x10000000 | (caps & 0x2018)); if (p < 0) { cpu_halt("out of memory for surfaces"); return; } D.primary = p;
        if (fl_ & 0x20 && rd32(d + 20)) { int b = new_surf((u32)GW, (u32)GH, &F565, 4 | 0x18 | 0x2000 | 0x4000 | 0x10000000); if (b < 0) { cpu_halt("out of memory for surfaces"); return; } D.s[p].back = b; D.s[b].front = p; }
        emu_log("primary surface %dx%d (game %ux%u), %u back buffers", GW, GH, rd32(0x6996F4), rd32(0x6996F8), fl_ & 0x20 ? rd32(d + 20) : 0); wr32(ARG(2), sobj(p)); hle_ret(0); return;
    }
    if (caps & 0x20000) f = FZ16; else if (fl_ & 0x1000) { get_fmt(d + 72, &f); if (f.bpp != 16 && f.bpp != 32) { emu_log("CreateSurface: %u bit %x", f.bpp, f.flags); hle_ret(0x88760091u); return; } }
    int i = new_surf(w, h, &f, caps); if (i < 0) { hle_ret(0x8876017Cu); return; } if (fl_ & 0x10000) { D.s[i].ck_on = 1; D.s[i].ck_lo = rd32(d + 64); D.s[i].ck_hi = rd32(d + 68); }
    wr32(ARG(2), sobj(i)); hle_ret(0);
}
static void c_EnumDisplayModes(void) { u32 cb = ARG(4), cx = ARG(3), p = gheap_alloc(124, 1); wr32(p, 124); wr32(p + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x40000); wr32(p + 8, (u32)GH); wr32(p + 12, (u32)GW); wr32(p + 16, (u32)GW * 2); wr32(p + 24, 60); put_fmt(p + 72, &F565); u32 a[2] = { p, cx }; guest_call(cb, 2, a); gheap_free(p); hle_ret(0); }
static void ddcaps(u32 p) { if (!p) return; u32 n = rd32(p); if (n < 64 || n > 400) n = 316; memset(M + p, 0, n); wr32(p, n); wr32(p + 4, 0x1 | 0x40 | 0x200000 | 0x400000 | 0x4000000 | 0x80000000u); wr32(p + 8, 0x80000); wr32(p + 12, 0x200 | 0x800); wr32(p + 56, 0x400); wr32(p + 60, 64 << 20); wr32(p + 64, 60 << 20); }
static void c_GetCaps(void) { ddcaps(ARG(1)); ddcaps(ARG(2)); hle_ret(0); }
static void c_GetDisplayMode(void) { u32 p = ARG(1), n = rd32(p); memset(M + p, 0, n > 124 ? 124 : n); wr32(p, n); wr32(p + 4, 0x2 | 0x4 | 0x8 | 0x1000 | 0x40000); wr32(p + 8, (u32)GH); wr32(p + 12, (u32)GW); wr32(p + 16, (u32)GW * 2); wr32(p + 24, 60); put_fmt(p + 72, &F565); hle_ret(0); }
static void c_GetAvailableVidMem(void) { if (ARG(2)) wr32(ARG(2), 64 << 20); if (ARG(3)) wr32(ARG(3), 60 << 20); hle_ret(0); }
static void c_GetDeviceIdentifier(void) { u32 p = ARG(1); memset(M + p, 0, 1064); gstrcpy_out(p, "arcturus.dll"); gstrcpy_out(p + 512, "OpenGL ES"); hle_ret(0); }
static void c_GetMonitorFrequency(void) { wr32(ARG(1), 60); hle_ret(0); }
static void c_GetVBlank(void) { wr32(ARG(1), 1); hle_ret(0); }
static void c_CreateClipper(void) { wr32(ARG(2), D.clip); hle_ret(0); }
static void c_DirectDrawCreate(void) { wr32(ARG(1), D.dd); hle_ret(0); }
static void c_DirectDrawEnumerateA(void) { u32 m = gheap_alloc(128, 1); gstrcpy_out(m, "\xc1\xd6 \xb5\xf0\xbd\xba\xc7\xc3\xb7\xb9\xc0\xcc \xb5\xe5\xb6\xf3\xc0\xcc\xb9\xf6"); gstrcpy_out(m + 64, "display"); u32 a[4] = { 0, m, m + 64, ARG(1) }; guest_call(ARG(0), 4, a); gheap_free(m); hle_ret(0); }

/* ---------------- surfaces ---------------- */
#define SELF int i = sidx(ARG(0)); if (i < 0) { hle_ret(0x88760082u); return; } Surf *s = &D.s[i]
static void s_QI(void) {
    SELF; u32 id = rd32(ARG(1)), r = 0;
    switch (id) { case 0x6c14db81: case 0x57805885: case 0xda044e00: case 0x0b2b8630: case 0: r = sobj(i); break; case 0x93281502: case 0x2cdcd9e0: r = sobj(i) + 16; break; }
    wr32(ARG(2), r); if (r) s->refs++; else emu_log("surface QueryInterface %08x from %s", id, mod_describe(rd32(C.r[ESP]))); hle_ret(r ? 0 : 0x80004002u);
}
static void s_AddRef(void) { SELF; hle_ret(++s->refs); }
static void s_Release(void) { SELF; u32 n = s->refs - 1; rel_surf(i); hle_ret(n); }
static void s_AddAttached(void) { SELF; int z = sidx(ARG(1)); if (z >= 0) { s->zbuf = z; D.s[z].refs++; } hle_ret(0); }
static void s_GetAttached(void) { SELF; u32 c = rd32(ARG(1)); int r = c & 0x20000 ? s->zbuf : c & 4 ? s->back : c & 0x400000 ? -1 : s->back; if (r < 0) { wr32(ARG(2), 0); hle_ret(0x887600ffu); return; } D.s[r].refs++; wr32(ARG(2), sobj(r)); hle_ret(0); }
static void s_Flip(void) {
    extern int gfx_vblank_wait(void); int w = gfx_vblank_wait(); if (w) { host_sleep_us(w > 2000 ? 2000 : w); hle_retry(); return; } gfx_flip(); hle_ret(0);
}
static void s_GetSurfaceDesc(void) { SELF; (void)s; put_desc(i, ARG(1)); hle_ret(0); }
static void s_GetPixelFormat(void) { SELF; put_fmt(ARG(1), &s->f); hle_ret(0); }
static void s_GetCaps(void) { SELF; wr32(ARG(1), s->caps); wr32(ARG(1) + 4, 0); wr32(ARG(1) + 8, 0); wr32(ARG(1) + 12, 0); hle_ret(0); }
/* The game draws the letters of its menus into the locked back buffer, up to a dozen times per frame. Bringing the picture back from
   the graphics chip each time is far too slow, so a lock made by its own wrapper (0x443DC3) reads nothing at first: the letter
   functions are done with the graphics chip, and only the few others that need the pixels cause a real read. */
static struct { int s, lazy, pend, x0, y0, x1, y1; } LK;
static void lk_pend(void) { if (LK.pend) { Surf *s = &D.s[LK.s]; LK.pend = 0; gfx_write_rect((u16 *)(M + s->bits), (int)s->pitch, LK.x0, LK.y0, LK.x1, LK.y1); } }
static void lk_read(Surf *s) { if (!locked_copy) locked_copy = malloc((size_t)GW * GH * 2); gfx_read565((u16 *)(M + s->bits), (int)s->pitch); for (int y = 0; y < GH; y++) memcpy(locked_copy + y * GW, M + s->bits + y * s->pitch, (size_t)GW * 2); }
static void lk_real(void) { if (LK.lazy) { lk_pend(); LK.lazy = 0; lk_read(&D.s[LK.s]); } }
static void fn_enter(u32 a) { push32(C.r[EBP]); C.r[EBP] = C.r[ESP]; int n = a == 0x44A163 || a == 0x44A31C; C.r[ESP] -= n ? rd32(a + 5) : rd8(a + 5); hle_continue(a + (n ? 9 : 6)); }
static const struct { u32 a, font; u16 kind, stride; } HOOK[] = {
    { 0x4480CB, 0x82FB60, 0, 324 }, { 0x4487A6, 0x82FB60, 0, 324 }, { 0x448314, 0x8E9998, 1, 324 }, { 0x4489EF, 0x8E9998, 1, 324 }, { 0x44855D, 0x6AD100, 2, 324 }, { 0x448C38, 0x6AD100, 2, 324 }, { 0x448E81, 0x6A4A00, 3, 270 }, { 0x4490D3, 0x6A4A00, 3, 270 },
    { 0x447F2C, 0, 10, 0 }, { 0x447DBA, 0, 11, 0 }, { 0x449325, 0, 11, 0 }, { 0x44A163, 0, 11, 0 }, { 0x44A31C, 0, 11, 0 } };
#define NHOOK (int)(sizeof HOOK / sizeof *HOOK)
/* pictures kept as runs: 0 skip, 1 alpha + colour, 2 opaque 565, 3 alpha with the last colour */
static int rle_image(u32 self, int x, int y, u32 img, int step) {
    int w = (int)rd32(img + 0x10), h = (int)rd32(img + 0x14); u32 rows = rd32(img + 0x1C); if (step != 1 || rd32(self + 0x194) || w <= 0 || h <= 0 || h > GH) return 0; w = (w + 3) & ~3; if (w > GW || !gok(rows, (u32)h * 4)) return 0;
    static u32 *px; if (!px) px = malloc((size_t)GW * GH * 4); memset(px, 0, (size_t)w * (size_t)h * 4); u32 col = 0;
    for (int r = 0; r < h; r++) { u32 p = rd32(rows + 4 * (u32)r); u32 *o = px + r * w; for (int c = 0; c < w;) {
        if (!gok(p, 3)) return 0; int op = M[p], n = rd16(p + 1), k; p += 3; if (!n) return 0;
        for (k = 0; k < n; k++) { u32 a = 0, v = 0; if (op == 1) { a = M[p]; col = (u32)M[p + 3] | (u32)M[p + 2] << 8 | (u32)M[p + 1] << 16; v = col; p += 4; } else if (op == 3) { a = M[p++]; v = col; } else if (op == 2) { u32 t = rd16(p); p += 2; a = 255; v = (t >> 8 & 0xf8) | (t >> 13) | (t >> 3 & 0xfc) << 8 | (t >> 9 & 3) << 8 | (t & 31) << 19 | (t >> 2 & 7) << 16; } if (c + k < w) o[c + k] = v | a << 24; }
        c += n; } }
    gfx_image(px, w, h, x, y); return 1;
}
static void hook(int i) {
    u32 a = HOOK[i].a;
    if (!LK.lazy) { fn_enter(a); return; }
    if (HOOK[i].kind < 10) {
        lk_pend(); int x = (int)ARG(0), y = (int)ARG(1), k = HOOK[i].kind; u32 g = ARG(2), rgb = (ARG(3) & 255) << 16 | (ARG(4) & 255) << 8 | (ARG(5) & 255); if (g < (k == 3 ? 256u : 8192u))
            gfx_glyph(k, g, M + HOOK[i].font + g * HOOK[i].stride, k == 3 ? (int)rd32(0x6A4800 + g * 4) > 15 ? 15 : (int)rd32(0x6A4800 + g * 4) : 18, x, y, ARG(6) ? (int)rd32(C.r[ECX] + 0x1C) - 0x75 - y : 0, rgb);
        hle_ret(C.r[EAX]); return;
    }
    if (i == 10 && (lk_pend(), rle_image(C.r[ECX], (int)ARG(0), (int)ARG(1), ARG(2), (int)ARG(3)))) { hle_ret(C.r[EAX]); return; }
    if (HOOK[i].kind == 10) { lk_pend(); LK.pend = 1; LK.x0 = (int)ARG(1); LK.y0 = (int)ARG(2); LK.x1 = (int)ARG(3); LK.y1 = (int)ARG(4); } else lk_real();
    fn_enter(a);
}
#define H_(n) static void hook##n(void) { hook(n); }
H_(0) H_(1) H_(2) H_(3) H_(4) H_(5) H_(6) H_(7) H_(8) H_(9) H_(10) H_(11) H_(12)
/* Sprite motion lookup (0x401FA0: motion n of action a) has no bounds check in the game. The emperor's standing sprite has one
   motion per direction, but turning the head asks for number 1 to 4, which read whatever lay behind the block. Use the first instead. */
static void fix_motion(void) {
    static const u8 old[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x8B, 0x48, 0x10 };
    static const u8 now[] = { 0x8B, 0x49, 0x10, 0x8B, 0x54, 0x24, 0x04, 0x8B, 0x04, 0x91, 0x8B, 0x54, 0x24, 0x08, 0x3B, 0x50, 0x04, 0x72, 0x02, 0x33, 0xD2, 0x8B, 0x00, 0x8B, 0x04, 0x90, 0xC2, 0x08, 0x00 };
    if (!memcmp(M + 0x401FA0, old, sizeof old)) memcpy(M + 0x401FA0, now, sizeof now);
}
void ddraw_hooks(void) { fix_motion();
    static const hle_fn f[] = { hook0, hook1, hook2, hook3, hook4, hook5, hook6, hook7, hook8, hook9, hook10, hook11, hook12 };
    for (int i = 0; i < NHOOK; i++) {
        u32 a = HOOK[i].a; char n[16]; snprintf(n, sizeof n, "draw_%x", a); u32 t = hle_thunk_addr(hle_register("arcexe", n, i < 8 ? 7 : i == 10 ? 4 : 5, f[i])); if (M[a] != 0x55 && M[a] != 0xE9) { emu_log("draw hook %x: unexpected code", a); continue; }
        M[a] = 0xE9; wr32(a + 1, t - a - 5);
    }
    memset(&LK, 0, sizeof LK);
}
static void s_Lock(void) {
    SELF; u32 rc = ARG(1), d = ARG(2), fl_ = ARG(3); if (!s->bits) { hle_ret(0x88760091u); return; }
    if (is_target(i)) { memset(&LK, 0, sizeof LK); LK.s = i; if (rd32(C.r[ESP]) == 0x443E1E) LK.lazy = 1; else lk_read(s); }
    s->lockflags = 1 | (fl_ & 0x10 ? 2 : 0); put_desc(i, d); wr32(d + 36, s->bits + (rc ? rd32(rc + 4) * s->pitch + rd32(rc) * s->f.bpp / 8 : 0)); hle_ret(0);
}
static void s_Unlock(void) { SELF; if (is_target(i)) { if (LK.lazy) { lk_pend(); LK.lazy = 0; } else if (!(s->lockflags & 2)) gfx_write565((u16 *)(M + s->bits), locked_copy, (int)s->pitch); } else if (!(s->lockflags & 2)) gfx_tex_dirty(i); s->lockflags = 0; hle_ret(0); }
static void s_SetColorKey(void) { SELF; if (ARG(1) & 8) { if (ARG(2)) { s->ck_on = 1; s->ck_lo = rd32(ARG(2)); s->ck_hi = rd32(ARG(2) + 4); if (s->ck_hi < s->ck_lo) s->ck_hi = s->ck_lo; } else s->ck_on = 0; gfx_tex_dirty(i); gs_dirty = 1; } hle_ret(0); }
static void s_GetColorKey(void) { SELF; if (!s->ck_on) { hle_ret(0x887600d7u); return; } wr32(ARG(2), s->ck_lo); wr32(ARG(2) + 4, s->ck_hi); hle_ret(0); }
static void s_GetClipper(void) { hle_ret(0x887600cdu); }
static void s_GetDC(void) { static int n; if (n++ < 5) emu_log("surface GetDC from %s", mod_describe(rd32(C.r[ESP]))); hle_ret(0x80004001u); }

static void tri_rect(GVert *q, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
    float c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } }; for (int k = 0; k < 6; k++) { q[k].x = c[k][0] ? x1 : x0; q[k].y = c[k][1] ? y1 : y0; q[k].z = 0; q[k].rhw = 1; q[k].diff = 0xffffffffu; q[k].spec = 0; q[k].u = c[k][0] ? u1 : u0; q[k].v = c[k][1] ? v1 : v0; }
}
static void blit(int di, s32 dx0, s32 dy0, s32 dx1, s32 dy1, int si, s32 sx0, s32 sy0, s32 sx1, s32 sy1, int key) {
    Surf *d = &D.s[di], *s = &D.s[si]; if (dx1 <= dx0 || dy1 <= dy0 || sx1 <= sx0 || sy1 <= sy0) return; if (!s->bits || !d->bits) return; key = key && s->ck_on;
    if (is_target(si)) gfx_read565((u16 *)(M + s->bits), (int)s->pitch);
    if (is_target(di)) {
        GState g; memset(&g, 0, sizeof g); g.tex = (u32)si + 1; g.cop = 2; g.carg1 = 2; g.aop = 2; g.aarg1 = 2; g.magf = g.minf = 2; g.addru = g.addrv = 3; g.ckey = (u8)key; g.texalpha = 0; if (is_target(si)) gfx_tex_dirty(si);
        GVert q[6]; tri_rect(q, (float)dx0, (float)dy0, (float)dx1, (float)dy1, (float)sx0 / s->w, (float)sy0 / s->h, (float)sx1 / s->w, (float)sy1 / s->h); gfx_draw(&g, q, 6); return;
    }
    u32 bp = s->f.bpp / 8; if (s->f.bpp != d->f.bpp) { static int n; if (n++ < 5) emu_log("blit %u -> %u bpp", s->f.bpp, d->f.bpp); return; }
    s32 sw = sx1 - sx0, sh = sy1 - sy0, dw = dx1 - dx0, dh = dy1 - dy0;
    for (s32 y = 0; y < dh; y++) { s32 Y = dy0 + y, q = sy0 + (sh == dh ? y : (s32)((s64)y * sh / dh)); if (Y < 0 || Y >= (s32)d->h || q < 0 || q >= (s32)s->h) continue; u8 *o = M + d->bits + (u32)Y * d->pitch, *p = M + s->bits + (u32)q * s->pitch;
        if (sw == dw && !key && dx0 >= 0 && dx1 <= (s32)d->w && sx0 >= 0 && sx1 <= (s32)s->w) { memmove(o + dx0 * bp, p + sx0 * bp, (u32)dw * bp); continue; }
        for (s32 x = 0; x < dw; x++) { s32 X = dx0 + x, r = sx0 + (sw == dw ? x : (s32)((s64)x * sw / dw)); if (X < 0 || X >= (s32)d->w || r < 0 || r >= (s32)s->w) continue; if (bp == 2) { u16 v = ((u16 *)p)[r]; if (!key || v < s->ck_lo || v > s->ck_hi) ((u16 *)o)[X] = v; } else ((u32 *)o)[X] = ((u32 *)p)[r]; } }
    gfx_tex_dirty(di);
}
static void rect4(u32 p, Surf *s, s32 *r) { if (p) for (int k = 0; k < 4; k++) r[k] = (s32)rd32(p + 4 * (u32)k); else { r[0] = r[1] = 0; r[2] = (s32)s->w; r[3] = (s32)s->h; } }
static void s_Blt(void) {
    SELF; u32 fl_ = ARG(4), fx = ARG(5); s32 d[4], q[4]; rect4(ARG(1), s, d); hle_ret(0);
    if (fl_ & 0x2000000) { gfx_clear(0, 1, 0, 0, 0, (rd32(fx + 80) & 0xffff) / 65535.0f, d[0], d[1], d[2], d[3]); return; }
    if (fl_ & 0x400) {
        u32 c = rd32(fx + 80); if (is_target(i)) { gfx_clear(1, 0, (c >> 11 & 31) / 31.0f, (c >> 5 & 63) / 63.0f, (c & 31) / 31.0f, 0, d[0], d[1], d[2], d[3]); return; } if (!s->bits) return;
        for (s32 y = d[1] < 0 ? 0 : d[1]; y < d[3] && y < (s32)s->h; y++) for (s32 x = d[0] < 0 ? 0 : d[0]; x < d[2] && x < (s32)s->w; x++) if (s->f.bpp == 16) wr16(s->bits + (u32)y * s->pitch + (u32)x * 2, (u16)c); else wr32(s->bits + (u32)y * s->pitch + (u32)x * 4, c); gfx_tex_dirty(i); return;
    }
    int si = sidx(ARG(2)); if (si < 0) return; rect4(ARG(3), &D.s[si], q); blit(i, d[0], d[1], d[2], d[3], si, q[0], q[1], q[2], q[3], (fl_ & 0x8000) != 0);
}
static void s_BltFast(void) { SELF; (void)s; int si = sidx(ARG(3)); hle_ret(0); if (si < 0) return; s32 q[4], x = (s32)ARG(1), y = (s32)ARG(2); rect4(ARG(4), &D.s[si], q); blit(i, x, y, x + q[2] - q[0], y + q[3] - q[1], si, q[0], q[1], q[2], q[3], ARG(5) & 1); }

/* ---------------- IDirect3DTexture2 ---------------- */
static void t_GetHandle(void) { SELF; (void)s; wr32(ARG(2), (u32)i + 1); hle_ret(0); }
static void t_Load(void) { SELF; int q = sidx(ARG(1)); if (q >= 0) { blit(i, 0, 0, (s32)s->w, (s32)s->h, q, 0, 0, (s32)D.s[q].w, (s32)D.s[q].h, 0); if (D.s[q].ck_on) { s->ck_on = 1; s->ck_lo = D.s[q].ck_lo; s->ck_hi = D.s[q].ck_hi; } } hle_ret(0); }

static void post_load(void) { gs_dirty = 1; gfx_reset(); }
void ddraw_init(void) {
    memset(&D, 0, sizeof D); D.primary = D.target = -1; state_register("d3d", &D, sizeof D); state_on_load(post_load); state_on_load(ddraw_hooks); gs_dirty = 1; D.objs = obj_alloc(MAX_SURF * 32);
    #define Z com_unimpl
    #define K com_ok
    { int a[] = { 3,1,1,2,2,6,4,6,3,3,4,3,3,2,2,2,3,2,2,3,2,2,2,3,1,5,2,1,2,3,3,2,2,6,2,3,2,2,2,3,5,4,2,2,1 };
      hle_fn f[] = { s_QI, s_AddRef, s_Release, s_AddAttached, K, s_Blt, Z, s_BltFast, K, Z, Z, s_Flip, s_GetAttached, K, s_GetCaps, s_GetClipper, s_GetColorKey, s_GetDC, K, Z, Z, s_GetPixelFormat, s_GetSurfaceDesc, Z, K, s_Lock, K, K, K, s_SetColorKey, Z, K, s_Unlock, Z, Z, Z, Z, K, K, Z, Z, Z, Z, Z, K }; D.vt_s4 = hle_vtbl("DDRAW", "IDirectDrawSurface4", 45, a, f); }
    { int a[] = { 3,1,1,3,3,2 }; hle_fn f[] = { s_QI, s_AddRef, s_Release, t_GetHandle, K, t_Load }; D.vt_t2 = hle_vtbl("DDRAW", "IDirect3DTexture2", 6, a, f); }
    { int a[] = { 3,1,1,1,4,5,4,3,5,5,1,3,2,3,2,2,2,2,2,1,3,6,3,4,3,1,1,3 };
      hle_fn f[] = { q_QI, v_AddRef, v_Release, K, c_CreateClipper, Z, c_CreateSurface, Z, c_EnumDisplayModes, Z, K, c_GetCaps, c_GetDisplayMode, Z, Z, c_GetMonitorFrequency, Z, c_GetVBlank, K, K, K, K, K, c_GetAvailableVidMem, Z, K, K, c_GetDeviceIdentifier }; D.vt_dd = hle_vtbl("DDRAW", "IDirectDraw4", 28, a, f); }
    { int a[] = { 3,1,1,3,3,3,3,3,5,5,4,1 }; hle_fn f[] = { q_QI, v_AddRef, v_Release, e_EnumDevices, Z, Z, e_CreateViewport, e_FindDevice, e_CreateDevice, Z, e_EnumZ, K }; D.vt_d3d = hle_vtbl("DDRAW", "IDirect3D3", 12, a, f); }
    { int a[] = { 3,1,1,3,2,2,2,4,3,1,1,2,2,2,3,2,4,6,2,2,2,3,3,3,3,3,3,3,6,8,2,2,6,8,6,7,6,3,3,4,4,2 };
      hle_fn f[] = { q_QI, v_AddRef, v_Release, v_GetCaps, K, K, K, Z, v_EnumTextureFormats, K, K, v_GetDirect3D, v_SetCurrentViewport, v_GetCurrentViewport, v_SetRenderTarget, v_GetRenderTarget, Z, Z, Z, Z, Z, v_GetRenderState, v_SetRenderState, Z, K, v_SetTransform, v_GetTransform, Z, v_DrawPrimitive, Z, K, K, Z, Z, Z, Z, Z, v_GetTexture, v_SetTexture, v_GetTSS, v_SetTSS, v_ValidateDevice }; D.vt_dev = hle_vtbl("DDRAW", "IDirect3DDevice3", 42, a, f); }
    { int a[] = { 3,1,1,2,2,2,5,3,2,3,2,3,4,2,2,4,2,2,2,3,7 }; hle_fn f[] = { Z, v_AddRef, v_Release, K, Z, K, Z, Z, K, Z, K, Z, p_Clear, K, K, Z, p_GetViewport2, p_SetViewport2, K, Z, p_Clear2 }; D.vt_vp = hle_vtbl("DDRAW", "IDirect3DViewport3", 21, a, f); }
    { int a[] = { 3,1,1,4,2,3,2,3,3 }; hle_fn f[] = { Z, v_AddRef, v_Release, Z, Z, K, Z, K, K }; D.vt_clip = hle_vtbl("DDRAW", "IDirectDrawClipper", 9, a, f); }
    u32 *o[] = { &D.dd, &D.d3d, &D.dev, &D.vp, &D.clip }, v[] = { D.vt_dd, D.vt_d3d, D.vt_dev, D.vt_vp, D.vt_clip }; for (int k = 0; k < 5; k++) { *o[k] = obj_alloc(16); wr32(*o[k], v[k]); }
    hle_register("DDRAW", "DirectDrawCreate", 3, c_DirectDrawCreate); hle_register("DDRAW", "DirectDrawEnumerateA", 2, c_DirectDrawEnumerateA);
}
