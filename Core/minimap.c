/* Minimap data for the frontend: the field map the party stands on, shrunk from its walk grid (data/<map>.gat in
   data.pak), the places one can enter (the map's compass points and the triggers whose script moves to another map),
   and the party's position. The frontend draws it; this file only reads the game's files and memory.

   Game facts (ArcExe.exe of Arcturus_Win_261208):
     0x6A4758  current frame; the field frame has vtable 0x629D70, +0x64 its screen (0 and 6 = walking the field),
               +0x04 the view (+0x1C camera yaw, degrees), +0x08 the context (+0x30 the player: +4 x, +8 y, +0xC z;
               +0xDC the map name, an MSVC6 std::string: +4 text, +8 length)
     data.pak  table at the offset in its last 9 bytes: { u8 namelen, u8 type, u32 offset, packed, size, name\0 },
               type 1 = file; packed != size means LZSS (flag byte, bit set = u16 back reference: 12 bit distance,
               4 bit length - 2)
     .gat      "GRAT" 1.2, i32 w, h, then w*h cells of 20 bytes (4 heights, u32 type: 0 walk, 3 water, else wall);
               row 0 is the south edge, a cell is 5 world units, world (0, 0) is the middle of the grid
     .rsw      trigger areas keep their name (80 bytes, CP949) and 184 bytes after it the centre x, y, z (floats)
     .scr      text, CP949: "addcompasspoint <name> <x> <z>" and "<trigger>::Enter" blocks */
#include "emu.h"
#include "vfs.h"
#include <pthread.h>
#include <stdlib.h>

#define FRAME_PTR 0x6A4758u
#define VT_FIELD 0x629D70u

typedef struct { char name[64]; u32 off, packed, size; int pak; } PakEnt;
static const char *PAKS[2] = { "data.pak", "data20.pak" };   /* data20.pak adds and replaces files */
static PakEnt *pak; static int npak; static int pak_tried;
static pthread_mutex_t mmx = PTHREAD_MUTEX_INITIALIZER;

static void pak_index1(int which) {
    VFile *v = vfs_open(PAKS[which]); if (!v) { emu_log("minimap: %s missing", PAKS[which]); return; }
    u32 sz = vfs_size(v); u8 t[9];
    if (sz < 16 || vfs_read(v, sz - 9, t, 9) != 9) { vfs_close(v); return; }
    u32 toc = t[0] | t[1] << 8 | t[2] << 16 | (u32)t[3] << 24, cnt = t[4] | t[5] << 8 | t[6] << 16 | (u32)t[7] << 24;
    if (toc >= sz || cnt > 200000) { vfs_close(v); return; }
    u32 n = sz - 9 - toc; u8 *b = malloc(n); if (!b || vfs_read(v, toc, b, n) != n) { free(b); vfs_close(v); return; }
    vfs_close(v);
    PakEnt *np = realloc(pak, (npak + cnt) * sizeof *pak); if (!np) { free(b); return; } pak = np; u32 p = 0;
    for (u32 i = 0; i < cnt && p + 15 <= n; i++) {
        u32 nl = b[p], ty = b[p + 1]; const u8 *m = b + p + 2; p += 14;
        if (p + nl + 1 > n) break;
        if (ty == 1 && nl < 64) {
            PakEnt *e = &pak[npak++]; memset(e, 0, sizeof *e); e->pak = which;
            e->off = m[0] | m[1] << 8 | m[2] << 16 | (u32)m[3] << 24; e->packed = m[4] | m[5] << 8 | m[6] << 16 | (u32)m[7] << 24; e->size = m[8] | m[9] << 8 | m[10] << 16 | (u32)m[11] << 24;
            for (u32 k = 0; k < nl; k++) { char c = (char)b[p + k]; e->name[k] = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? c + 32 : c; }
        }
        p += nl + 1;
    }
    free(b); emu_log("minimap: %s, %d files in all", PAKS[which], npak);
}
static void pak_index(void) { pak_tried = 1; pak_index1(0); pak_index1(1); }
static u8 *pak_load(const char *name, u32 *size) {
    if (!pak_tried) pak_index();
    PakEnt *e = NULL; for (int i = npak - 1; i >= 0 && !e; i--) if (!strcmp(pak[i].name, name)) e = &pak[i];     /* the later pak wins */
    if (!e || e->size > (64u << 20) || e->packed > (64u << 20)) return NULL;
    VFile *v = vfs_open(PAKS[e->pak]); if (!v) return NULL;
    u8 *raw = malloc(e->packed + 2), *out = NULL;
    if (raw && vfs_read(v, e->off, raw, e->packed) == e->packed) {
        if (e->packed == e->size) { out = raw; raw = NULL; }
        else {
            out = malloc(e->size + 1); u32 i = 0, o = 0;
            while (out && i < e->packed && o < e->size) {
                u8 fl = raw[i++];
                for (int bit = 0; bit < 8 && i < e->packed && o < e->size; bit++) {
                    if (!(fl >> bit & 1)) { out[o++] = raw[i++]; continue; }
                    if (i + 1 >= e->packed) { i = e->packed; break; }
                    u32 vv = raw[i] | raw[i + 1] << 8, dist = vv & 0xfff, len = (vv >> 12) + 2; i += 2;
                    for (u32 k = 0; k < len && o < e->size; k++, o++) out[o] = dist && dist <= o ? out[o - dist] : 0;
                }
            }
        }
    }
    free(raw); vfs_close(v);
    if (out) *size = e->size;
    return out;
}

u8 *mm_pak_load(const char *name, u32 *size) { return pak_load(name, size); }      /* called under mmx */
int mm_pak_list(const char *suffix, char names[][64], int max) {
    if (!pak_tried) pak_index();
    int n = 0, sl = (int)strlen(suffix);
    for (int i = 0; i < npak && n < max; i++) {
        int l = (int)strlen(pak[i].name); if (l <= sl || strcmp(pak[i].name + l - sl, suffix)) continue;
        int dup = 0; for (int j = 0; j < n && !dup; j++) dup = !strcmp(names[j], pak[i].name);
        if (!dup) snprintf(names[n++], 64, "%s", pak[i].name);
    }
    return n;
}
/* a trigger or object of a world file by name: its centre */
int mm_rsw_pos(const u8 *rw, u32 rn, const char *name, int len, float *x, float *z) {
    for (u32 i = 1; i + len + 1 + 196 <= rn; i++)
        if (rw[i - 1] == 0 && !memcmp(rw + i, name, len) && rw[i + len] == 0) {
            memcpy(x, rw + i + 184, 4); memcpy(z, rw + i + 192, 4);
            if (*x == *x && *z == *z && *x > -5000 && *x < 5000 && *z > -5000 && *z < 5000) return 1;
        }
    return 0;
}
u32 quest_read_vars(void);
int quest_find(const char *cur, const u8 *rw, u32 rn, float px, float pz, float *qx, float *qz, char *name, int nn);
static u8 *cur_rw; static u32 cur_rn; static u32 vars_hash; static int quest_for = -1;

/* ---- current map ---- */
typedef struct { int kind; float x, z; char name[48]; } Mark;     /* kind 1 = a named place (compass point), 3 = a door or passage */
static char cur_map[64];
static int gw_, gh_, serial; static u8 *cell; static float *hgt;   /* cell: 0 walk, 1 wall, 2 water */
static u8 *seen;                                                    /* flood fill from the party: the part one can walk to */
static Mark marks[96]; static int nmarks;

static int read_str(u32 a, char *out, int n) {
    if (!gok(a, 16)) return 0;
    u32 p = rd32(a + 4), len = rd32(a + 8);
    if (len == 0 || len >= (u32)n || !gok(p, len)) return 0;
    memcpy(out, M + p, len); out[len] = 0; return 1;
}
/* walking freely: field screen 0 (6 is a scripted scene), control on, no talk box, no window */
static int field_free(const u32 *k) { return k[0] && !k[1] && !k[2] && !k[3]; }
/* the party on the field: returns 1 and fills map name and position */
static int field_state(char *map, int n, float *x, float *z, float *yaw) {
    if (!M) return 0;   /* guest memory is allocated by emu_init; the UI polls before the game starts */
    u32 f = rd32(FRAME_PTR);
    extern volatile u32 game_loop;
    if (game_loop != 0x49ACE4) return 0;              /* the quit box and the like run loops of their own over the field */
    if (!gok(f, 0x100) || rd32(f) != VT_FIELD) return 0;
    u32 st = rd32(f + 0x64); if (st != 0 && st != 6) return 0;
    {   /* the party can be walked only outside talk, scripted scenes and windows */
        u32 k[5] = { rd32(f + 0x968), rd32(f + 0x910), rd32(f + 0x934), rd32(f + 0xB54), rd32(f + 0x520) };
        if (st != 0 || !field_free(k)) return 0;
    }
    u32 ctx = rd32(f + 8), view = rd32(f + 4);
    if (!gok(ctx, 0x100)) return 0;
    if (!read_str(ctx + 0xDC, map, n) || !strcasecmp(map, "scenarioselect")) return 0;
    u32 pl = rd32(ctx + 0x30); if (!gok(pl, 0x10)) return 0;
    memcpy(x, M + pl + 4, 4); memcpy(z, M + pl + 12, 4);
    *yaw = 0; if (gok(view, 0x40)) memcpy(yaw, M + view + 0x1C, 4);
    return *x == *x && *z == *z && *x > -1e5f && *x < 1e5f && *z > -1e5f && *z < 1e5f;
}
static int near_mark(float x, float z) { for (int i = 0; i < nmarks; i++) { float dx = marks[i].x - x, dz = marks[i].z - z; if (dx * dx + dz * dz < 45 * 45) return 1; } return 0; }
static void add_mark(int kind, float x, float z, const char *name, int len) {
    if (nmarks >= (int)(sizeof marks / sizeof *marks)) return;
    Mark *m = &marks[nmarks++]; m->kind = kind; m->x = x; m->z = z;
    if (len >= (int)sizeof m->name) len = sizeof m->name - 1; memcpy(m->name, name, len); m->name[len] = 0;
}
static int starts(const char *s, const char *w) { size_t n = strlen(w); return !strncasecmp(s, w, n) && (s[n] == ' ' || s[n] == '\t'); }

static void load_map(const char *name) {
    snprintf(cur_map, sizeof cur_map, "%s", name); serial++;
    free(cur_rw); cur_rw = NULL; cur_rn = 0;
    free(cell); free(hgt); free(seen); cell = NULL; hgt = NULL; seen = NULL; gw_ = gh_ = 0; nmarks = 0;
    char base[80], path[96]; snprintf(base, sizeof base, "%s", name);
    for (char *c = base; *c; c++) { if (*c == '\\') *c = '/'; else if (*c >= 'A' && *c <= 'Z') *c += 32; }
    char *dot = strrchr(base, '.'); if (dot && !strchr(dot, '/')) *dot = 0;
    const char *b = !strncmp(base, "data/", 5) ? base + 5 : base;
    u32 n, rn = 0;
    /* the world file names the ground and walk grid it uses (several maps share one): 40 byte names after "GRSW" 1.x */
    snprintf(path, sizeof path, "data/%s.rsw", b);
    u8 *rw = pak_load(path, &rn);
    char gat[48]; snprintf(gat, sizeof gat, "%s.gat", b);
    if (rw && rn > 126 && !memcmp(rw, "GRSW", 4)) { char t[41]; memcpy(t, rw + 86, 40); t[40] = 0; if (strstr(t, ".gat")) { snprintf(gat, sizeof gat, "%s", t); for (char *c = gat; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32; } }
    snprintf(path, sizeof path, "data/%s", gat);
    u8 *g = pak_load(path, &n);
    if (g && n >= 14 && !memcmp(g, "GRAT", 4)) {
        int w, h; memcpy(&w, g + 6, 4); memcpy(&h, g + 10, 4);
        if (w > 0 && h > 0 && w <= 1024 && h <= 1024 && n >= 14 + (u32)w * h * 20) {
            gw_ = w; gh_ = h; cell = malloc((size_t)w * h); hgt = malloc((size_t)w * h * 4); seen = calloc((size_t)w * h, 1);
            for (int i = 0; i < w * h; i++) {
                const u8 *p = g + 14 + (size_t)i * 20; u32 t; float hh[4]; memcpy(hh, p, 16); memcpy(&t, p + 16, 4);
                cell[i] = t == 0 ? 0 : t == 3 ? 2 : 1; hgt[i] = (hh[0] + hh[1] + hh[2] + hh[3]) / 4;
            }
        }
    }
    free(g);
    snprintf(path, sizeof path, "data/%s.scr", b);
    u8 *s = pak_load(path, &n);
    if (s) {
        s[n] = 0;
        /* compass points first: they carry the names the game shows */
        for (char *l = (char *)s; l && *l; ) {
            char *e = strchr(l, '\n'); if (e) *e = 0;
            while (*l == ' ' || *l == '\t') l++;
            if (starts(l, "addcompasspoint")) {
                char nm[64]; int x, z; if (sscanf(l + 15, "%63s %d %d", nm, &x, &z) == 3) add_mark(1, (float)x, (float)z, nm, (int)strlen(nm));
            }
            if (e) *e = '\n'; l = e ? e + 1 : NULL;
        }
        /* then the triggers whose script leaves for another map, where no compass point already stands */
        char *sec = NULL; int secl = 0, leaves = 0;
        for (char *l = (char *)s; ; ) {
            char *e = l ? strchr(l, '\n') : NULL; if (e) *e = 0;
            char *t = l; while (t && (*t == ' ' || *t == '\t')) t++;
            char *cc = t ? strstr(t, "::") : NULL;
            if (!l || cc) {
                if (sec && leaves && rw) {
                    for (u32 i = 0; i + secl + 1 + 196 <= rn; i++)
                        if (!memcmp(rw + i, sec, secl) && rw[i + secl] == 0 && (i == 0 || rw[i - 1] == 0)) {
                            float x, z; memcpy(&x, rw + i + 184, 4); memcpy(&z, rw + i + 192, 4);
                            if (x == x && z == z && x > -5000 && x < 5000 && z > -5000 && z < 5000 && !near_mark(x, z)) {
                                int k = secl;    /* "<place>로" / "<place>으로": keep the place */
                                if (k > 4 && !memcmp(sec + k - 4, "\xc0\xb8\xb7\xce", 4)) k -= 4; else if (k > 2 && !memcmp(sec + k - 2, "\xb7\xce", 2)) k -= 2;
                                add_mark(3, x, z, sec, k);     /* a door or passage: marked, not named */
                            }
                            break;
                        }
                }
                sec = NULL; leaves = 0;
                if (cc && !strncasecmp(cc, "::Enter", 7)) { sec = t; secl = (int)(cc - t); }
            } else if (sec && (starts(t, "moveto") || starts(t, "callmap"))) leaves = 1;
            if (!l) break;
            if (e) *e = '\n'; l = e ? e + 1 : NULL;
        }
    }
    free(s); cur_rw = rw; cur_rn = rn; quest_for = -1;
    emu_log("minimap: %s %dx%d, %d places", b, gw_, gh_, nmarks);
}
static void flood(int c0, int r0) {
    int w = gw_, h = gh_; if (c0 < 0 || r0 < 0 || c0 >= w || r0 >= h) return;
    /* the party may stand on an edge cell: start from the nearest walkable one */
    int best = -1, bd = 1 << 30;
    for (int dr = -4; dr <= 4; dr++) for (int dc = -4; dc <= 4; dc++) { int c = c0 + dc, r = r0 + dr; if (c >= 0 && r >= 0 && c < w && r < h && cell[r * w + c] != 1 && dc * dc + dr * dr < bd) { bd = dc * dc + dr * dr; best = r * w + c; } }
    if (best < 0 || seen[best]) return;
    /* rooms of an inside map float in a void whose cells are "walkable" at height 0: standing on a floor that is not
       at 0, keep to such floors */
    int novoid = hgt[best] != 0;
    int *q = malloc(sizeof(int) * (size_t)w * h), qh = 0, qt = 0; if (!q) return;
    q[qt++] = best; seen[best] = 1;
    while (qh < qt) {
        int i = q[qh++], c = i % w, r = i / w;
        int nb[4] = { c > 0 ? i - 1 : -1, c < w - 1 ? i + 1 : -1, r > 0 ? i - w : -1, r < h - 1 ? i + w : -1 };
        for (int k = 0; k < 4; k++) if (nb[k] >= 0 && !seen[nb[k]] && cell[nb[k]] != 1 && !(novoid && hgt[nb[k]] == 0)) { seen[nb[k]] = 1; q[qt++] = nb[k]; }
    }
    free(q); serial++;
}

/* ---- frontend API ---- */
/* out: serial, x, z, yaw. 0 when the party is not walking a field map */
int emu_minimap_state(float *out) {
    char map[64]; float x, z, yaw;
    if (!field_state(map, sizeof map, &x, &z, &yaw)) return 0;
    pthread_mutex_lock(&mmx);
    if (strcmp(map, cur_map)) load_map(map);
    if (gw_ && seen) {
        int c = (int)((x + gw_ * 2.5f) / 5), r = (int)((z + gh_ * 2.5f) / 5);
        if (c >= 0 && r >= 0 && c < gw_ && r < gh_ && !seen[r * gw_ + c]) flood(c, r);
    }
    /* the quest mark: again when the map or the game's variables change */
    u32 vh = quest_read_vars();
    if (vh != vars_hash || quest_for < 0) {
        vars_hash = vh; quest_for = 1;
        int k = 0; for (int i = 0; i < nmarks; i++) if (marks[i].kind != 2) marks[k++] = marks[i]; nmarks = k;
        float qx, qz; char qn[48]; int r = quest_find(cur_map, cur_rw, cur_rn, x, z, &qx, &qz, qn, sizeof qn);
        if (r < 0) quest_for = -1;                    /* the scripts are still being read */
        else if (r) { add_mark(2, qx, qz, qn, (int)strlen(qn)); emu_log("quest: %s %s (%d, %d)", cur_map, qn, (int)qx, (int)qz); }
        else emu_log("quest: %s none", cur_map);
        if (r >= 0) serial++;
    }
    out[0] = (float)serial; out[1] = x; out[2] = z; out[3] = yaw;
    int ok = gw_ > 0;
    pthread_mutex_unlock(&mmx);
    return ok;
}
/* the map picture, top row = north: ARGB, w*h; returns w | h << 16, 0 if none. Call with pix NULL for the size */
int emu_minimap_image(unsigned *pix, int cap) {
    pthread_mutex_lock(&mmx);
    int w = gw_, h = gh_, r = 0;
    if (w && h) {
        r = w | h << 16;
        if (pix && cap >= w * h) {
            float lo = 1e30f, hi = -1e30f;
            for (int i = 0; i < w * h; i++) if (seen[i]) { if (hgt[i] < lo) lo = hgt[i]; if (hgt[i] > hi) hi = hgt[i]; }
            float span = hi > lo ? hi - lo : 1;
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int i = (h - 1 - y) * w + x; u32 c = 0;
                if (seen[i]) {
                    /* the game's heights grow downwards: higher ground is lighter */
                    float t = 1 - (hgt[i] - lo) / span; int k = (int)(t * 60);
                    c = cell[i] == 2 ? 0xE0386EA8u : 0xE0000000u | (u32)(150 + k) << 16 | (u32)(132 + k) << 8 | (u32)(96 + k * 2 / 3);
                } else if (cell[i] == 1) {
                    /* a wall next to the walkable part: the outline */
                    int edge = 0;
                    for (int dy = -1; dy <= 1 && !edge; dy++) for (int dx = -1; dx <= 1; dx++) { int xx = x + dx, yy = (h - 1 - y) + dy; if (xx >= 0 && yy >= 0 && xx < w && yy < h && seen[yy * w + xx]) { edge = 1; break; } }
                    if (edge) c = 0xF0241A10u;
                }
                pix[y * w + x] = c;
            }
        }
    }
    pthread_mutex_unlock(&mmx);
    return r;
}
/* places: lines "kind x z name\n", name in CP949; only those inside the walkable part (or on its rim) */
int emu_minimap_marks(char *out, int cap) {
    pthread_mutex_lock(&mmx);
    int n = 0;
    for (int i = 0; i < nmarks && n < cap - 80; i++) {
        Mark *m = &marks[i];
        n += snprintf(out + n, cap - n, "%d %d %d %s\n", m->kind, (int)m->x, (int)m->z, m->name);
    }
    pthread_mutex_unlock(&mmx);
    return n;
}
void emu_minimap_grid(int *w, int *h) { *w = gw_; *h = gh_; }
