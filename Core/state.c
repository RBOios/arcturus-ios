/* save states: CPU + registered HLE structs + all non-zero guest pages (fast LZ) */
#include "emu.h"
#include "state.h"
#include <stdlib.h>
#include <pthread.h>
#ifdef __ANDROID__
#include <sys/mman.h>
#endif

typedef struct { char name[16]; void *ptr; u32 size; } Region;
static Region regions[16]; static int nregions;
static void (*onload[24])(void); static int nonload;
static _Atomic int req;
static int result; static char req_path[1024];
static pthread_mutex_t smx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t submit = PTHREAD_MUTEX_INITIALIZER;

void state_register(const char *name, void *ptr, u32 size) {
    for (int i = 0; i < nregions; i++) if (!strcmp(regions[i].name, name)) { regions[i].ptr = ptr; regions[i].size = size; return; }
    snprintf(regions[nregions].name, 16, "%s", name); regions[nregions].ptr = ptr; regions[nregions].size = size; nregions++;
}
void state_on_load(void (*fn)(void)) { for (int i = 0; i < nonload; i++) if (onload[i] == fn) return; if (nonload < (int)(sizeof onload / sizeof *onload)) onload[nonload++] = fn; else emu_log("state: too many load hooks"); }
int state_pending(void) { return req != 0; }

extern void vtime_set(double vt); extern void frame_snapshot(u32 *pix);
extern int hle_names_size(void); extern void hle_names_save(void *p); extern void hle_names_load(const void *p, int n);

/* tiny LZ: token = literal run / match, 64K window; tuned for speed */
static int lz_pack(const u8 *s, int n, u8 *d) {
    static u16 ht[8192]; memset(ht, 0xff, sizeof ht); u8 *o = d; int i = 0, lit = 0;
    #define FLUSH(e) while (lit < (e)) { int r = (e) - lit; if (r > 127) r = 127; *o++ = (u8)r; memcpy(o, s + lit, r); o += r; lit += r; }
    while (i + 8 <= n) {
        u32 v; memcpy(&v, s + i, 4); u32 h = (v * 2654435761u) >> 19; int c = ht[h]; ht[h] = (u16)i;
        if (c != 0xffff && c < i && !memcmp(s + c, s + i, 4)) {
            int l = 4; while (i + l < n && l < 0x7fff && s[c + l] == s[i + l]) l++;
            FLUSH(i); int dist = i - c;
            *o++ = (u8)(0x80 | (l >> 8)); *o++ = (u8)l; *o++ = (u8)dist; *o++ = (u8)(dist >> 8);
            i += l; lit = i;
        } else i++;
    }
    FLUSH(n); return (int)(o - d);
}
static int lz_unpack(const u8 *s, int n, u8 *d, int cap) {
    const u8 *e = s + n; int o = 0;
    while (s < e) { int c = *s++; if (c < 0x80) { if (o + c > cap || s + c > e) return -1; memcpy(d + o, s, c); s += c; o += c; }
        else { if (s + 3 > e) return -1; int l = (c & 0x7f) << 8 | s[0], dist = s[1] | s[2] << 8; s += 3; if (!dist || dist > o || o + l > cap) return -1; for (int k = 0; k < l; k++, o++) d[o] = d[o - dist]; } }
    return o;
}

#define MAGIC 0x53435241u  /* ARCS */
#define VERSION 1
/* a state holds the game's screen buffers, so it only fits the screen size it was made with (640x480 keeps the old number) */
#define SVER (VERSION + (GW == 640 && GH == 480 ? 0u : (u32)GW << 20 | (u32)GH << 8))
#define CH 32768
extern void winmm_presave(void);
static int do_save(const char *path) {
    winmm_presave();
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.tmp", path); FILE *f = fopen(tmp, "wb"); if (!f) return 0;
    static char iob[1 << 18]; setvbuf(f, iob, _IOFBF, sizeof iob);
    flags_sync();
    u32 hdr[4] = { MAGIC, SVER, (u32)nregions, sizeof(CPU) }; fwrite(hdr, 4, 4, f);
    static u32 pix[640 * 480]; frame_snapshot(pix); fwrite(pix, 4, 640 * 480, f);
    double vt = vtime_msf(); fwrite(&vt, 8, 1, f); fwrite(&C, sizeof C, 1, f);
    u32 ns = (u32)hle_names_size(); void *nb = malloc(ns); if (!nb) { fclose(f); remove(tmp); return 0; } hle_names_save(nb); fwrite(&ns, 4, 1, f); fwrite(nb, 1, ns, f); free(nb);
    for (int i = 0; i < nregions; i++) { fwrite(regions[i].name, 16, 1, f); fwrite(&regions[i].size, 4, 1, f); fwrite(regions[i].ptr, 1, regions[i].size, f); }
    static const u8 zero[4096]; static u8 out[CH * 2];
    for (u32 a = 0x10000; a < MEM_SIZE; a += CH) {
        int nz = 0; for (u32 k = 0; k < CH && !nz; k += 4096) nz = memcmp(M + a + k, zero, 4096) != 0;
        if (!nz) continue;
        int n = lz_pack(M + a, CH, out); u32 h[2] = { a, (u32)n }; if (n >= CH) h[1] = 0x80000000u | CH;
        fwrite(h, 4, 2, f); if (n >= CH) fwrite(M + a, 1, CH, f); else fwrite(out, 1, n, f);
    }
    u32 end[2] = { 0xffffffffu, 0 }; fwrite(end, 4, 2, f);
    int ok = !ferror(f); if (fclose(f)) ok = 0; if (!ok) { remove(tmp); return 0; }
    #ifdef _WIN32
    remove(path);
#endif
    return rename(tmp, path) == 0;           /* POSIX rename replaces the old file in one step: a kill can never leave neither */
}
int emu_state_size(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0; u32 hdr[2]; int r = 0;
    if (fread(hdr, 4, 2, f) == 2 && hdr[0] == MAGIC) { u32 v = hdr[1] - VERSION; r = v == 0 ? 640 << 16 | 480 : (int)((v >> 20) << 16 | (v >> 8 & 0xfff)); }
    fclose(f); return r;
}
/* Omitted ranges in a save are zero. On Android M is a private anonymous
   mapping. Drop the old pages in one operation per gap, without dirtying
   untouched pages by writing zeroes into every 32 KiB chunk. */
static void clear_gap(u32 begin, u32 end) {
#ifdef __ANDROID__
    if (madvise(M + begin, end - begin, MADV_DONTNEED) == 0) return;
#endif
    static const u8 zero[CH];
    for (u32 p = begin; p < end; p += CH)
        if (memcmp(M + p, zero, CH)) memset(M + p, 0, CH);
}
// Saves are written to a new file and renamed, so both passes see the same open file.
static int read_pages(FILE *f, int apply) {
    static u8 in[CH * 2], scratch[CH];
    u32 next = 0x10000;
    for (;;) {
        u32 h[2];
        if (fread(h, sizeof h, 1, f) != 1) return 0;
        int end = h[0] == 0xffffffffu;
        u32 a = end ? MEM_SIZE : h[0];
        if (a < next || (a % CH) || (!end && a > MEM_SIZE - CH)) return 0;
        if (apply && next < a) clear_gap(next, a);
        if (end) return h[1] == 0;
        u8 *dst = apply ? M + a : scratch;
        if (h[1] == (0x80000000u | CH)) {
            if (fread(dst, CH, 1, f) != 1) return 0;
        } else if (!h[1] || h[1] >= CH || fread(in, h[1], 1, f) != 1 ||
                   lz_unpack(in, (int)h[1], dst, CH) != CH) return 0;
        next = a + CH;
    }
}
static int do_load(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0; u32 hdr[4]; int ok = 0; void *tmp[16] = { 0 }; u8 *nb = NULL;
    static char iob[1 << 18]; setvbuf(f, iob, _IOFBF, sizeof iob);
    if (fread(hdr, 4, 4, f) != 4 || hdr[0] != MAGIC || hdr[1] != SVER || hdr[2] != (u32)nregions || hdr[3] != sizeof(CPU)) { emu_log("state: bad header"); goto done; }
    fseek(f, 640 * 480 * 4, SEEK_CUR); double vt; CPU c; u32 ns;
    if (fread(&vt, 8, 1, f) != 1 || fread(&c, sizeof c, 1, f) != 1 || fread(&ns, 4, 1, f) != 1 || ns < 4 || ns > 4 + 64 * MAX_THUNKS) goto done;
    nb = malloc(ns); if (!nb || fread(nb, 1, ns, f) != ns) goto done;
    u32 thunk_count; memcpy(&thunk_count, nb, 4);
    if (thunk_count > MAX_THUNKS || ns != 4 + 64 * thunk_count) goto done;
    for (int i = 0; i < nregions; i++) { char nm[16]; u32 sz; if (fread(nm, 16, 1, f) != 1 || fread(&sz, 4, 1, f) != 1 || strncmp(nm, regions[i].name, sizeof nm) || sz != regions[i].size) { emu_log("state: region mismatch"); goto done; } tmp[i] = malloc(sz); if (!tmp[i] || fread(tmp[i], 1, sz, f) != sz) goto done; }
    // Validate every page before changing the live state. A short or damaged slot must leave play intact.
    long pages = ftell(f);
    if (pages < 0 || !read_pages(f, 0) || fseek(f, pages, SEEK_SET)) {
        emu_log("state: damaged pages, current game kept"); goto done;
    }
    if (!read_pages(f, 1)) { cpu_halt("state read error"); goto done; }
    for (int i = 0; i < nregions; i++) memcpy(regions[i].ptr, tmp[i], regions[i].size);
    hle_names_load(nb, (int)ns);
    { void *jc = C.jit_jc; u64 sp = C.jit_sp; C = c; C.jit_jc = jc; C.jit_sp = sp; C.jit_link = 0; C.stop = 1; }
    vtime_set(vt); jit_flush(); { extern void ir_flush(void); ir_flush(); } for (int i = 0; i < nonload; i++) onload[i](); ok = 1;
done:
    for (int i = 0; i < 16; i++) free(tmp[i]); free(nb); fclose(f); return ok;
}
/* Only a request still in the queue may time out. Once the emulation thread
   claims one, hold smx until the file operation has a definitive result.
   The caller runs on the Android worker thread, never the UI thread. */
static int run_request(int (*save_fn)(const char *), int (*load_fn)(const char *)) {
    pthread_mutex_lock(&smx);
    int r = req;
    if (!r) { pthread_mutex_unlock(&smx); return 0; }
    u64 t = host_ms();
    int ok = (r == 1 ? save_fn : load_fn)(req_path);
    emu_log("state %s %s -> %s (%u ms)", r == 1 ? "save" : "load", req_path,
            ok ? "ok" : "FAIL", (u32)(host_ms() - t));
    result = ok;
    req = 0;
    pthread_mutex_unlock(&smx);
    return r == 2 && ok;
}
int state_service(void) { return run_request(do_save, do_load); }
static int wait_request(int kind, const char *path, u64 queue_ms) {
    if (!path || !*path || strlen(path) >= sizeof(req_path) || (kind != 1 && kind != 2)) return 0;
    if (pthread_mutex_trylock(&submit)) return 0;
    pthread_mutex_lock(&smx);
    strcpy(req_path, path);
    result = 0;
    req = kind;
    pthread_mutex_unlock(&smx);
    cpu_stop = 1;
    u64 t0 = host_ms();
    while (state_pending() && host_ms() - t0 < queue_ms) host_sleep_us(2000);
    pthread_mutex_lock(&smx);
    int ok = result;
    if (req) { req = 0; ok = 0; }
    pthread_mutex_unlock(&smx);
    pthread_mutex_unlock(&submit);
    return ok;
}
int state_blocking(int kind, const char *path) { return wait_request(kind, path, 8000); }
int state_peek_thumb(const char *path, u32 *pix) { FILE *f = fopen(path, "rb"); if (!f) return 0; u32 h[4]; int ok = fread(h, 4, 4, f) == 4 && h[0] == MAGIC && fread(pix, 4, 640 * 480, f) == 640 * 480; fclose(f); return ok; }
