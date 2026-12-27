#include "vfs.h"
#include "inflate.h"
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define fseeko _fseeki64
#define ftello _ftelli64
#else
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#define MKDIR(p) mkdir(p, 0775)
#endif

typedef struct { char *name; char *host; u64 data_off; u32 csize, usize; int method; u32 local_off, crc; } Entry;
static Entry *ents; static int nents, capents;
static char zip_path[1024]; static int zip_mode;
static char root_prefix[512];
volatile int vfs_index_progress = -1;
static pthread_mutex_t vmx = PTHREAD_MUTEX_INITIALIZER;

static void norm(char *s) { for (; *s; s++) { if (*s == '\\') *s = '/'; else if (*s >= 'A' && *s <= 'Z') *s += 32; } }

static void add_entry(const char *name, const char *host, u32 cs, u32 us, int method, u32 loff, u32 crc) {
    if (nents == capents) { capents = capents ? capents * 2 : 512; ents = realloc(ents, capents * sizeof(Entry)); }
    Entry *e = &ents[nents++]; memset(e, 0, sizeof *e);
    e->name = strdup(name); norm(e->name);
    e->host = host ? strdup(host) : NULL;
    e->csize = cs; e->usize = us; e->method = method; e->local_off = loff; e->crc = crc;
}
static Entry *find_entry(const char *n) { for (int i = 0; i < nents; i++) if (!strcmp(ents[i].name, n)) return &ents[i]; return NULL; }

static void scan_dir(const char *host, const char *rel, int depth) {
    if (depth > 5) return;
    DIR *d = opendir(host); if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !strcmp(de->d_name, "arctport")) continue;
        char hp[1024], rp[1024];
        snprintf(hp, sizeof hp, "%s/%s", host, de->d_name);
        snprintf(rp, sizeof rp, "%s%s%s", rel, *rel ? "/" : "", de->d_name);
        struct stat st; if (stat(hp, &st)) continue;
        if (S_ISDIR(st.st_mode)) scan_dir(hp, rp, depth + 1);
        else add_entry(rp, hp, (u32)st.st_size, (u32)st.st_size, -1, 0, 0);
    }
    closedir(d);
}
static u32 le32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }
static u16 le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }

static int open_zip(const char *path, char *err, int errlen) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "cannot open %s", path); return 0; }
    fseeko(f, 0, SEEK_END); long long fsz = ftello(f);
    int tail = fsz < 65557 ? (int)fsz : 65557;
    u8 *buf = malloc(tail + 1); fseeko(f, fsz - tail, SEEK_SET); tail = (int)fread(buf, 1, tail, f);
    int eocd = -1;
    for (int i = tail - 22; i >= 0; i--) if (le32(buf + i) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) { free(buf); fclose(f); snprintf(err, errlen, "not a zip file"); return 0; }
    u32 cdn = le16(buf + eocd + 10), cdsize = le32(buf + eocd + 12), cdoff = le32(buf + eocd + 16);
    free(buf);
    u8 *cd = malloc(cdsize + 1); fseeko(f, cdoff, SEEK_SET);
    if (fread(cd, 1, cdsize, f) != cdsize) { free(cd); fclose(f); snprintf(err, errlen, "zip read error"); return 0; }
    u8 *p = cd;
    for (u32 i = 0; i < cdn && p + 46 <= cd + cdsize && le32(p) == 0x02014b50; i++) {
        int nl = le16(p + 28), xl = le16(p + 30), cl = le16(p + 32);
        char name[512]; int n = nl < 511 ? nl : 511; memcpy(name, p + 46, n); name[n] = 0;
        if (n && name[n - 1] != '/' && name[n - 1] != '\\') add_entry(name, NULL, le32(p + 20), le32(p + 24), le16(p + 10), le32(p + 42), le32(p + 16));
        p += 46 + nl + xl + cl;
    }
    free(cd); fclose(f);
    zip_mode = 1; snprintf(zip_path, sizeof zip_path, "%s", path);
    return 1;
}
static u64 zip_data_off(Entry *e, FILE *f) {
    if (e->data_off) return e->data_off;
    u8 lh[30]; fseeko(f, e->local_off, SEEK_SET);
    if (fread(lh, 1, 30, f) != 30) return 0;
    return e->data_off = (u64)e->local_off + 30 + le16(lh + 26) + le16(lh + 28);
}


const char *const vfs_exe_names[] = { "arcexe.exe", NULL };
int vfs_init(const char *source, char *err, int errlen) {
    for (int i = 0; i < nents; i++) { free(ents[i].name); free(ents[i].host); }
    nents = 0; zip_mode = 0;
    struct stat st;
    if (stat(source, &st)) { snprintf(err, errlen, "path not found: %s", source); return 0; }
    if (S_ISDIR(st.st_mode)) scan_dir(source, "", 0);
    else if (!open_zip(source, err, errlen)) return 0;
    int best = -1; size_t bl = 99999, kl = 0;
    for (int k = 0; vfs_exe_names[k] && best < 0; k++) {
        const char *key = vfs_exe_names[k]; kl = strlen(key);
        for (int i = 0; i < nents; i++) {
            size_t l = strlen(ents[i].name);
            if (l >= kl && !strcmp(ents[i].name + l - kl, key) && (l == kl || ents[i].name[l - kl - 1] == '/') && l < bl) { best = i; bl = l; }
        }
    }
    if (best < 0) { snprintf(err, errlen, "ArcExe.exe not found in %s", source); return 0; }
    snprintf(root_prefix, sizeof root_prefix, "%.*s", (int)(bl - kl), ents[best].name);
    emu_log("vfs: %d entries, root='%s', zip=%d", nents, root_prefix, zip_mode);
    return 1;
}

void vfs_normalize(const char *guest, char *rel, int rellen) {
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s", guest); norm(tmp);
    char *p = tmp;
    if (p[0] && p[1] == ':') p += 2;
    while (*p == '/') p++;
    if (!strncmp(p, "arcturus/", 9)) p += 9; else if (!strcmp(p, "arcturus")) p += 8;
    char out[600]; int on = 0;
    while (*p && on < (int)sizeof out - 1) {
        if (p[0] == '.' && (p[1] == '/' || !p[1]) && (on == 0 || out[on - 1] == '/')) { p += p[1] ? 2 : 1; continue; }
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || !p[2]) && (on == 0 || out[on - 1] == '/')) { if (on > 0) { on--; while (on > 0 && out[on - 1] != '/') on--; } p += p[2] ? 3 : 2; continue; }
        if (p[0] == '/' && (on == 0 || out[on - 1] == '/')) { p++; continue; }
        out[on++] = *p++;
    }
    while (on > 0 && out[on - 1] == '/') on--;
    out[on] = 0;
    snprintf(rel, rellen, "%s", out);
}
static void overlay_path(const char *rel, char *out, int n) { snprintf(out, n, "%s/files/%s", cfg.save_dir, rel); }
static void mkdirs_for(const char *hp) {
    char t[1200]; snprintf(t, sizeof t, "%s", hp);
    for (char *p = t + 1; *p; p++) if (*p == '/') { *p = 0; MKDIR(t); *p = '/'; }
}
/* deleted source files are remembered by an overlay marker */
static void del_marker(const char *rel, char *out, int n) {
    char t[512]; snprintf(t, sizeof t, "%s", rel); for (char *p = t; *p; p++) if (*p == '/') *p = '@';
    snprintf(out, n, "%s/deleted/%s", cfg.save_dir, t);
}
static int is_deleted(const char *rel) { char p[1200]; struct stat st; del_marker(rel, p, sizeof p); return stat(p, &st) == 0; }
/* After a save-folder import, never fall back to pre-existing Save/ files in the original game folder or archive. */
static int save_isolated(void) {
    char p[1200]; struct stat st;
    snprintf(p, sizeof p, "%s/files/save/.isolated", cfg.save_dir);
    return stat(p, &st) == 0;
}
static int is_save_isolated(const char *rel) {
    return (!strcmp(rel, "save") || !strncmp(rel, "save/", 5)) && save_isolated();
}

static Entry *src_entry(const char *rel) {
    if (is_save_isolated(rel)) return NULL;
    char full[1024]; snprintf(full, sizeof full, "%s%s", root_prefix, rel);
    Entry *e = find_entry(full);
    if (e && is_deleted(rel)) return NULL;
    return e;
}


/* Negative cache: the game probes hundreds of missing files per session;
   each miss costs an overlay stat + linear entry scan + directory scan.
   Entries expire after 5s and are dropped when a file is created or
   removed through the VFS, so saves appearing later are never hidden.
   Also used to log each missing path only once. */
#define NEG_BUCKETS 1024
#define NEG_TTL_MS 5000
typedef struct Neg { char *rel; u64 at; int logged; struct Neg *next; } Neg;
static Neg *neg_tab[NEG_BUCKETS];
static pthread_mutex_t neg_mx = PTHREAD_MUTEX_INITIALIZER;
static unsigned neg_hash(const char *s) { unsigned h = 2166136261u; while (*s) h = (h ^ (u8)*s++) * 16777619u; return h & (NEG_BUCKETS - 1); }
static Neg *neg_find(const char *rel, int create) {
    Neg **pp = &neg_tab[neg_hash(rel)];
    for (Neg *n = *pp; n; n = n->next) if (!strcmp(n->rel, rel)) return n;
    if (!create) return NULL;
    Neg *n = calloc(1, sizeof *n); n->rel = strdup(rel); n->next = *pp; *pp = n; return n;
}
static int neg_hit(const char *rel) {
    pthread_mutex_lock(&neg_mx);
    Neg *n = neg_find(rel, 0);
    int hit = n && host_ms() - n->at < NEG_TTL_MS;
    pthread_mutex_unlock(&neg_mx);
    return hit;
}
static void neg_add(const char *rel) {
    pthread_mutex_lock(&neg_mx);
    neg_find(rel, 1)->at = host_ms();
    pthread_mutex_unlock(&neg_mx);
}
static void neg_drop(const char *rel) {
    pthread_mutex_lock(&neg_mx);
    Neg *n = neg_find(rel, 0);
    if (n) n->at = 0;
    pthread_mutex_unlock(&neg_mx);
}
int vfs_notfound_first(const char *rel) {
    pthread_mutex_lock(&neg_mx);
    Neg *n = neg_find(rel, 1);
    int first = !n->logged;
    n->logged = 1;
    pthread_mutex_unlock(&neg_mx);
    return first;
}

extern u8 *route_script(const char *path, u32 *size); extern int lost_picture(const char *path);
/* Do not shadow a newer publisher archive, file on disk, or a deleted override.
   (Android v1.3.29 fallback_script; the negative cache and the read window
   below are iOS performance additions kept around it.) */
static int fallback_path(const char *rel) {
    return !strcmp(rel, "data/tynie_inter_first.scr") || !strcmp(rel, "data/2_answers.scr") || !strcmp(rel, "data/astenn_field01.scr") ||
        !strcmp(rel, "data/2_dome_field04.scr") || !strcmp(rel, "data/2_merhem.scr") || !strcmp(rel, "data/worldmap.txt") ||
        !strcmp(rel, "data/tra_training.ini") || !strcmp(rel, "data/tra_training.scr") || lost_picture(rel);
}
static u8 *fallback_script(const char *rel, u32 *size) {
    if (!fallback_path(rel)) return NULL;
    if (is_deleted(rel)) return NULL;
    for (int n = 21; n <= 99; n++) {
        char path[32]; snprintf(path, sizeof path, "data%d.pak", n);
        if (src_entry(path)) return NULL;
    }
    return route_script(rel, size);
}
int vfs_stat(const char *rel, u32 *size) {
    char hp[1200]; overlay_path(rel, hp, sizeof hp);
    struct stat st;
    if (size) *size = 0;
    if (!stat(hp, &st)) { if (S_ISDIR(st.st_mode)) return 2; if (size) *size = (u32)st.st_size; return 1; }
    if (neg_hit(rel)) return 0;
    Entry *e = src_entry(rel);
    if (e) { if (size) *size = e->usize; return 1; }
    u32 n = 0;
    u8 *script = fallback_script(rel, &n);
    if (script) { free(script); if (size) *size = n; return 1; }
    if (!is_save_isolated(rel)) {
        char full[1024]; snprintf(full, sizeof full, "%s%s%s", root_prefix, rel, *rel ? "/" : "");
        size_t l = strlen(full);
        for (int i = 0; i < nents; i++) if (!strncmp(ents[i].name, full, l)) return 2;
    }
    /* fallback paths are not negative-cached: vfs_open retries the
       fallback, so vfs_stat must not report them missing from the cache */
    if (!fallback_path(rel)) neg_add(rel);
    return 0;
}

/* ---------------- deflated big files: checkpoint index ---------------- */
#define SPAN (1u << 20)
typedef struct Idx { struct Idx *next; u32 crc, usize, csize; int n; const InfCheckpoint *cp; } Idx;       /* cp: mapped index file */
static Idx *idxs;
typedef struct { FILE *f; int n; u64 total, base; } BuildCtx;
static u64 ix_done, ix_total;
static int build_cb(void *ud, const InfCheckpoint *cp, u64 out) { BuildCtx *b = ud; b->n++; vfs_index_progress = (int)((ix_done + out) * 100 / (ix_total ? ix_total : b->total)); return fwrite(cp, sizeof *cp, 1, b->f) == 1 && !emu_exit_req; }
static void idx_path(Entry *e, char *p, int n) { snprintf(p, n, "%s/idx_%08x_%u.bin", cfg.save_dir, e->crc, e->csize); }
static Idx *map_index(Entry *e) {
    char p[1200]; idx_path(e, p, sizeof p); int fd = open(p, O_RDONLY); if (fd < 0) return NULL; struct stat st; u32 h[4]; Idx *x = NULL;
    if (!fstat(fd, &st) && pread(fd, h, 16, 0) == 16 && h[0] == 0x32584449 && h[1] == e->csize && h[2] && (u64)st.st_size == 4096 + (u64)h[2] * sizeof(InfCheckpoint)) {
        u8 *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0); if (m != MAP_FAILED) { x = calloc(1, sizeof *x); x->crc = e->crc; x->usize = e->usize; x->csize = e->csize; x->n = (int)h[2]; x->cp = (const InfCheckpoint *)(m + 4096); x->next = idxs; idxs = x; }
    } close(fd); return x;
}
static Idx *get_index(Entry *e) {
    for (Idx *x = idxs; x; x = x->next) if (x->crc == e->crc && x->usize == e->usize) return x;
    Idx *x = map_index(e); if (x) return x;
    char p[1200], t[1210]; idx_path(e, p, sizeof p); snprintf(t, sizeof t, "%s.tmp", p); FILE *zf = fopen(zip_path, "rb"); if (!zf) return NULL; u64 off = zip_data_off(e, zf); FILE *o = fopen(t, "wb"); if (!o) { fclose(zf); return NULL; }
    u8 head[4096] = { 0 }; fwrite(head, 1, 4096, o); BuildCtx b = { o, 0, e->usize, 0 }; emu_log("vfs: indexing %s", e->name); u64 t0 = host_ms(); if (vfs_index_progress < 0) vfs_index_progress = 0;
    u64 r = inf_scan(fileno(zf), off, off + e->csize, SPAN, build_cb, &b); fclose(zf); if (!ix_total) vfs_index_progress = -1;
    u32 h[4] = { 0x32584449, e->csize, (u32)b.n, 0 }; fseeko(o, 0, SEEK_SET); fwrite(h, 4, 4, o); int ok = !ferror(o) && r == e->usize; if (fclose(o)) ok = 0;
    emu_log("vfs: %s: %d checkpoints, %llu of %u, %u ms%s", e->name, b.n, (unsigned long long)r, e->usize, (u32)(host_ms() - t0), ok ? "" : " FAILED"); if (!ok) { remove(t); return NULL; } rename(t, p); return map_index(e);
}
/* build all missing indexes (first launch); progress in vfs_index_progress */
int vfs_need_index(void) { if (!zip_mode) return 0; int n = 0; for (int i = 0; i < nents; i++) if (ents[i].method == 8 && ents[i].usize > (8u << 20)) { char p[1200]; struct stat st; idx_path(&ents[i], p, sizeof p); if (stat(p, &st)) n++; } return n; }
int vfs_build_indexes(void) {
    if (!zip_mode) return 1; int ok = 1; ix_done = ix_total = 0; for (int i = 0; i < nents; i++) if (ents[i].method == 8 && ents[i].usize > (8u << 20)) { char p[1200]; struct stat st; idx_path(&ents[i], p, sizeof p); if (stat(p, &st)) ix_total += ents[i].usize; }
    if (ix_total) { vfs_index_progress = 0; for (int i = 0; i < nents && ok; i++) if (ents[i].method == 8 && ents[i].usize > (8u << 20)) { char p[1200]; struct stat st; idx_path(&ents[i], p, sizeof p); if (stat(p, &st)) { ok = get_index(&ents[i]) != NULL; ix_done += ents[i].usize; } } ix_total = ix_done = 0; vfs_index_progress = -1; } return ok;
}

/* ---------------- handles ---------------- */
#define NDEC 24
typedef struct { Inflater *z; u32 start, len, cap; u8 *buf; u32 tick; } Dec;   /* one segment between two checkpoints, decoded as far as needed */
struct VFile { FILE *f; u64 off; u32 size; u8 *mem; Entry *e; Idx *x; Dec d[NDEC]; u32 tick;
    u8 *rc; u32 rc_pos, rc_len; };   /* read window: the game reads pak entries in ~44-byte pieces */
#define RC_SIZE 65536
VFile *vfs_open(const char *rel) {
    char hp[1200]; overlay_path(rel, hp, sizeof hp);
    struct stat st; VFile *v = NULL; Entry *e = NULL; int loose = 0;
    pthread_mutex_lock(&vmx);
    if (!stat(hp, &st) && !S_ISDIR(st.st_mode)) {
        loose = 1;
        FILE *f = fopen(hp, "rb");
        if (f) { v = calloc(1, sizeof *v); v->f = f; v->size = (u32)st.st_size; setvbuf(f, NULL, _IONBF, 0); }
        goto out;
    }
    e = src_entry(rel);
    if (!e) goto out;
    FILE *f = fopen(zip_mode ? zip_path : e->host, "rb");
    if (!f) goto out;
    v = calloc(1, sizeof *v); v->f = f; v->size = e->usize; v->e = e;
    setvbuf(f, NULL, _IONBF, 0);
    if (!zip_mode) goto out;
    v->off = zip_data_off(e, f);
    if (e->method == 0) goto out;
    if (e->method != 8) { emu_log("vfs: unsupported zip method %d for %s", e->method, e->name); fclose(f); free(v); v = NULL; goto out; }
    if (e->usize <= (8u << 20)) {
        v->mem = malloc(e->usize + 1);
        Inflater *z = malloc(sizeof *z); inf_open(z, fileno(f), v->off, v->off + e->csize); u32 got = (u32)inf_read(z, v->mem, e->usize); inf_close(z); free(z);
        fclose(v->f); v->f = NULL;
        if (got != e->usize) { emu_log("vfs: inflate error in %s", e->name); free(v->mem); free(v); v = NULL; }
        goto out;
    }
    v->x = get_index(e);
    if (!v->x) { fclose(f); free(v); v = NULL; }
out:
    pthread_mutex_unlock(&vmx);
    if (!v && !e && !loose) {
        u32 n = 0;
        u8 *script = fallback_script(rel, &n);
        if (script) {
            v = calloc(1, sizeof *v);
            if (!v) free(script);
            else { v->mem = script; v->size = n; emu_log("route: corrected %s", rel); }
        }
    }
    return v;
}
void vfs_close(VFile *v) {
    if (!v) return;
    pthread_mutex_lock(&vmx);
    if (v->f) fclose(v->f);
    free(v->mem); free(v->rc); for (int i = 0; i < NDEC; i++) { free(v->d[i].buf); if (v->d[i].z) { inf_close(v->d[i].z); free(v->d[i].z); } }
    free(v);
    pthread_mutex_unlock(&vmx);
}
u32 vfs_size(VFile *v) { return v->size; }

static u32 read_indexed(VFile *v, u32 pos, u8 *dst, u32 n) {
    u32 done = 0;
    while (done < n) {
        u32 p = pos + done; Idx *x = v->x;
        int lo = 0, hi = x->n - 1;
        while (lo < hi) { int m = (lo + hi + 1) / 2; if (x->cp[m].out_pos <= p) lo = m; else hi = m - 1; }
        u32 s0 = (u32)x->cp[lo].out_pos, s1 = lo + 1 < x->n ? (u32)x->cp[lo + 1].out_pos : v->size;
        Dec *d = NULL;
        for (int i = 0; i < NDEC; i++) if (v->d[i].buf && v->d[i].start == s0) d = &v->d[i];
        if (!d) {
            d = &v->d[0]; for (int i = 1; i < NDEC; i++) if (v->d[i].tick < d->tick) d = &v->d[i];
            if (!d->z) d->z = calloc(1, sizeof(Inflater)); inf_close(d->z); d->buf = realloc(d->buf, s1 - s0); d->start = s0; d->cap = s1 - s0; d->len = 0; inf_resume(d->z, fileno(v->f), &x->cp[lo], v->off + v->e->csize);
        }
        { u32 want = p - s0 + (n - done) + 32768; if (want > d->cap) want = d->cap; if (d->len < want) { u32 g = (u32)inf_read(d->z, d->buf + d->len, want - d->len); if (g != want - d->len) { emu_log("vfs: seek decode error at %u", p); d->start = 0xffffffffu; d->len = 0; return done; } d->len = want; if (want == d->cap) inf_close(d->z); } }
        d->tick = ++v->tick;
        u32 k = s1 - p; if (k > n - done) k = n - done;
        memcpy(dst + done, d->buf + (p - s0), k); done += k;
    }
    return done;
}

u32 vfs_read(VFile *v, u32 pos, void *dst, u32 n) {
    if (!v || pos >= v->size) return 0;
    if (n > v->size - pos) n = v->size - pos;
    if (v->mem) { memcpy(dst, v->mem + pos, n); return n; }
    pthread_mutex_lock(&vmx);
    u32 r;
    if (v->x) r = read_indexed(v, pos, dst, n);
    else if (n < RC_SIZE) {
        /* serve small reads from a per-handle window instead of a syscall
           each; the handle is read-only, so the window cannot go stale
           within its lifetime */
        if (!v->rc) { v->rc = malloc(RC_SIZE); v->rc_len = 0; }
        if (pos < v->rc_pos || pos + n > v->rc_pos + v->rc_len) {
            u32 want = v->size - pos; if (want > RC_SIZE) want = RC_SIZE;
            u32 got = 0;
#ifdef _WIN32
            fseeko(v->f, v->off + pos, SEEK_SET); got = (u32)fread(v->rc, 1, want, v->f);
#else
            ssize_t k; while (got < want && (k = pread(fileno(v->f), v->rc + got, want - got, (off_t)(v->off + pos + got))) > 0) got += (u32)k;
#endif
            v->rc_pos = pos; v->rc_len = got;
        }
        r = v->rc_len > pos - v->rc_pos ? v->rc_len - (pos - v->rc_pos) : 0;
        if (r > n) r = n;
        memcpy(dst, v->rc + (pos - v->rc_pos), r);
    }
    else {
#ifdef _WIN32
        fseeko(v->f, v->off + pos, SEEK_SET); r = (u32)fread(dst, 1, n, v->f);
#else
        ssize_t k; r = 0; while (r < n && (k = pread(fileno(v->f), (char *)dst + r, n - r, (off_t)(v->off + pos + r))) > 0) r += (u32)k;
#endif
    }
    pthread_mutex_unlock(&vmx);
    return r;
}

int vfs_load(const char *rel, u8 **data, u32 *size) {
    VFile *v = vfs_open(rel); if (!v) return 0;
    u8 *b = malloc(v->size + 1); u32 n = vfs_read(v, 0, b, v->size); b[n] = 0;
    vfs_close(v); *data = b; *size = n; return 1;
}

/* sequential read of a whole file through a private handle: long decodes do not hold up other readers */
int vfs_stream(const char *rel, int (*sink)(void *, const u8 *, int), void *ud) {
    char hp[1200]; overlay_path(rel, hp, sizeof hp); FILE *f = NULL; u64 off = 0, cs = 0; int method = 0; struct stat st;
    pthread_mutex_lock(&vmx);
    if (!stat(hp, &st) && !S_ISDIR(st.st_mode)) { f = fopen(hp, "rb"); cs = (u64)st.st_size; }
    else { Entry *e = src_entry(rel); if (e && (f = fopen(zip_mode ? zip_path : e->host, "rb"))) { if (zip_mode) { off = zip_data_off(e, f); method = e->method; } cs = e->csize; } }
    pthread_mutex_unlock(&vmx); if (!f) return 0;
    if (method == 8) { Inflater *z = calloc(1, sizeof *z); u8 *b = malloc(65536); int n; inf_open(z, fileno(f), off, off + cs); while ((n = inf_read(z, b, 65536)) > 0 && sink(ud, b, n)); inf_close(z); free(b); free(z); }
    else if (method == 0) {
        u8 *b = malloc(65536); fseeko(f, off, SEEK_SET);
        while (cs) { size_t n = fread(b, 1, cs > 65536 ? 65536 : (size_t)cs, f); if (!n || !sink(ud, b, (int)n)) break; cs -= n; }
        free(b);
    }
    fclose(f); return 1;
}
static int materialize(const char *rel, char *hp, int hl, int trunc) {
    neg_drop(rel);
    overlay_path(rel, hp, hl);
    struct stat st; int have = !stat(hp, &st);
    if (have && !trunc) return 1;
    mkdirs_for(hp);
    u8 *d = NULL; u32 sz = 0; int copy = !trunc && !have && vfs_load(rel, &d, &sz);
    FILE *o = fopen(hp, "wb"); if (!o) { free(d); return 0; }
    if (copy) fwrite(d, 1, sz, o);
    free(d); fclose(o);
    char m[1200]; del_marker(rel, m, sizeof m); remove(m);
    return 1;
}
int vfs_write_at(const char *rel, u32 pos, const u8 *data, u32 n, int trunc) {
    char hp[1200]; if (!materialize(rel, hp, sizeof hp, trunc)) return 0;
    if (!n) return 1;
    FILE *f = fopen(hp, "r+b"); if (!f) return 0;
    fseeko(f, pos, SEEK_SET); int ok = fwrite(data, 1, n, f) == n;
    if (fclose(f)) ok = 0;
    return ok;
}
int vfs_set_size(const char *rel, u32 size) {
    char hp[1200]; if (!materialize(rel, hp, sizeof hp, 0)) return 0;
#ifdef _WIN32
    FILE *f = fopen(hp, "r+b"); if (!f) return 0; int r = _chsize(_fileno(f), (long)size); fclose(f); return r == 0;
#else
    return truncate(hp, size) == 0;
#endif
}
int vfs_remove(const char *rel) {
    char hp[1200]; int t = vfs_stat(rel, NULL); if (t != 1) return 0;
    overlay_path(rel, hp, sizeof hp); remove(hp);
    char full[1024]; snprintf(full, sizeof full, "%s%s", root_prefix, rel);
    if (!is_save_isolated(rel) && find_entry(full)) { char m[1200]; del_marker(rel, m, sizeof m); mkdirs_for(m); FILE *f = fopen(m, "wb"); if (f) fclose(f); }
    neg_drop(rel);
    return 1;
}

static int wild(const char *p, const char *s) {
    if (!*p) return !*s;
    if (!strcmp(p, "*.*")) return 1;
    if (*p == '*') { for (;; s++) { if (wild(p + 1, s)) return 1; if (!*s) return 0; } }
    if (!*s) return 0;
    if (*p == '?' || *p == *s) return wild(p + 1, s + 1);
    return 0;
}
/* enumerate files/dirs matching dir/pattern (overlay + source), index idx */
int vfs_list(const char *pattern, int idx, char *name, int nl, u32 *size, int *isdir) {
    char dir[600]; snprintf(dir, sizeof dir, "%s", pattern);
    char *sl = strrchr(dir, '/'); const char *pat = sl ? sl + 1 : dir; char pt[300]; snprintf(pt, sizeof pt, "%s", pat);
    if (sl) *sl = 0; else dir[0] = 0;
    static char (*seen)[128]; int ns = 0; if (!seen) seen = malloc(512 * 128);
    #define EMIT(nm) do { const char *n_ = (nm); int dup = 0; for (int q = 0; q < ns; q++) if (!strcmp(seen[q], n_)) dup = 1; if (!dup && ns < 512) { snprintf(seen[ns++], 128, "%s", n_); } } while (0)
    char hp[1200]; overlay_path(dir, hp, sizeof hp);
    DIR *d = opendir(hp);
    if (d) { struct dirent *de; while ((de = readdir(d))) { if (de->d_name[0] == '.') continue; char t[300]; snprintf(t, sizeof t, "%s", de->d_name); norm(t); if (wild(pt, t)) EMIT(t); } closedir(d); }
    if (!is_save_isolated(dir)) {
        char full[1024]; snprintf(full, sizeof full, "%s%s%s", root_prefix, dir, *dir ? "/" : ""); size_t l = strlen(full);
        for (int i = 0; i < nents; i++) {
            if (strncmp(ents[i].name, full, l)) continue;
            char t[300]; snprintf(t, sizeof t, "%s", ents[i].name + l); char *s = strchr(t, '/');
            if (s) *s = 0;
            char rel[900]; snprintf(rel, sizeof rel, "%s%s%s", dir, *dir ? "/" : "", t);
            if (!s && is_deleted(rel)) { char op[1200]; struct stat st; overlay_path(rel, op, sizeof op); if (stat(op, &st)) continue; }
            if (wild(pt, t)) EMIT(t);
        }
    }
    if (idx >= ns) return 0;
    snprintf(name, nl, "%s", seen[idx]);
    char rel[900]; snprintf(rel, sizeof rel, "%s%s%s", dir, *dir ? "/" : "", seen[idx]);
    *isdir = vfs_stat(rel, size) == 2;
    return 1;
}
