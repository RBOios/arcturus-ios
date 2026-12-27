/* Minimap data for the frontend: the field map the party stands on, shrunk from its walk grid (data/<map>.gat in
   data.pak), the places one can enter (the map's compass points and the triggers whose script moves to another map),
   and the party's position. The frontend draws it; this file only reads the game's files and memory.

   Game facts (ArcExe.exe of Arcturus_Win_261208):
     0x6A4758  current frame; the field frame has vtable 0x629D70, +0x64 its screen (0 and 6 = walking the field),
               +0x04 the view (+0x1C camera yaw, degrees), +0x08 the context (+0x30 the player: +4 x, +8 y, +0xC z;
               +0xDC the map name, an MSVC6 std::string: +4 text, +8 length)
     data.pak  table at the offset in its last 9 bytes: { u8 namelen, u8 type, u32 offset, packed, size, name\0 },
               type 1 = LZSS-compressed file (flag byte, bit set = u16 back reference: 12 bit distance,
               4 bit length - 2)
     .gat      "GRAT" 1.2, i32 w, h, then w*h cells of 20 bytes (4 heights, u32 type: 0 walk, 3 water, else wall);
               row 0 is the south edge, a cell is 5 world units, world (0, 0) is the middle of the grid
     .rsw      things are { u32 kind, name (CP949) ... }: a trigger or person (kind 2) has its centre x, y, z (floats) 184
               bytes after the start of the name, a placed model (kind 1: chests, switches) 212 bytes after it
     .scr      text, CP949: "addcompasspoint <name> <x> <z>" and "<trigger>::Enter" blocks */
#include "emu.h"
#include "api.h"
#include "vfs.h"
#include <pthread.h>
#include <stdlib.h>
#include <math.h>

#define FRAME_PTR 0x6A4758u
#define VT_FIELD 0x629D70u

typedef struct { char name[64]; u32 off, packed, size; int pak; } PakEnt;
static const char *PAKS[2] = { "data.pak", "data20.pak" };   /* data20.pak adds and replaces files */
static PakEnt *pak; static int npak; static pthread_once_t pak_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t mmx = PTHREAD_MUTEX_INITIALIZER;

static void pak_index1(int which) {
    VFile *v = vfs_open(PAKS[which]); if (!v) { emu_log("minimap: %s missing", PAKS[which]); return; }
    u32 sz = vfs_size(v); u8 t[9];
    if (sz < 16 || vfs_read(v, sz - 9, t, 9) != 9) { vfs_close(v); return; }
    u32 toc = t[0] | t[1] << 8 | t[2] << 16 | (u32)t[3] << 24, cnt = t[4] | t[5] << 8 | t[6] << 16 | (u32)t[7] << 24;
    if (toc >= sz - 9 || cnt > 200000) { vfs_close(v); return; }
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
static void index_archives(void) { pak_index1(0); pak_index1(1); }
static void pak_index(void) { pthread_once(&pak_once, index_archives); }
static u8 *pak_raw(const char *name, u32 *size) {
    pak_index();
    PakEnt *e = NULL; for (int i = npak - 1; i >= 0 && !e; i--) if (!strcmp(pak[i].name, name)) e = &pak[i];     /* the later pak wins */
    if (!e || e->size > (64u << 20) || e->packed > (64u << 20)) return NULL;
    if (e->size == 0) { u8 *z = calloc(1, 1); if (z) *size = 0; return z; }
    VFile *v = vfs_open(PAKS[e->pak]); if (!v) return NULL;
    u8 *raw = malloc(e->packed + 2), *out = NULL;
    if (raw && vfs_read(v, e->off, raw, e->packed) == e->packed) {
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
        if (o == e->size) out[o] = 0;
        else { free(out); out = NULL; }
    }
    free(raw); vfs_close(v);
    if (out) *size = e->size;
    return out;
}

/* Correct known destination typos and a dead end in release 261208. Match the
   original *entire* script and the command at its expected offset. Keep
   all offsets stable so positions in existing save files remain valid. */
typedef struct {
    const char *path, *old_line, *new_line, *map;
    u32 length, checksum, at;
} ExitFix;
static const ExitFix exits[] = {
    {"data/2_answers.scr", "moveto a2_nswers_inter 20 180", "moveto 2_answers_inter 20 180",
     "data/2_answers_inter.rsw", 18188, 0x999987c6u, 2207},
    {"data/tynie_inter_first.scr", "moveto tynie_first_night 1 1", "moveto tynie_night 1 1",
     "data/tynie_night.rsw", 49367, 0x0734f3ccu, 7672},
    /* Reuse one separator space for the missing n. */
    {"data/tra_training.ini", "load    rsw \ttra_trainig.rsw", "load   rsw \ttra_training.rsw",
     "data/tra_training.rsw", 30, 0x7d5a21b9u, 0},
    /* The city of Estenue, second chapter: the way in shuts itself on opening the map of the region, for after the scene that
       waits inside. Whoever went back to the field from there was never let in to it, and the story stopped. Shut once it has been seen. */
    {"data/astenn_field01.scr", "if (2\xc0\xe5\xbf\xa4\xb7\xf9\xbe\xee\xb5\xe5\xb6\xf3\xc5\xa9\xb8\xae\xb0\xf8\xb7\xab=5)\r\n\tsay \"[\xbf\xa4\xb7\xf9\xbe\xee\xb5\xe5]\"\r\n\tsay", "if 2\xc0\xe5\xbf\xa4\xb7\xf9\xbe\xee\xb5\xe5\xb6\xf3\xc5\xa9\xb8\xae\xb0\xf8\xb7\xab\xbc\xba\xb0\xf8=2\r\nsay \"[\xbf\xa4\xb7\xf9\xbe\xee\xb5\xe5]\"\r\nsay",
     "data/astenn_field01.rsw", 7107, 0x272995c0u, 634},
    /* Second chapter Dome field 04 south exit: registered 2_lachfield03 (whose worldmap coordinate 679,-42 traps the party
       in the outer void of 2_lachry_field01a) instead of 2_domefield02 (matching chapter 1 dome_field04 and 2_dome2). */
    {"data/2_dome_field04.scr", "addworldmappoint 2_lachfield03", "addworldmappoint 2_domefield02",
     "data/2_dome_field04.rsw", 1403, 0xf8b7a37au, 289},
    /* Final chapter Merhem exit: missing the 2_ prefix on 2_merhem_field01_final. Reuse two leading tabs to keep length. */
    {"data/2_merhem.scr", "\taddangle 0\r\n\taddplayerangle 0\r\n\tmoveto merhem_field01_final 194 382", "addangle 0\r\naddplayerangle 0\r\n\tmoveto 2_merhem_field01_final 194 382",
     "data/2_merhem_field01_final.rsw", 11588, 0xe5c44ca8u, 8589}
};
static const ExitFix *exit_for(const char *path) {
    for (unsigned i = 0; i < sizeof exits / sizeof *exits; ++i)
        if (!strcmp(path, exits[i].path)) return &exits[i];
    return NULL;
}
static u32 script_checksum(const u8 *s, u32 n) {
    u32 sum = 2166136261u;
    for (u32 i = 0; i < n; i++) sum = (sum ^ s[i]) * 16777619u;
    return sum;
}
static int has_pak_entry(const char *name) {
    for (int i = 0; i < npak; ++i)
        if (!strcmp(pak[i].name, name)) return 1;
    return 0;
}
static int fix_exit(const ExitFix *rule, u8 *s, u32 n) {
    if (!rule || !s || n != rule->length) return 0;
    size_t old = strlen(rule->old_line), len = strlen(rule->new_line);
    if (len > old || rule->at > n - old || memcmp(s + rule->at, rule->old_line, old)) return 0;
    if (script_checksum(s, n) != rule->checksum) return 0;
    if (!has_pak_entry(rule->map)) return 0;
    memcpy(s + rule->at, rule->new_line, len);
    memset(s + rule->at + len, ' ', old - len);
    return 1;
}
/* Correct out-of-bounds worldmap arrival coordinates (lachfield03 / 2_lachfield03 at 679,-42 trapping the party in
   the black void of [2_]lachry_field01a; merhemfield02-2 / 2_merhemfield02-2 at -3946,352) and final_field04 missing
   the 2_ prefix on 2_merhem_field01_final. All replacements preserve exact byte length and offsets. */
static int fix_worldmap(u8 *s, u32 n) {
    static const struct { u32 at; const char *old_s, *new_s, *map; } WM[] = {
        { 5432,  "merhemfield02-2\t572 593\t\tmerhem_field02\t\t-3946 352",
                 "merhemfield02-2\t572 593\t\tmerhem_field02\t\t -394 352", "data/merhem_field02.rsw" },
        { 6106,  "lachfield03\t\t547 499\t\tlachry_field01a\t\t679 -42",
                 "lachfield03\t\t547 499\t\tlachry_field01a\t\t376 -41", "data/lachry_field01a.rsw" },
        { 11765, "2_merhemfield02-2\t572 593\t\t2_merhem_field02\t\t-3946 352",
                 "2_merhemfield02-2\t572 593\t\t2_merhem_field02\t\t -394 352", "data/2_merhem_field02.rsw" },
        { 12471, "2_lachfield03\t\t547 499\t\t2_lachry_field01a\t\t679 -42",
                 "2_lachfield03\t\t547 499\t\t2_lachry_field01a\t\t376 -41", "data/2_lachry_field01a.rsw" },
        { 14847, "final_field04\t679 581\t\tmerhem_field01_final\t195 395\t\t\t45",
                 "final_field04\t679 581\t2_merhem_field01_final\t195 395\t\t45", "data/2_merhem_field01_final.rsw" },
    };
    if (!s || n != 15327 || script_checksum(s, n) != 0x75b9a65fu) return 0;
    for (unsigned i = 0; i < sizeof WM / sizeof *WM; ++i) {
        size_t ol = strlen(WM[i].old_s), nl = strlen(WM[i].new_s);
        if (ol != nl || WM[i].at > n - ol || memcmp(s + WM[i].at, WM[i].old_s, ol) || !has_pak_entry(WM[i].map)) return 0;
    }
    for (unsigned i = 0; i < sizeof WM / sizeof *WM; ++i)
        memcpy(s + WM[i].at, WM[i].new_s, strlen(WM[i].new_s));
    return 1;
}
/* In 261208 the training room has the exit object, but its matching
   Enter handler is in island2.scr. Keep the original script and all
   existing offsets intact. Only pair the four known archive entries. */
static int matches_resource(const char *path, u32 len, u32 checksum) {
    u32 n = 0;
    u8 *p = pak_raw(path, &n);
    int ok = p && n == len && script_checksum(p, n) == checksum;
    free(p);
    return ok;
}
static int add_training_exit(u8 **script, u32 *size) {
    if (!*script || *size != 248 || script_checksum(*script, *size) != 0x066862a5u) return 0;
    if (!matches_resource("data/tra_training.rsw", 70822, 0xca2ecfe3u) ||
        !matches_resource("data/tra_field02.rsw", 120306, 0xdd7bb081u)) return 0;
    u32 len = 0;
    u8 *handler = pak_raw("data/island2.scr", &len);
    if (!handler || len != 69 || script_checksum(handler, len) != 0x9097c6c5u) {
        free(handler);
        return 0;
    }
    u8 *joined = realloc(*script, *size + len + 1);
    if (!joined) { free(handler); return 0; }
    memcpy(joined + *size, handler, len);
    free(handler);
    *script = joined;
    *size += len;
    joined[*size] = 0;
    emu_log("route: restored training exit");
    return 1;
}
static u8 *pak_load(const char *name, u32 *size) {
    u8 *s = pak_raw(name, size);
    if (s && !strcmp(name, "data/tra_training.scr")) add_training_exit(&s, size);
    else if (s && !strcmp(name, "data/worldmap.txt")) fix_worldmap(s, *size);
    else if (s) fix_exit(exit_for(name), s, *size);
    return s;
}
/* Pictures the game's maps and scripts ask for although none of the archives has them. The game does not check: it takes the size
   from an unset variable or draws with a null texture and stops. They are all there are among the maps and scripts in use:
     red240.bmp, Yuyake.bmp   ground and sky of mind_attack (chapter 3, on the main story)
     maria.bmp                her face beside the words in rag_1-3-2-1 (chapter 1); the other face is in the unused rag-intro
     the .tga                 name plates shown on talking to somebody or entering a place */
enum { NO_PLATE = 1, PLAIN_RED };                                                  /* or the picture of the archives that stands in */
static const struct { const char *path; int kind; const char *other; } LOST[] = {
    { "data/texture/red240.bmp", PLAIN_RED }, { "data/texture/yuyake.bmp", 0, "data/texture/sky_red.bmp" },
    { "data/bmp/maria.bmp", 0, "data/bmp/maria01.bmp" }, { "data/bmp/\xbc\xbe\xc5\xa9\xb6\xf3\xc6\xae.bmp", 0, "data/bmp/senkurad.bmp" },
    { "data/texture/snow.tga", NO_PLATE },
    { "data/texture/\xbc\xb1\xc2\xf8\xc0\xe5.tga", NO_PLATE },
    { "data/texture/\xbe\xc6\xbd\xba\xc5\xd7\xb8\xae\xbe\xc6\xc8\xb2\xc1\xa6" "23\xb3\xe2-\xbf\xde\xc2\xca.tga", NO_PLATE },
    { "data/texture/\xbe\xc6\xbd\xba\xc5\xd7\xb8\xae\xbe\xc6\xc8\xb2\xc1\xa6" "23\xb3\xe2-\xbf\xc0\xb8\xa5\xc2\xca.tga", NO_PLATE },
};
static int lost_index(const char *path) { for (u32 i = 0; i < sizeof LOST / sizeof *LOST; i++) if (!strcmp(LOST[i].path, path)) return (int)i; return -1; }
int lost_picture(const char *path) { return lost_index(path) >= 0; }
static u8 *stand_in(const char *path, u32 *size) {
    int at = lost_index(path), kind = LOST[at].kind; u32 n = 0; u8 *own = pak_raw(path, &n);
    if (own) { free(own); return NULL; }
    if (LOST[at].other) return pak_raw(LOST[at].other, size);
    if (kind == PLAIN_RED) {                                                       /* the colour in the name, also that map's fog */
        enum { SIDE = 32, HEAD = 54, LEN = HEAD + SIDE * SIDE * 3 }; u8 *b = calloc(1, LEN); if (!b) return NULL;
        b[0] = 'B'; b[1] = 'M'; b[2] = LEN & 255; b[3] = LEN >> 8; b[10] = HEAD; b[14] = 40; b[18] = SIDE; b[22] = SIDE; b[26] = 1; b[28] = 24;
        b[34] = (LEN - HEAD) & 255; b[35] = (LEN - HEAD) >> 8; for (int i = HEAD + 2; i < LEN; i += 3) b[i] = 240;
        *size = LEN; return b;
    }
    enum { LEN = 18 + 256 * 64 * 4 }; u8 *b = calloc(1, LEN); if (!b) return NULL;     /* fully transparent, the size of the other plates */
    b[2] = 2; b[13] = 1; b[14] = 64; b[16] = 32; b[17] = 8; *size = LEN; return b;
}
/* Called only for missing loose files, outside the VFS lock. PAK reads
   re-enter the VFS for data.pak and data20.pak, never for another script. */
u8 *route_script(const char *path, u32 *size) {
    const ExitFix *rule = exit_for(path);
    if (size && lost_picture(path)) return stand_in(path, size);
    int is_wm = !strcmp(path, "data/worldmap.txt"), is_tr = !strcmp(path, "data/tra_training.scr");
    if (!size || (!rule && !is_tr && !is_wm)) return NULL;
    u8 *s = pak_raw(path, size);
    if (s && (rule ? fix_exit(rule, s, *size) : is_wm ? fix_worldmap(s, *size) : add_training_exit(&s, size))) return s;
    free(s);
    return NULL;
}
u8 *mm_pak_load(const char *name, u32 *size) { return pak_load(name, size); }      /* called under mmx */
int mm_pak_list(const char *suffix, char names[][64], int max) {
    pak_index();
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
    int other = 0;                /* a match that is neither: used only when there is no better one */
    for (u32 i = 4; i + len + 1 <= rn; i++)
        if (rw[i - 1] == 0 && !memcmp(rw + i, name, len) && rw[i + len] == 0) {
            u32 kind; memcpy(&kind, rw + i - 4, 4); u32 at = i + (kind == 1 ? 212 : 184); float a, b;
            if (at + 12 > rn) continue;      /* the last thing of the file is a short one */
            memcpy(&a, rw + at, 4); memcpy(&b, rw + at + 8, 4);
            if (!(a == a && b == b && a > -5000 && a < 5000 && b > -5000 && b < 5000)) continue;
            if (kind == 1 || kind == 2) { *x = a; *z = b; return 1; }
            if (!other) { *x = a; *z = b; other = 1; }
        }
    return other;
}
u32 quest_read_vars(void);
int quest_journal(const char *cur, char *out, int cap);
int quest_flag(const char *name);
int quest_goal_kind(void); int quest_side(float *x, float *z);
int quest_find(const char *cur, const u8 *rw, u32 rn, float px, float pz, float *qx, float *qz, char *name, int nn);
static u8 *cur_rw; static u32 cur_rn; static u32 vars_hash; static int quest_for = -1;

/* ---- current map ---- */
typedef struct { int kind; float x, z; char name[48]; } Mark;     /* kind 1 = a named place (compass point), 2 the quest's mark (name M main story, T to do first, S other), 3 = a door or
                                                                     passage, 4 stairs, 5 save point, 6 inn, 7 storage, 8 chest (name: the variable set when it is opened) */
static char cur_map[64];
static int gw_, gh_, serial; static u8 *cell; static float *hgt;   /* cell: 0 walk, 1 wall, 2 water */
static u8 *seen;                                                    /* flood fill from the party: the part one can walk to */
static Mark marks[256]; static int nmarks;
static struct { float x, z; } exits_rsw[256]; static int nexits_rsw; /* real RSW exit/warp triggers (never compass-point labels) */

static int read_str(u32 a, char *out, int n) {
    if (!gok(a, 16)) return 0;
    u32 p = rd32(a + 4), len = rd32(a + 8);
    if (len == 0 || len >= (u32)n || !gok(p, len)) return 0;
    memcpy(out, M + p, len); out[len] = 0; return 1;
}
/* walking freely: field screen 0 (6 is a scripted scene), control on, no talk box, no window */
// The game's dialogue panels use the lower part of the field picture.
int emu_story_text(void) {
    extern volatile u32 game_loop;
    if (!M || game_loop != 0x49ACE4) return 0;
    u32 f = rd32(FRAME_PTR);
    if (!gok(f, 0xB58) || rd32(f) != VT_FIELD) return 0;
    u32 mode = rd32(f + 0x64);
    return mode == 6 || (mode == 0 && (rd32(f + 0x910) || rd32(f + 0x934)));
}
static int field_free(const u32 *k) { return k[0] && !k[1] && !k[2] && !k[3]; }
/* the party on the field: returns 1 and fills map name and position */
static int field_state(char *map, int n, float *x, float *z, float *yaw) {
    u32 f = rd32(FRAME_PTR);
    extern volatile u32 game_loop;
    if (game_loop != 0x49ACE4) return 0;              /* the quit box and the like run loops of their own over the field */
    if (!gok(f, 0xB58) || rd32(f) != VT_FIELD) return 0;
    u32 st = rd32(f + 0x64); if (st != 0 && st != 6) return 0;
    {   /* the party can be walked only outside talk, scripted scenes and windows */
        u32 k[4] = { rd32(f + 0x968), rd32(f + 0x910), rd32(f + 0x934), rd32(f + 0xB54) };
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

/* stairs: placed models (kind 1) called 계단, or whose model file is a step */
static void add_stairs(const u8 *rw, u32 rn) {
    for (u32 i = 166; i + 252 <= rn; i++) {
        if (rw[i] != 1 || rw[i + 1] || rw[i + 2] || rw[i + 3] || rw[i + 4] < 0x20) continue;
        char nm[41], f[81]; memcpy(nm, rw + i + 4, 40); nm[40] = 0; memcpy(f, rw + i + 56, 80); f[80] = 0;
        int l = (int)strlen(f); if (l < 5 || l > 79 || strcasecmp(f + l - 4, ".rsm")) continue;
        if (strstr(nm, "\xb0\xe8\xb4\xdc") || strcasestr(f, "step")) { float p[3]; memcpy(p, rw + i + 216, 12); if (p[0] > -5000 && p[0] < 5000 && p[2] > -5000 && p[2] < 5000) add_mark(4, p[0], p[2], "", 0); }
        i += 250;
    }
}
/* save points, inns, storage and chests: told by what the section of a person, a place or a thing does */
static void add_services(const char *s, const u8 *rw, u32 rn) {
    char sec[48] = "", tested[8][48], set[48] = ""; int nt = 0, act = 0, save = 0, inn = 0, box = 0, get = 0;
    for (const char *l = s; ; ) {
        char line[256] = ""; const char *e = l ? strchr(l, '\n') : NULL;
        if (l) { while (*l == ' ' || *l == '\t') l++; int n = e && e >= l ? (int)(e - l) : e ? 0 : (int)strlen(l); if (n > 255) n = 255; memcpy(line, l, n); line[n] = 0; for (char *c = line; *c; c++) if (*c == '\r') *c = 0; }
        char *cc = line[0] == '/' ? NULL : strstr(line, "::");
        if (!l || cc) {
            int k = inn ? 6 : save ? 5 : box ? 7 : act && get && set[0] ? 8 : 0; float x, z;
            if (sec[0] && k && mm_rsw_pos(rw, rn, sec, (int)strlen(sec), &x, &z)) add_mark(k, x, z, k == 8 ? set : "", k == 8 ? (int)strlen(set) : 0);
            if (!l) break;
            *cc = 0; snprintf(sec, sizeof sec, "%s", line); act = !strncasecmp(cc + 2, "Action", 6); set[0] = 0; nt = save = inn = box = get = 0;
        } else if (line[0] && line[0] != '/') {
            if (!strncasecmp(line, "callsave", 8)) save = 1;
            else if (!strncasecmp(line, "callitembox", 11)) box = 1;
            else if (!strncasecmp(line, "choose", 6)) { if (strstr(line, "\xbc\xf7\xb9\xda")) inn = 1; }          /* 숙박 */
            else if (!strncasecmp(line, "getitem", 7) || ((!strncasecmp(line, "set", 3) || !strncasecmp(line, "inc", 3)) && strstr(line, "#"))) get = 1;
            else if (!strncasecmp(line, "if", 2) || !strncasecmp(line, "elseif", 6)) {                        /* the names tested for 0 */
                for (char *q = line; (q = strchr(q, '=')) && nt < 8; q++) {
                    char *r = q + 1; while (*r == ' ') r++; if (*r != '0' || (r[1] >= '0' && r[1] <= '9')) continue;
                    char *z = q; while (z > line && (z[-1] == ' ' || z[-1] == '\t')) z--; char *a = z; while (a > line && !strchr(" \t()&|=<>!", a[-1])) a--;
                    int n = (int)(z - a); if (n > 0 && n < 48) { memcpy(tested[nt], a, n); tested[nt++][n] = 0; }
                }
            } else if (starts(line, "set") && !set[0]) {
                char nm[48]; int v; if (sscanf(line + 3, "%47s %d", nm, &v) == 2 && v == 1) for (int i = 0; i < nt; i++) if (!strcmp(nm, tested[i])) { snprintf(set, sizeof set, "%s", nm); break; }
            }
        }
        l = e ? e + 1 : NULL;
    }
}

static void load_map(const char *name) {
    snprintf(cur_map, sizeof cur_map, "%s", name); serial++;
    free(cur_rw); cur_rw = NULL; cur_rn = 0;
    free(cell); free(hgt); free(seen); cell = NULL; hgt = NULL; seen = NULL; gw_ = gh_ = 0; nmarks = 0; nexits_rsw = 0;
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
            if (!cell || !hgt || !seen) {
                free(cell); free(hgt); free(seen); cell = NULL; hgt = NULL; seen = NULL; gw_ = gh_ = 0;
            }
            for (int i = 0; i < gw_ * gh_; i++) {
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
                    float x, z;
                    if (mm_rsw_pos(rw, rn, sec, secl, &x, &z)) {
                        if (nexits_rsw < (int)(sizeof exits_rsw / sizeof *exits_rsw)) { exits_rsw[nexits_rsw].x = x; exits_rsw[nexits_rsw].z = z; nexits_rsw++; }
                        if ((leaves & 1) && !near_mark(x, z)) {
                            int k = secl;    /* "<place>로" / "<place>으로": keep the place */
                            if (k > 4 && !memcmp(sec + k - 4, "\xc0\xb8\xb7\xce", 4)) k -= 4; else if (k > 2 && !memcmp(sec + k - 2, "\xb7\xce", 2)) k -= 2;
                            add_mark(3, x, z, sec, k);     /* a door or passage: marked, not named */
                        }
                    }
                }
                sec = NULL; leaves = 0;
                if (cc && !strncasecmp(cc, "::Enter", 7)) { sec = t; secl = (int)(cc - t); }
            } else if (sec && (starts(t, "moveto") || starts(t, "callmap"))) leaves = 1;
            else if (sec && starts(t, "warpparty")) leaves |= 2;
            if (!l) break;
            if (e) *e = '\n'; l = e ? e + 1 : NULL;
        }
    }
    if (rw) { add_stairs(rw, rn); if (s) add_services((const char *)s, rw, rn); }
    free(s); cur_rw = rw; cur_rn = rn; quest_for = -1;
    emu_log("minimap: %s %dx%d, %d places", b, gw_, gh_, nmarks);
}
/* the party may stand on an edge cell: start from the nearest walkable one */
static int start_cell(int c0, int r0) {
    int w = gw_, h = gh_; if (c0 < 0 || r0 < 0 || c0 >= w || r0 >= h) return -1;
    int best = -1, bd = 1 << 30;
    /* A few scripted arrivals are five cells from the first walkable tile.
       Preserve the existing anchor whenever the original search succeeds. */
    for (int radius = 4; radius <= 5 && best < 0; ++radius) {
        for (int dr = -radius; dr <= radius; ++dr) {
            for (int dc = -radius; dc <= radius; ++dc) {
                int c = c0 + dc, r = r0 + dr, distance = dc * dc + dr * dr;
                if (c < 0 || r < 0 || c >= w || r >= h || distance >= bd) continue;
                if (cell[r * w + c] == 1) continue;
                bd = distance;
                best = r * w + c;
            }
        }
    }
    return best;
}
/* the height of the void round the rooms of an inside map: what most of the edge of the map is at (50 in some), else 0 */
static float void_height(void) {
    int w = gw_, h = gh_, n = 0, same = 0; float v = 0; if (!strstr(cur_map, "_inter")) return 0;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < w * h; i++) {
        int c = i % w, row = i / w; if (c && row && c != w - 1 && row != h - 1) { i += w - 2 - c; continue; }
        if (pass) same += hgt[i] == v; else if (!n) { v = hgt[i]; n = 1; } else n += hgt[i] == v ? 1 : -1;
    }
    return same > w + h ? v : 0;
}
/* the cells one can walk to from there, all of w * h bytes */
static int fill(int best, u8 *in) {
    int w = gw_, h = gh_;
    /* rooms of an inside map float in a void whose cells are "walkable" at height 0: standing on a floor that is not
       at 0, keep to such floors. Out of doors 0 is as good a height as any (the ground of a harbour town): such ground
       is entered by a low step, and does not take up most of the edge of the map as the void does */
    float v = void_height(); int novoid = hgt[best] != 0, off = v != 0 && hgt[best] != v;
    int *q = malloc(sizeof(int) * (size_t)w * h), qh, qt; if (!q) return 0;
    for (int strict = 0; strict < 2; strict++) {
        int edge = 0; qh = qt = 0;
        memset(in, 0, (size_t)w * h);
        q[qt++] = best; in[best] = 1;
        while (qh < qt) {
            int i = q[qh++], c = i % w, r = i / w;
            if ((hgt[i] == 0 || (off && hgt[i] == v)) && (!c || !r || c == w - 1 || r == h - 1)) edge++;
            int nb[4] = { c > 0 ? i - 1 : -1, c < w - 1 ? i + 1 : -1, r > 0 ? i - w : -1, r < h - 1 ? i + w : -1 };
            for (int k = 0; k < 4; k++) if (nb[k] >= 0 && !in[nb[k]] && cell[nb[k]] != 1 && !(novoid && hgt[nb[k]] == 0 && (strict || fabsf(hgt[i]) > 2.5f)) && !(off && hgt[nb[k]] == v && (strict || fabsf(hgt[i] - v) > 2.5f))) { in[nb[k]] = 1; q[qt++] = nb[k]; }
        }
        if (!(novoid || off) || edge * 3 < 2 * (w + h)) break;      /* the sea beside a town, not the void round a room */
    }
    free(q); return 1;
}
static void flood(int c0, int r0) {
    int best = start_cell(c0, r0); if (best < 0 || seen[best]) return;
    /* The same map file can host many detached interiors. A save restore or
       an in-map transfer can land in another one without calling load_map.
       Only the current component belongs in the map bounds and quest search.
       Wait until we have a valid starting cell and queue (fill clears). */
    if (!fill(best, seen)) return;
    serial++; quest_for = -1;
}
/* the room of this map one comes out in at x, z (to free), and whether a place is in it or beside it */
u8 *mm_room(float x, float z) {
    int best = cell && gw_ ? start_cell((int)((x + gw_ * 2.5f) / 5), (int)((z + gh_ * 2.5f) / 5)) : -1; if (best < 0) return NULL;
    u8 *in = malloc((size_t)gw_ * gh_); if (in && !fill(best, in)) { free(in); in = NULL; } return in;
}
static int near_cell(const u8 *in, float x, float z, int by) {
    int c = (int)((x + gw_ * 2.5f) / 5), r = (int)((z + gh_ * 2.5f) / 5); if (!in) return 0;
    for (int dr = -by; dr <= by; dr++) for (int dc = -by; dc <= by; dc++) { int cc = c + dc, rr = r + dr; if (cc >= 0 && rr >= 0 && cc < gw_ && rr < gh_ && in[rr * gw_ + cc]) return 1; }
    return 0;
}
/* a door in the wall stands up to a few steps off the floor: door = 1 looks further. in = NULL: the room the party is in */
int mm_in_room(const u8 *in, float x, float z, int door) { return near_cell(in ? in : seen, x, z, door ? 6 : 3); }

/* near the part of the map the party can walk to */
int mm_reached(float x, float z) { return near_cell(seen, x, z, 3); }
/* a trigger well above the ground stands on a floor that is part of a model (a deck, a bridge, a stage): the ground below tells
   nothing about whether the party can walk there */
int mm_on_model(const u8 *rw, u32 rn, const char *name, int len) {
    float x, z, y; if (!hgt || !rw || !mm_rsw_pos(rw, rn, name, len, &x, &z)) return 0;
    int c = (int)((x + gw_ * 2.5f) / 5), r = (int)((z + gh_ * 2.5f) / 5); if (c < 0 || r < 0 || c >= gw_ || r >= gh_) return 0;
    for (u32 i = 4; i + len + 1 <= rn; i++)
        if (rw[i - 1] == 0 && !memcmp(rw + i, name, len) && rw[i + len] == 0) {
            u32 kind; memcpy(&kind, rw + i - 4, 4); u32 at = i + (kind == 1 ? 212 : 184); float a, b;
            if (at + 12 > rn) continue;
            memcpy(&a, rw + at, 4); memcpy(&y, rw + at + 4, 4); memcpy(&b, rw + at + 8, 4);
            if (a != x || b != z) continue;
            return y > -5000 && y < hgt[r * gw_ + c] - 15;       /* up is less */
        }
    return 0;
}

/* ---- frontend API ---- */
/* out: serial, x, z, yaw. 0 when the party is not walking a field map */
void emu_capture_field(FieldTag *tag) {
    extern volatile u32 game_loop;
    float x, z, yaw;
    memset(tag, 0, sizeof *tag);
    if (M && game_loop == 0x49ACE4) {
        u32 f = rd32(FRAME_PTR);
        if (gok(f, 0xB58) && rd32(f) == VT_FIELD && rd32(f + 0x64) == 6) {
            u32 ctx = rd32(f + 8);
            char scene[64];
            tag->credits = gok(ctx, 0x100) && read_str(ctx + 0xDC, scene, sizeof scene)
                && !strcasecmp(scene, "staff_roll");
        }
    }
    if (!M || !field_state(tag->name, sizeof tag->name, &x, &z, &yaw)) tag->name[0] = 0;
}

static int field_matches(const FieldTag *tag, const char *map) {
    return !tag || (tag->name[0] && !strcmp(tag->name, map));
}

/* Route queries can run without a display. The Android overlay additionally
   requires the live field to match the frame acquired by its GL thread. */
int emu_minimap_state(float *out) { return emu_minimap_for_frame(out, NULL); }

int emu_minimap_for_frame(float *out, const FieldTag *tag) {
    char map[64]; float x, z, yaw;
    if (!M || !field_state(map, sizeof map, &x, &z, &yaw) || !field_matches(tag, map)) return 0;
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
        else if (r) { add_mark(2, qx, qz, quest_goal_kind() == 1 ? "M" : quest_goal_kind() == 2 ? "T" : "S", 1); emu_log("quest: %s %s (%d, %d)", cur_map, qn, (int)qx, (int)qz); }
        else emu_log("quest: %s none", cur_map);
        if (r >= 0 && quest_side(&qx, &qz)) add_mark(2, qx, qz, "S", 1);
        if (r >= 0) serial++;
    }
    out[0] = (float)serial; out[1] = x; out[2] = z; out[3] = yaw;
    int ok = gw_ > 0;
    pthread_mutex_unlock(&mmx);
    return ok;
}
/* The floors: the heights much of the ground lies at (those within 5 units are one), lowest first; the five largest at most */
static int find_floors(float *out) {
    enum { LIM = 1024 }; static int cnt[2 * LIM + 1]; memset(cnt, 0, sizeof cnt); int total = 0, n = 0;
    for (int i = 0; i < gw_ * gh_; i++) if (seen[i] && cell[i] == 0 && hgt[i] > -LIM && hgt[i] < LIM) { cnt[(int)lrintf(hgt[i]) + LIM]++; total++; }
    int least = total / 50 > 8 ? total / 50 : 8;
    while (n < 5) {
        int best = -1; for (int k = 0; k <= 2 * LIM; k++) if (cnt[k] >= least && (best < 0 || cnt[k] > cnt[best])) best = k;
        if (best < 0) break;
        out[n++] = (float)(best - LIM); for (int k = best - 5; k <= best + 5; k++) if (k >= 0 && k <= 2 * LIM) cnt[k] = 0;
    }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && out[j] > out[j - 1]; j--) { float t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }      /* heights grow downwards */
    return n;
}
static u32 mix(u32 a, u32 b, float t) { u32 r = 0; for (int s = 0; s < 24; s += 8) { float x = (float)(a >> s & 255), y = (float)(b >> s & 255); r |= (u32)(x + (y - x) * t + 0.5f) << s; } return r; }
#define CHARCOAL 0x141B24u
static u32 floor_colour(float h, const float *f, int n) {
    static const u32 PAL[5] = { 0x225D8E, 0x6CD4F0, 0x62CE9E, 0xE2AE3C, 0xEE6543 };       /* lowest to highest */
    if (!n) return PAL[0];
    if (h >= f[0]) { float t = (h - f[0]) / 12 * 0.3f; return mix(PAL[0], CHARCOAL, t > 0.3f ? 0.3f : t); }
    for (int i = 1; i < n; i++) if (h >= f[i]) return mix(PAL[i], PAL[i - 1], (h - f[i]) / (f[i - 1] - f[i]));
    return PAL[n - 1];
}
static int floor_of(float h, const float *f, int n) { int b = 0; for (int i = 1; i < n; i++) if (fabsf(h - f[i]) < fabsf(h - f[b])) b = i; return b; }
/* the map picture, top row = north: ARGB, w*h; returns w | h << 16, 0 if none. Call with pix NULL for the size */
int emu_minimap_image(unsigned *pix, int cap) {
    pthread_mutex_lock(&mmx);
    int w = gw_, h = gh_, r = 0;
    if (w && h) {
        r = w | h << 16;
        if (pix && cap >= w * h) {
            float f[5]; int nf = find_floors(f);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int i = (h - 1 - y) * w + x; u32 c = 0;
                if (seen[i]) {
                    int yy = h - 1 - y, e = x < w - 1 && seen[i + 1] ? i + 1 : i, o = x > 0 && seen[i - 1] ? i - 1 : i, u = yy < h - 1 && seen[i + w] ? i + w : i, d = yy > 0 && seen[i - w] ? i - w : i;
                    if (cell[i] == 2) c = 0xE0386EA8u;
                    else {
                        c = floor_colour(hgt[i], f, nf);
                        /* light from the north west: slopes towards it a little lighter, away from it darker; flat ground as it is */
                        float s = ((hgt[o] - hgt[e]) - (hgt[d] - hgt[u])) / 10 * 0.1f; if (s > 0.08f) s = 0.08f; if (s < -0.08f) s = -0.08f;
                        c = s < 0 ? mix(c, 0, -s) : mix(c, 0xFFFFFF, s);
                        int me = floor_of(hgt[i], f, nf); if (nf > 1 && (floor_of(hgt[e], f, nf) != me || floor_of(hgt[d], f, nf) != me)) c = mix(c, CHARCOAL, 0.32f);
                        c |= 0xE0000000u;
                    }
                } else if (cell[i] == 1) {
                    /* a wall next to the walkable part: the outline */
                    int edge = 0;
                    for (int dy = -1; dy <= 1 && !edge; dy++) for (int dx = -1; dx <= 1; dx++) { int xx = x + dx, yy = (h - 1 - y) + dy; if (xx >= 0 && yy >= 0 && xx < w && yy < h && seen[yy * w + xx]) { edge = 1; break; } }
                    if (edge) c = 0xF0000000u | CHARCOAL;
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
        if (m->kind >= 4) {              /* only in the part one can walk to (an inside map holds many houses), and chests still shut */
            if (!mm_reached(m->x, m->z) || (m->kind == 8 && quest_flag(m->name))) continue;
        }
        n += snprintf(out + n, cap - n, "%d %d %d %s\n", m->kind, (int)m->x, (int)m->z, m->kind >= 4 ? "" : m->name);
    }
    pthread_mutex_unlock(&mmx);
    return n;
}
/* the journal (quest.c): the map and the goal as of now */
int emu_quest_journal(char *out, int cap) {
    float s[4]; if (!emu_minimap_state(s)) return 0;
    pthread_mutex_lock(&mmx);
    /* emu_minimap_state just updated both the variables and the selected route. */
    int n = quest_for < 0 ? snprintf(out, cap, "W\n") : quest_journal(cur_map, out, cap);
    pthread_mutex_unlock(&mmx);
    return n;
}
void emu_minimap_grid(int *w, int *h) { *w = gw_; *h = gh_; }

/* ---- safe-spot rescue ("끼임 탈출") ---- */
static int start_walk_cell(int c0, int r0, int max_rad) {
    int w = gw_, h = gh_;
    if (c0 < 0 || r0 < 0 || c0 >= w || r0 >= h) return -1;
    int best = -1, bd = 1 << 30;
    for (int rad = 0; rad <= max_rad && best < 0; ++rad) {
        for (int dr = -rad; dr <= rad; ++dr) {
            for (int dc = -rad; dc <= rad; ++dc) {
                int c = c0 + dc, r = r0 + dr, d2 = dc * dc + dr * dr;
                if (c < 0 || r < 0 || c >= w || r >= h || d2 >= bd) continue;
                if (cell[r * w + c] != 0) continue;
                bd = d2; best = r * w + c;
            }
        }
    }
    return best;
}
/* Pick an open walkable cell inside component mask `in` near `seed`, stepped clear of walls and exit trigger boxes. */
static int pick_open_cell(int seed, const u8 *in, int want_d) {
    int w = gw_, h = gh_, n = w * h;
    if (seed < 0 || seed >= n || !in[seed]) return -1;
    int *q = malloc(sizeof(int) * (size_t)n);
    s8 *dist = malloc((size_t)n);
    if (!q || !dist) { free(q); free(dist); return cell[seed] == 0 ? seed : -1; }
    memset(dist, -1, (size_t)n);
    int qh = 0, qt = 0, sc0 = seed % w, sr0 = seed / w;
    q[qt++] = seed; dist[seed] = 0;
    int best = cell[seed] == 0 ? seed : -1, best_score = -1000000;
    while (qh < qt) {
        int u = q[qh++], d = dist[u], c = u % w, r = u / w;
        if (cell[u] == 0) {
            int open8 = 0, open24 = 0;
            for (int dr = -2; dr <= 2; dr++) for (int dc = -2; dc <= 2; dc++) {
                if (!dr && !dc) continue;
                int cc = c + dc, rr = r + dr;
                if (cc >= 0 && rr >= 0 && cc < w && rr < h && in[rr * w + cc] && cell[rr * w + cc] == 0) {
                    open24++;
                    if (dr >= -1 && dr <= 1 && dc >= -1 && dc <= 1) open8++;
                }
            }
            int dx = c - sc0, dz = r - sr0, ed = (int)lrintf(sqrtf((float)(dx * dx + dz * dz)));
            int diff = ed - want_d; if (diff < 0) diff = -diff;
            /* Penalize landing directly inside a typical 4-cell exit warp box when stepping inward from an exit trigger */
            int clear_bonus = (want_d >= 5 && ed >= 5) ? 60 : (want_d >= 5 && ed >= 3) ? 15 : 0;
            int sc = open8 * 45 + open24 * 6 + clear_bonus - diff * 12;
            if (sc > best_score) { best_score = sc; best = u; }
        }
        if (d >= 12) continue;
        int nb[4] = { c > 0 ? u - 1 : -1, c < w - 1 ? u + 1 : -1, r > 0 ? u - w : -1, r < h - 1 ? u + w : -1 };
        for (int k = 0; k < 4; k++) {
            int v = nb[k];
            if (v >= 0 && dist[v] < 0 && in[v] && cell[v] == 0) { dist[v] = (s8)(d + 1); q[qt++] = v; }
        }
    }
    free(q); free(dist);
    return best;
}
/* Nearest walkable cell inside mask `in` within radius `rad` of (c0, r0); or if `in` is NULL, prefer non-void floor on _inter maps. */
static int start_anchor_cell(int c0, int r0, int max_rad, const u8 *in, int is_inter, float vh) {
    int w = gw_, h = gh_;
    if (c0 < 0 || r0 < 0 || c0 >= w || r0 >= h) return -1;
    int best = -1, bd = 1 << 30;
    for (int pass = 0; pass < (in ? 1 : (is_inter ? 2 : 1)) && best < 0; ++pass) {
        for (int rad = 0; rad <= max_rad && best < 0; ++rad) {
            for (int dr = -rad; dr <= rad; ++dr) {
                for (int dc = -rad; dc <= rad; ++dc) {
                    int c = c0 + dc, r = r0 + dr, d2 = dc * dc + dr * dr;
                    if (c < 0 || r < 0 || c >= w || r >= h || d2 >= bd) continue;
                    int u = r * w + c;
                    if (cell[u] != 0) continue;
                    if (in && !in[u]) continue;
                    if (!in && is_inter && pass == 0 && (hgt[u] == 0.0f || hgt[u] == vh)) continue;
                    bd = d2; best = u;
                }
            }
        }
    }
    return best;
}
/* Pure walkability BFS (cell == 0) tracking perimeter contact: matches the engine's actual outdoor walk collision. */
static int walk_fill_edge(int start, u8 *in, int *edge_out) {
    int w = gw_, h = gh_, n = w * h, edge = 0;
    int *q = malloc(sizeof(int) * (size_t)n);
    if (!q) return 0;
    memset(in, 0, (size_t)n);
    int qh = 0, qt = 0;
    q[qt++] = start; in[start] = 1;
    while (qh < qt) {
        int u = q[qh++], c = u % w, r = u / w;
        if (c == 0 || r == 0 || c == w - 1 || r == h - 1) edge++;
        int nb[4] = { c > 0 ? u - 1 : -1, c < w - 1 ? u + 1 : -1, r > 0 ? u - w : -1, r < h - 1 ? u + w : -1 };
        for (int k = 0; k < 4; k++) {
            int v = nb[k];
            if (v >= 0 && !in[v] && cell[v] == 0) { in[v] = 1; q[qt++] = v; }
        }
    }
    free(q);
    if (edge_out) *edge_out = edge;
    return 1;
}
static int near_walk_any(int c0, int r0, int rad) {
    for (int dr = -rad; dr <= rad; dr++)
        for (int dc = -rad; dc <= rad; dc++) {
            int c = c0 + dc, r = r0 + dr;
            if (c >= 0 && r >= 0 && c < gw_ && r < gh_ && cell[r * gw_ + c] == 0) return 1;
        }
    return 0;
}
/* Compute a safe walkable landing spot on the currently loaded map (caller holds mmx).
   Returns:
     3 = confirmed void / OOB / deep-wall trap (eligible for automatic rescue prompt),
     2 = mild stuck / wall-edge (shown in menu as "갇힘 감지", no automatic prompt),
     1 = normal playable area (moves to nearest open spot in the SAME room/component),
     0 = failure / no map. */
static int find_safe_spot_locked(float px, float pz, float *sx, float *sy, float *sz) {
    int w = gw_, h = gh_, n = w * h;
    if (w <= 0 || h <= 0 || !cell || !hgt) return 0;
    int is_inter = strstr(cur_map, "_inter") != NULL;
    float vh = is_inter ? void_height() : 0.0f;
    int pc = (int)floorf((px + w * 2.5f) / 5.0f), pr = (int)floorf((pz + h * 2.5f) / 5.0f);
    int oob = (pc < 0 || pr < 0 || pc >= w || pr >= h);
    int on_walk = (!oob && cell[pr * w + pc] == 0);
    u8 *cur_in = NULL; int cur_edge = 0;
    if (on_walk) {
        cur_in = calloc((size_t)n, 1);
        int ok = cur_in && (is_inter ? fill(pr * w + pc, cur_in) : walk_fill_edge(pr * w + pc, cur_in, &cur_edge));
        if (!ok) { free(cur_in); cur_in = NULL; on_walk = 0; }
        else if (is_inter) {
            for (int c = 0; c < w; c++) { cur_edge += cur_in[c] != 0; cur_edge += cur_in[(h - 1) * w + c] != 0; }
            for (int r = 1; r < h - 1; r++) { cur_edge += cur_in[r * w] != 0; cur_edge += cur_in[r * w + w - 1] != 0; }
        }
    }
    /* Use ONLY real in-world RSW exit/warp triggers and service/chest objects as playable-area anchors.
       Compass points (kind 1) are directional labels and can lie past walls or outside the map (e.g. 2_lachry_field01a 465,-54). */
    int cur_seed = -1, any_seed = -1, cur_want = 2, any_want = 2;
    float cur_bd = 1e30f, any_bd = 1e30f;
    for (int i = 0; i < nexits_rsw; i++) {
        int mc = (int)floorf((exits_rsw[i].x + w * 2.5f) / 5.0f), mr = (int)floorf((exits_rsw[i].z + h * 2.5f) / 5.0f);
        float dx = exits_rsw[i].x - px, dz = exits_rsw[i].z - pz, d2 = dx * dx + dz * dz;
        int cs = cur_in ? start_anchor_cell(mc, mr, 6, cur_in, is_inter, vh) : -1;
        if (cs >= 0 && d2 < cur_bd) { cur_bd = d2; cur_seed = cs; cur_want = is_inter ? 3 : 7; }
        int as = start_anchor_cell(mc, mr, 6, NULL, is_inter, vh);
        if (as >= 0 && d2 < any_bd) { any_bd = d2; any_seed = as; any_want = is_inter ? 3 : 7; }
    }
    for (int i = 0; i < nmarks; i++) {
        int k = marks[i].kind;
        if (k < 4) continue;
        int mc = (int)floorf((marks[i].x + w * 2.5f) / 5.0f), mr = (int)floorf((marks[i].z + h * 2.5f) / 5.0f);
        float dx = marks[i].x - px, dz = marks[i].z - pz, d2 = dx * dx + dz * dz;
        int cs = cur_in ? start_anchor_cell(mc, mr, 6, cur_in, is_inter, vh) : -1;
        if (cs >= 0 && d2 < cur_bd) { cur_bd = d2; cur_seed = cs; cur_want = 2; }
        int as = start_anchor_cell(mc, mr, 6, NULL, is_inter, vh);
        if (as >= 0 && d2 < any_bd) { any_bd = d2; any_seed = as; any_want = 2; }
    }
    int trapped = !on_walk || (any_seed >= 0 && cur_seed < 0);
    int severe = 0;
    if (oob) severe = 1;
    else if (!on_walk) severe = !near_walk_any(pc, pr, 6);
    else if (any_seed >= 0 && cur_seed < 0) severe = (cur_edge * 2 >= w + h);
    int target_seed = -1, want_d = 2;
    u8 *target_in = NULL;
    if (!trapped && cur_seed >= 0) {
        target_seed = cur_seed;
        target_in = cur_in;
        want_d = cur_want;
    } else if (trapped && any_seed >= 0) {
        target_seed = any_seed;
        target_in = calloc((size_t)n, 1);
        int ok = target_in && (is_inter ? fill(target_seed, target_in) : walk_fill_edge(target_seed, target_in, NULL));
        if (!ok) { free(target_in); free(cur_in); return 0; }
        want_d = any_want;
    } else if (on_walk && cur_in) {
        target_seed = pr * w + pc;
        target_in = cur_in;
        want_d = 1;
    } else {
        /* Fallback for maps with no marks: nearest walkable cell anywhere on grid */
        int best = -1; float bd = 1e30f;
        for (int i = 0; i < n; i++) {
            if (cell[i] != 0) continue;
            float wx = (i % w + 0.5f) * 5.0f - w * 2.5f, wz = (i / w + 0.5f) * 5.0f - h * 2.5f;
            float dx = wx - px, dz = wz - pz, d2 = dx * dx + dz * dz;
            if (d2 < bd) { bd = d2; best = i; }
        }
        if (best < 0) { free(cur_in); return 0; }
        target_seed = best;
        target_in = calloc((size_t)n, 1);
        int ok = target_in && (is_inter ? fill(target_seed, target_in) : walk_fill_edge(target_seed, target_in, NULL));
        if (!ok) { free(target_in); free(cur_in); return 0; }
        want_d = 2;
    }
    int spot = pick_open_cell(target_seed, target_in, want_d);
    if (target_in != cur_in) free(target_in);
    free(cur_in);
    if (spot < 0) return 0;
    *sx = (spot % w + 0.5f) * 5.0f - w * 2.5f;
    *sz = (spot / w + 0.5f) * 5.0f - h * 2.5f;
    *sy = isfinite(hgt[spot]) ? hgt[spot] : 0.0f;
    return severe ? 3 : trapped ? 2 : 1;
}

static volatile int unstuck_req;
static char unstuck_map[64];
static float unstuck_dst[3];
static u32 unstuck_pl;

int emu_unstuck_status(void) {
    char map[64]; float x, z, yaw, sx, sy, sz;
    if (!M || !field_state(map, sizeof map, &x, &z, &yaw)) return 0;
    pthread_mutex_lock(&mmx);
    if (strcmp(map, cur_map)) load_map(map);
    int r = find_safe_spot_locked(x, z, &sx, &sy, &sz);
    pthread_mutex_unlock(&mmx);
    return r;
}
int emu_request_unstuck(void) {
    char map[64]; float x, z, yaw, sx, sy, sz;
    if (!M || !field_state(map, sizeof map, &x, &z, &yaw)) return 0;
    u32 f = rd32(FRAME_PTR), ctx = gok(f, 0x10) ? rd32(f + 8) : 0, pl = gok(ctx, 0x34) ? rd32(ctx + 0x30) : 0;
    if (!gok(pl, 0x160)) return 0;
    pthread_mutex_lock(&mmx);
    if (strcmp(map, cur_map)) load_map(map);
    int r = find_safe_spot_locked(x, z, &sx, &sy, &sz);
    if (r > 0) {
        snprintf(unstuck_map, sizeof unstuck_map, "%s", map);
        unstuck_dst[0] = sx; unstuck_dst[1] = sy; unstuck_dst[2] = sz;
        unstuck_pl = pl;
        __atomic_store_n(&unstuck_req, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&mmx);
    return r;
}
void minimap_unstuck_tick(void) {
    if (!__atomic_load_n(&unstuck_req, __ATOMIC_ACQUIRE)) return;
    if (!__atomic_exchange_n(&unstuck_req, 0, __ATOMIC_ACQ_REL)) return;
    char map[64]; float x, z, yaw;
    if (!M || !field_state(map, sizeof map, &x, &z, &yaw)) return;
    u32 f = rd32(FRAME_PTR), ctx = rd32(f + 8), pl = rd32(ctx + 0x30);
    if (!gok(pl, 0x160)) return;
    pthread_mutex_lock(&mmx);
    int same = !strcmp(map, unstuck_map) && pl == unstuck_pl;
    float sx = unstuck_dst[0], sy = unstuck_dst[1], sz = unstuck_dst[2];
    if (same) {
        u32 vis[16]; int nv = 0; u32 cur = pl;
        while (cur && gok(cur, 0x160) && nv < 16) {
            int dup = 0; for (int i = 0; i < nv; i++) if (vis[i] == cur) { dup = 1; break; }
            if (dup) break;
            vis[nv++] = cur;
            memcpy(M + cur + 4, &sx, 4);
            memcpy(M + cur + 8, &sy, 4);
            memcpy(M + cur + 12, &sz, 4);
            cur = rd32(cur + 0x148);
        }
        if (seen && gw_ > 0 && gh_ > 0) {
            memset(seen, 0, (size_t)gw_ * gh_);
            flood((int)floorf((sx + gw_ * 2.5f) / 5.0f), (int)floorf((sz + gh_ * 2.5f) / 5.0f));
        }
        emu_log("unstuck: %s (%.1f, %.1f) -> (%.1f, %.1f, %.1f) party=%d", map, x, z, sx, sy, sz, nv);
    }
    pthread_mutex_unlock(&mmx);
}
