/* Movies: AVIFIL32 + MSVFW32 (the in-game dat*.avi files) and the DirectShow "multimedia stream" objects (opening movie).
   The video is Indeo 5, decoded with FFmpeg's decoder (core/indeo, LGPL); the sound is plain PCM. */
#include "emu.h"
#include "vfs.h"
#include "state.h"
#include "d3d.h"
#include <stdlib.h>
#include <wchar.h>
#include "indeo/compat/compat.h"
extern const FFCodec ff_indeo5_decoder;

/* ---------------- Indeo decoder ---------------- */
typedef struct { AVCodecContext *c; AVFrame fr; int w, h, have; } Vid;
static void vclose(Vid *v) { if (v->c) { ff_indeo5_decoder.close(v->c); free(v->c->priv_data); free(v->c); } free(v->fr.data[0]); free(v->fr.data[1]); free(v->fr.data[2]); memset(v, 0, sizeof *v); }
static int vopen(Vid *v, int w, int h) {
    vclose(v); AVCodecContext *c = v->c = calloc(1, sizeof *c); c->priv_data = calloc(1, ff_indeo5_decoder.priv_data_size); c->width = v->w = w; c->height = v->h = h; c->codec_id = AV_CODEC_ID_INDEO5; c->max_pixels = 1 << 24;
    if (ff_indeo5_decoder.init(c)) { vclose(v); return 0; }
    int aw = (w + 79) & ~15, ah = (h + 79) & ~15; v->fr.linesize[0] = aw; v->fr.linesize[1] = v->fr.linesize[2] = aw / 4; v->fr.data[0] = calloc(1, (size_t)(aw * ah)); v->fr.data[1] = calloc(1, (size_t)(aw * ah / 16 + 4096)); v->fr.data[2] = calloc(1, (size_t)(aw * ah / 16 + 4096)); return 1;
}

extern unsigned ivi_access_key; void ivi_relock(void);
static void vdecode(Vid *v, u8 *d, u32 n) { if (!v->c || !n) return; AVPacket pk = { d, (int)n }; int got = 0, r = ff_indeo5_decoder.decode(v->c, &v->fr, &got, &pk); ivi_relock(); if (got) v->have = 1; static int ne; if (r < 0 && ne++ < 10) emu_log("movie: decode error %d", r); }
static inline int cl(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
/* YUV 4:1:0 -> RGB565; chroma is interpolated, the result ordered-dithered to hide banding */
static void vrgb565(Vid *v, u8 *dst, int pitch, int flip) {
    static const u8 bay[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } }; int w = v->w, h = v->h, cw = (w + 3) >> 2, ch = (h + 3) >> 2;
    for (int y = 0; y < h; y++) {
        u16 *o = (u16 *)(dst + (flip ? h - 1 - y : y) * pitch); const u8 *Y = v->fr.data[0] + y * v->fr.linesize[0]; int fy = y * 2 - 3; int y0 = fy >> 3, wy = fy & 7, y1 = y0 + 1; if (y0 < 0) y0 = 0; if (y1 >= ch) y1 = ch - 1; if (y0 >= ch) y0 = ch - 1;
        const u8 *U0 = v->fr.data[1] + y0 * v->fr.linesize[1], *U1 = v->fr.data[1] + y1 * v->fr.linesize[1], *V0 = v->fr.data[2] + y0 * v->fr.linesize[2], *V1 = v->fr.data[2] + y1 * v->fr.linesize[2];
        for (int x = 0; x < w; x++) {
            int fx = x * 2 - 3, x0 = fx >> 3, wx = fx & 7, x1 = x0 + 1; if (x0 < 0) x0 = 0; if (x1 >= cw) x1 = cw - 1; if (x0 >= cw) x0 = cw - 1;
            int u = ((U0[x0] * (8 - wx) + U0[x1] * wx) * (8 - wy) + (U1[x0] * (8 - wx) + U1[x1] * wx) * wy + 32 >> 6) - 128, q = ((V0[x0] * (8 - wx) + V0[x1] * wx) * (8 - wy) + (V1[x0] * (8 - wx) + V1[x1] * wx) * wy + 32 >> 6) - 128;
            int c = (Y[x] - 16) * 298 + 128, r = cl((c + 409 * q) >> 8), g = cl((c - 100 * u - 208 * q) >> 8), b = cl((c + 516 * u) >> 8), d = bay[y & 3][x & 3];
            r = r + (d >> 1) > 255 ? 31 : (r + (d >> 1)) >> 3; g = g + (d >> 2) > 255 ? 63 : (g + (d >> 2)) >> 2; b = b + (d >> 1) > 255 ? 31 : (b + (d >> 1)) >> 3; o[x] = (u16)(r << 11 | g << 5 | b);
        }
    }
}

/* ---------------- AVI files ---------------- */
typedef struct { u32 off, len; int key; } Chunk;
typedef struct { VFile *f; char rel[200]; u8 sh[56], sf[64]; u32 sfn; Chunk *v, *a; int nv, na; u32 arate, achn, abits; u8 *buf; u32 cap; } Avi;
static u32 le(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
#define CC(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)
static void avi_close(Avi *a) { vfs_close(a->f); free(a->v); free(a->a); free(a->buf); memset(a, 0, sizeof *a); }
static void add(Chunk **l, int *n, u32 off, u32 len, int key) { if (!(*n & 1023)) *l = realloc(*l, (size_t)(*n + 1024) * sizeof(Chunk)); (*l)[*n].off = off; (*l)[*n].len = len; (*l)[(*n)++].key = key; }
static void parse(Avi *a, u32 p, u32 e, int depth, int *st, u32 *movi, u32 *moviend, int scan) {
    u8 h[12];
    while (p + 8 <= e && vfs_read(a->f, p, h, 12) >= 8) {
        u32 id = le(h), n = le(h + 4), d = p + 8; if (n > e - d) n = e - d;
        if (id == CC('L','I','S','T') || id == CC('R','I','F','F')) {
            u32 t = le(h + 8); if (t == CC('m','o','v','i')) { if (!*movi) { *movi = d; *moviend = d + n; } if (scan) parse(a, d + 4, d + n, depth + 1, st, movi, moviend, 1); }
            else if (depth < 6 && (!scan || t == CC('r','e','c',' ') || t == CC('A','V','I',' '))) parse(a, d + 4, d + n, depth + 1, st, movi, moviend, scan);
        } else if (!scan && id == CC('s','t','r','h')) { u8 s[56] = { 0 }; vfs_read(a->f, d, s, n < 56 ? n : 56); *st = le(s) == CC('v','i','d','s') ? 1 : le(s) == CC('a','u','d','s') ? 2 : 0; if (*st == 1) memcpy(a->sh, s, 56); }
        else if (!scan && id == CC('s','t','r','f')) { u8 s[64] = { 0 }; u32 k = n < 64 ? n : 64; vfs_read(a->f, d, s, k); if (*st == 1) { memcpy(a->sf, s, 64); a->sfn = k; } else if (*st == 2 && s[0] == 1) { a->achn = s[2]; a->arate = le(s + 4); a->abits = s[14]; } }
        else if (!scan && id == CC('i','d','x','1') && *movi) {
            u8 *x = malloc(n); n = vfs_read(a->f, d, x, n); u32 base = 0; if (n >= 16 && le(x + 8) < *movi) base = *movi;
            for (u32 i = 0; i + 16 <= n; i += 16) { u32 t = le(x + i) >> 16, o = base + le(x + i + 8) + 8, l = le(x + i + 12); if (t == ('d' | 'c' << 8) || t == ('d' | 'b' << 8)) add(&a->v, &a->nv, o, l, le(x + i + 4) >> 4 & 1); else if (t == ('w' | 'b' << 8)) add(&a->a, &a->na, o, l, 1); } free(x);
        } else if (scan) { u32 t = id >> 16; if (t == ('d' | 'c' << 8) || t == ('d' | 'b' << 8)) add(&a->v, &a->nv, d, n, a->nv == 0); else if (t == ('w' | 'b' << 8)) add(&a->a, &a->na, d, n, 1); }
        p = d + n + (n & 1);
    }
}
static int avi_open(Avi *a, const char *rel) {
    memset(a, 0, sizeof *a); a->f = vfs_open(rel); if (!a->f) { emu_log("movie %s: not found", rel); return 0; } snprintf(a->rel, sizeof a->rel, "%s", rel); int st = 0; u32 mv = 0, me = 0; parse(a, 0, vfs_size(a->f), 0, &st, &mv, &me, 0);
    if (mv && !a->nv) parse(a, mv + 4, me, 1, &st, &mv, &me, 1);
    emu_log("movie %s: %.4s %ux%u, %d frames, scale %u rate %u, sound %u Hz x%u", rel, a->sh + 4, le(a->sf + 4), le(a->sf + 8), a->nv, le(a->sh + 20), le(a->sh + 24), a->arate, a->achn); return a->nv > 0;
}
static u8 *avi_chunk(Avi *a, const Chunk *c) { if (a->cap < c->len + 64) { a->cap = c->len + 65536; a->buf = realloc(a->buf, a->cap); } u32 n = vfs_read(a->f, c->off, a->buf, c->len); memset(a->buf + n, 0, 64); return a->buf; }
/* bring the decoder from frame "last" to frame f (Indeo frames depend on the ones before) */
static void avi_seek(Avi *a, Vid *v, int *last, int f) {
    if (f >= a->nv) f = a->nv - 1; if (f == *last || f < 0) return; int from = *last + 1; if (f < *last || *last < 0) from = 0; for (int k = f; k > from; k--) if (a->v[k].key) { from = k; break; }
    for (int k = from; k <= f; k++) vdecode(v, avi_chunk(a, &a->v[k]), a->v[k].len); *last = f;
}

/* ---------------- AVIFIL32 / MSVFW32 ---------------- */
#define NAVI 16
typedef struct { int used; char rel[200]; } AS;                  /* stream handle 0x71000 + i * 16 */
typedef struct { int used, w, h, flip; } IC;                      /* codec handle 0x72000 + i * 16 */
typedef struct { AS s[NAVI]; IC c[NAVI]; int r_stream, r_frame; u32 r_buf;   /* last frame that was read */
    struct { int open, run, refs; char rel[200]; u32 obj, stream, sample, surf; double t0; int frame; } mm; u32 vt_mm, vt_ms, vt_ss; } MState;
static MState MS;
static Avi av[NAVI]; static Vid vd[NAVI]; static int vlast[NAVI], vsrc[NAVI];
static int si_(u32 h) { u32 i = (h - 0x71000) / 16; return h >= 0x71000 && i < NAVI && MS.s[i].used ? (int)i : -1; }
static int ci_(u32 h) { u32 i = (h - 0x72000) / 16; return h >= 0x72000 && i < NAVI && MS.c[i].used ? (int)i : -1; }
static Avi *need(int i) { if (!av[i].f) avi_open(&av[i], MS.s[i].rel); return av[i].f ? &av[i] : NULL; }
static void a_Open(void) {
    char rel[260]; extern void guest_rel_path(const char *, char *, int); guest_rel_path(gstr(ARG(1)), rel, sizeof rel); int i; for (i = 0; i < NAVI; i++) if (!MS.s[i].used) break;
    if (i == NAVI || ARG(2) != CC('v','i','d','s')) { hle_ret(0x80044065u); return; } avi_close(&av[i]); if (!avi_open(&av[i], rel)) { hle_ret(0x80044065u); return; }
    MS.s[i].used = 1; snprintf(MS.s[i].rel, sizeof MS.s[i].rel, "%s", rel); for (int k = 0; k < NAVI; k++) if (vsrc[k] == i) vsrc[k] = -1; wr32(ARG(0), 0x71000 + (u32)i * 16); hle_ret(0);
}
static void a_Info(void) { int i = si_(ARG(0)); Avi *a = i < 0 ? NULL : need(i); u32 p = ARG(1), n = ARG(2) < 140 ? ARG(2) : 140; u8 b[140] = { 0 }; if (!a) { hle_ret(0x80044066u); return; } memcpy(b, a->sh, 12); memcpy(b + 20, a->sh + 20, 8); memcpy(b + 28, a->sh + 28, 4); u32 k = (u32)a->nv; memcpy(b + 32, &k, 4); memcpy(b + 40, a->sh + 36, 8); memcpy(b + 60, a->sf + 4, 8); memcpy(M + p, b, n); hle_ret(0); }
static void a_Format(void) { int i = si_(ARG(0)); Avi *a = i < 0 ? NULL : need(i); if (!a) { hle_ret(0x80044066u); return; } if (ARG(2)) { u32 n = rd32(ARG(3)); if (n > a->sfn) n = a->sfn; memcpy(M + ARG(2), a->sf, n); } wr32(ARG(3), a->sfn); hle_ret(0); }
static void a_Length(void) { int i = si_(ARG(0)); Avi *a = i < 0 ? NULL : need(i); hle_ret(a ? (u32)a->nv : 0xffffffffu); }
static void a_Read(void) {
    int i = si_(ARG(0)); u32 f = ARG(1), buf = ARG(3), cb = ARG(4); Avi *a = i < 0 ? NULL : need(i); if (!a || f >= (u32)a->nv) { hle_ret(0x80044066u); return; } Chunk *c = &a->v[f]; u32 n = c->len;
    if (buf) { if (n > cb) { hle_ret(0x80044074u); return; } vfs_read(a->f, c->off, M + buf, n); MS.r_stream = i; MS.r_frame = (int)f; MS.r_buf = buf; } if (ARG(5)) wr32(ARG(5), n); if (ARG(6)) wr32(ARG(6), 1); hle_ret(0);
}
static void a_Release(void) { int i = si_(ARG(0)); if (i >= 0) { avi_close(&av[i]); MS.s[i].used = 0; for (int k = 0; k < NAVI; k++) if (vsrc[k] == i) vsrc[k] = -1; } hle_ret(0); }
static void v_Locate(void) {
    u32 in = ARG(2), cc = rd32(in + 16); cc |= 0x20202020; if (cc != CC('i','v','5','0' | 0x20)) { emu_log("ICLocate %.4s: no codec", M + in + 16); hle_ret(0); return; }
    int i; for (i = 0; i < NAVI; i++) if (!MS.c[i].used) break; if (i == NAVI) { hle_ret(0); return; } IC *c = &MS.c[i]; c->used = 1; c->w = (int)rd32(in + 4); c->h = abs((s32)rd32(in + 8)); vclose(&vd[i]); vsrc[i] = -1; vlast[i] = -1; hle_ret(0x72000 + (u32)i * 16);
}
static void v_Close(void) { int i = ci_(ARG(0)); if (i >= 0) { vclose(&vd[i]); MS.c[i].used = 0; } hle_ret(0); }
static void v_Send(void) { u32 m = ARG(1); if (m == 0x5001 && ARG(3) >= 0x20 && rd32(ARG(2) + 0x1C)) ivi_access_key = rd32(ARG(2) + 0x18); hle_ret(m == 0x400C || m == 0x400E || m == 0x5000 || m == 0x5001 || m == 0x400B ? 0 : 0xffffffffu); }
static void v_Decompress(void) {
    int i = ci_(ARG(0)); u32 data = ARG(3), o = ARG(4), bits = ARG(5); if (i < 0) { hle_ret((u32)-8); return; } IC *c = &MS.c[i]; Vid *v = &vd[i]; if (!v->c) { if (!vopen(v, c->w, c->h)) { hle_ret((u32)-1); return; } vlast[i] = -1; }
    int s = MS.r_buf == data ? MS.r_stream : -1; if (s >= 0 && MS.s[s].used && need(s)) { if (vsrc[i] != s) { vsrc[i] = s; vlast[i] = -1; } avi_seek(&av[s], v, &vlast[i], MS.r_frame); } else vdecode(v, M + data, MEM_SIZE - data > 0x100000 ? 0x100000 : MEM_SIZE - data);
    int pitch = ((int)rd32(o + 4) * 2 + 3) & ~3; if (v->have && gok(bits, (u32)(pitch * c->h))) vrgb565(v, M + bits, pitch, (s32)rd32(o + 8) > 0); hle_ret(0);
}

/* ---------------- opening movie (IAMMultiMediaStream) ---------------- */
static Avi ma; static Vid mv; static int mlast, mach; static u32 aw_chunk;        /* next sound chunk */
#define RING (1 << 18)
static s16 ring[RING * 2]; static volatile u32 rw, rr; static volatile int rplay;   /* sample frames written / read */
void media_mix(float *L, float *R, int n, float vol) { if (!rplay || emu_pause_req) return; float g = vol / 32768.0f; for (int i = 0; i < n && rr < rw; i++, rr++) { L[i] += ring[(rr & (RING - 1)) * 2] * g; R[i] += ring[(rr & (RING - 1)) * 2 + 1] * g; } }
static void mm_close(void) { rplay = 0; avi_close(&ma); vclose(&mv); mlast = -1; aw_chunk = 0; rw = rr = 0; }
static int mm_open(void) { mm_close(); if (!avi_open(&ma, MS.mm.rel) || !vopen(&mv, (int)le(ma.sf + 4), (int)le(ma.sf + 8))) return 0; mlast = -1; return 1; }
static void mm_sound(double ms) {            /* keep about a second of sound ready and in step with the picture */
    extern double emu_speed; if (ma.arate != 44100 || ma.achn != 2 || ma.abits != 16) return; if (emu_speed > 1.01) { rplay = 0; return; }
    if (ms < 0) ms = 0;
    u32 t = (u32)(ms * 44.1), pos = 0; int far = rr > t + 8000 || rr + 8000 < t || !rplay;
    if (far) { rplay = 0; for (aw_chunk = 0; (int)aw_chunk < ma.na && pos + ma.a[aw_chunk].len / 4 <= t; aw_chunk++) pos += ma.a[aw_chunk].len / 4; rw = pos; rr = t; }
    while ((int)aw_chunk < ma.na && rw < t + 44100) { Chunk *c = &ma.a[aw_chunk++]; u8 *d = avi_chunk(&ma, c); u32 n = c->len / 4; for (u32 i = 0; i < n; i++) memcpy(&ring[((rw + i) & (RING - 1)) * 2], d + i * 4, 4); __sync_synchronize(); rw += n; }
    rplay = 1;
}
static void c_CoCreate(void) { emu_log("CoCreateInstance %08x", rd32(ARG(0))); memset(&MS.mm, 0, sizeof MS.mm); if (!MS.vt_mm) { hle_ret(0x80040154u); return; } u32 *o[3] = { &MS.mm.obj, &MS.mm.stream, &MS.mm.sample }, v[3] = { MS.vt_mm, MS.vt_ms, MS.vt_ss }; for (int i = 0; i < 3; i++) { *o[i] = gheap_alloc(16, 1); wr32(*o[i], v[i]); } MS.mm.refs = 1; wr32(ARG(4), MS.mm.obj); hle_ret(0); }
static void m_OpenFile(void) {
    char n[260]; int i = 0; for (; i < 259; i++) { u16 c = rd16(ARG(1) + 2 * (u32)i); if (!c) break; n[i] = (char)c; } n[i] = 0; extern void guest_rel_path(const char *, char *, int); guest_rel_path(n, MS.mm.rel, sizeof MS.mm.rel);
    if (!mm_open()) { hle_ret(0x80070002u); return; } MS.mm.open = 1; MS.mm.frame = -1; hle_ret(0);
}
static void m_GetMediaStream(void) { wr32(ARG(2), MS.mm.stream); hle_ret(0); }
static void m_SetState(void) { MS.mm.run = (int)ARG(1); if (ARG(1)) { MS.mm.t0 = vtime_msf(); } else { rplay = 0; } hle_ret(0); }
static void m_QI(void) { wr32(ARG(2), ARG(0)); hle_ret(0); }
static void m_AddRef(void) { hle_ret((u32)++MS.mm.refs); }
static void m_Release(void) { if (--MS.mm.refs <= 0 && MS.mm.open) { MS.mm.open = 0; mm_close(); } hle_ret((u32)MS.mm.refs); }
static void m_CreateSample(void) { MS.mm.surf = MS.mm.open ? d3d_make_surface((u32)mv.w, (u32)mv.h) : d3d_make_surface(640, 480); wr32(ARG(4), MS.mm.sample); hle_ret(0); }
static void m_GetSurface(void) { wr32(ARG(1), MS.mm.surf); if (ARG(2)) { wr32(ARG(2), 0); wr32(ARG(2) + 4, 0); wr32(ARG(2) + 8, (u32)mv.w); wr32(ARG(2) + 12, (u32)mv.h); } hle_ret(0); }
static void m_Update(void) {
    if (!MS.mm.open || !MS.mm.run) { hle_ret(0x40003); return; } if (!ma.f && !mm_open()) { hle_ret(0x40003); return; }
    double ms = vtime_msf() - MS.mm.t0; if (ms < 0) ms = 0;
    u32 sc = le(ma.sh + 20), rt = le(ma.sh + 24); if (!sc) sc = 1; if (!rt) rt = 30;
    double per = 1000.0 * sc / rt; int f = (int)(ms / per); if (f < 0) f = 0; mm_sound(ms);
    if (f >= ma.nv) { rplay = 0; hle_ret(0x40003); return; } if (f == MS.mm.frame) { extern int det_mode; idle_hint(1); if (!det_mode) host_sleep_us(700); hle_retry(); return; }
    avi_seek(&ma, &mv, &mlast, f); MS.mm.frame = f; u32 b, p, w, h; if (mv.have && d3d_surface_info(MS.mm.surf, &b, &p, &w, &h) && (int)w >= mv.w && (int)h >= mv.h) { vrgb565(&mv, M + b, (int)p, 0); d3d_surface_changed(MS.mm.surf); } hle_ret(0);
}
static void post_load(void) { for (int i = 0; i < NAVI; i++) { avi_close(&av[i]); vclose(&vd[i]); vlast[i] = vsrc[i] = -1; } mm_close(); }
void media_init(void) {
    post_load(); memset(&MS, 0, sizeof MS); state_register("media", &MS, sizeof MS); state_on_load(post_load);
    #define A(n, a, f) hle_register("AVIFIL32", n, a, f)
    A("AVIFileInit", 0, com_ok); A("AVIFileExit", 0, com_ok); A("AVIStreamOpenFromFileA", 6, a_Open); A("AVIStreamInfoA", 3, a_Info); A("AVIStreamReadFormat", 4, a_Format); A("AVIStreamLength", 1, a_Length); A("AVIStreamRead", 7, a_Read); A("AVIStreamRelease", 1, a_Release);
    #define V(n, a, f) hle_register("MSVFW32", n, a, f)
    V("ICLocate", 5, v_Locate); V("ICClose", 1, v_Close); V("ICSendMessage", 4, v_Send); V("ICDecompress", 0, v_Decompress);
    hle_register("ole32", "CoInitialize", 1, com_ok); hle_register("ole32", "CoUninitialize", 0, com_ok); hle_register("ole32", "CoCreateInstance", 5, c_CoCreate);
    #define Z com_unimpl
    #define K com_ok
    { int a[] = { 3,1,1,3,3,3,2,2,2,2,3,2,4,2,2,5,3,4,2 }; hle_fn f[] = { m_QI, m_AddRef, m_Release, Z, m_GetMediaStream, Z, Z, m_SetState, Z, Z, K, Z, K, Z, Z, K, m_OpenFile, Z, Z }; MS.vt_mm = hle_vtbl("AMSTREAM", "IAMMultiMediaStream", 19, a, f); }
    { int a[] = { 3,1,1,2,3,3,3,4,2,5,3,2,2,5,2 }; hle_fn f[] = { m_QI, com_one, com_one, Z, Z, Z, Z, Z, K, Z, K, Z, K, m_CreateSample, Z }; MS.vt_ms = hle_vtbl("AMSTREAM", "IDirectDrawMediaStream", 15, a, f); }
    { int a[] = { 3,1,1,2,4,3,5,3,3,2 }; hle_fn f[] = { m_QI, com_one, com_one, Z, Z, K, m_Update, K, m_GetSurface, K }; MS.vt_ss = hle_vtbl("AMSTREAM", "IDirectDrawStreamSample", 10, a, f); }
}
