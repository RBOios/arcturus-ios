/* Where the story goes on: the one place for the minimap's quest mark.

   The game keeps its script variables in a std::map<std::string, int> (MSVC6): the head node pointer is at 0x91C810
   and the count at 0x91C818; a node is { left, parent, right, (allocator), text, length, capacity, value, colour }
   and the shared nil node has no links. A variable never set reads 0.
   Names with a sign in front are not in that table. The field scripts' "if" reads them so (0x5B2E67):
     @partynumber  the party's size, 0x92C954;  @<name>  1 when that character is in the party: the members' numbers are
                   at 0x92C8BC, a character is 0x804 bytes from 0x91C83C (+0x10 its name, a std::string)
     #gold         0x91C800;  #<item>  how many the party has: the bag (0x93264C, one int an item) and what the members
                   wear (8 item numbers at +0x7E4 of the character). Item numbers go by the list at 0x91BD60 { count,
                   pointers to items (+4 the name, a std::string) }

   A story scene in a map's script (.scr) is a block that plays a scene ("macro <file>.rsa", "lockplay") inside an
   "if" on variables, where those conditions hold now. Such a block in an Init section waits on entering the map; in a
   trigger, talk or action section it waits at that place (its position from the map's .rsw, by name). When the map
   the party is on has none, the mark goes on the way out towards the nearest map that has one (by "moveto" links). */
#include "emu.h"
#include <stdlib.h>
#include <ctype.h>
#include <pthread.h>

u8 *mm_pak_load(const char *name, u32 *size);
int mm_pak_list(const char *suffix, char names[][64], int max);
int mm_rsw_pos(const u8 *rw, u32 rn, const char *name, int len, float *x, float *z);
int mm_reached(float x, float z);

/* ---- the game's variables ---- */
#define VAR_HEAD 0x91C810u
typedef struct { char name[48]; int v; } Var;
#define MAXVARS 4096                                              /* the scripts set about 1900 different ones */
#define VHASH 8192
static Var vars[MAXVARS]; static int nvars; static short vtab[VHASH];   /* vtab: index + 1 by name, 0 = free */
static u32 name_hash(const char *n, int len) { u32 k = 2166136261u; for (int i = 0; i < len; i++) k = (k ^ (u8)n[i]) * 16777619u; return (k ^ k >> 15) & (VHASH - 1); }
static void walk(u32 x, int depth) {
    if (!gok(x, 0x24) || depth > 64 || nvars >= MAXVARS) return;
    if (!rd32(x) && !rd32(x + 4) && !rd32(x + 8)) return;        /* nil */
    walk(rd32(x), depth + 1);
    u32 p = rd32(x + 0x10), n = rd32(x + 0x14);
    if (nvars < MAXVARS && n && n < 48 && gok(p, n)) { Var *v = &vars[nvars++]; memcpy(v->name, M + p, n); v->name[n] = 0; v->v = (int)rd32(x + 0x1C); }
    walk(rd32(x + 8), depth + 1);
}
/* a std::string of the game's equals n */
static int str_is(u32 s, const char *n, int len) { if (!gok(s, 16) || rd32(s + 8) != (u32)len) return 0; u32 p = rd32(s + 4); return gok(p, len) && !memcmp(M + p, n, len); }
#define PARTY_N 0x92C954u
#define PARTY 0x92C8BCu
#define CHARS 0x91C83Cu
#define CHAR_SIZE 0x804u
#define GOLD 0x91C800u
#define ITEMS 0x91BD60u
#define BAG 0x93264Cu
static int party_size(void) { int n = (int)rd32(PARTY_N); return n < 0 || n > 32 ? 0 : n; }
static u32 member(int i) { u32 id = rd32(PARTY + 4 * i); return id < 32 ? CHARS + id * CHAR_SIZE : 0; }
static int item_kinds(void) { int n = (int)rd32(ITEMS); return n < 0 || n > 4096 ? 0 : n; }
static int in_party(const char *n, int len) { for (int i = 0, k = party_size(); i < k; i++) { u32 c = member(i); if (c && str_is(c + 0x10, n, len)) return 1; } return 0; }
static int item_count(const char *n, int len) {
    int k = item_kinds(), id = 0; u32 list = rd32(ITEMS + 4); if (!k || !gok(list, 4 * k)) return 0;
    while (id < k && !str_is(rd32(list + 4 * id) + 4, n, len)) id++;
    if (id == k) return 0;
    int have = (int)rd32(BAG + 4 * id);
    for (int i = 0, p = party_size(); i < p; i++) { u32 c = member(i); if (c) for (int e = 0; e < 8; e++) have += (int)rd32(c + 0x7E4 + 4 * e) == id; }
    return have;
}
/* reads the variables; returns a hash that changes when any of them, the party or its things do */
u32 quest_read_vars(void) {
    nvars = 0; u32 h = rd32(VAR_HEAD);
    if (gok(h, 0x24)) walk(rd32(h + 4), 0);
    u32 k = 2166136261u;
    for (int i = 0; i < nvars; i++) { for (const char *c = vars[i].name; *c; c++) k = (k ^ (u8)*c) * 16777619u; k = (k ^ (u32)vars[i].v) * 16777619u; }
    memset(vtab, 0, sizeof vtab);
    for (int i = 0; i < nvars; i++) { u32 s = name_hash(vars[i].name, (int)strlen(vars[i].name)); while (vtab[s]) s = (s + 1) & (VHASH - 1); vtab[s] = (short)(i + 1); }
    int np = party_size(), ni = item_kinds(); k = (k ^ (u32)np) * 16777619u; k = (k ^ rd32(GOLD)) * 16777619u;
    for (int i = 0; i < np; i++) { u32 c = member(i); k = (k ^ c) * 16777619u; if (c) for (int e = 0; e < 8; e++) k = (k ^ rd32(c + 0x7E4 + 4 * e)) * 16777619u; }
    for (int i = 0; i < ni; i++) k = (k ^ rd32(BAG + 4 * i)) * 16777619u;
    return k ^ (u32)nvars;
}
static int var(const char *n, int len, int *known) {
    if (n[0] == '@') return (len == 12 && !memcmp(n, "@partynumber", 12)) ? party_size() : in_party(n + 1, len - 1);
    if (n[0] == '#') return len == 5 && !memcmp(n, "#gold", 5) ? (int)rd32(GOLD) : item_count(n + 1, len - 1);
    if (n[0] == '%') { *known = 0; return 0; }                    /* a character's level: no story waits on it */
    for (u32 s = name_hash(n, len); vtab[s]; s = (s + 1) & (VHASH - 1)) { Var *v = &vars[vtab[s] - 1]; if ((int)strlen(v->name) == len && !memcmp(v->name, n, len)) return v->v; }
    return 0;
}

/* ---- conditions: (a = 1) & (b = 0) | c > 2 ---- */
typedef struct { const char *s; int known, flag, met; } Ex;      /* flag: asks a variable of the story; met: one that is set, and as asked */
static void sp(Ex *e) { while (*e->s == ' ' || *e->s == '\t') e->s++; }
static int ex_or(Ex *e);
/* A quest flag may begin with a chapter number (2-dome-1, 3...). */
static int decimal_token(const char *s, int len) {
    int i = len && s[0] == '-' ? 1 : 0;
    if (i == len) return 0;
    for (; i < len; i++) if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}
static int ex_atom(Ex *e) {
    sp(e);
    if (*e->s == '(') { e->s++; int v = ex_or(e); sp(e); if (*e->s == ')') e->s++; return v; }
    const char *n = e->s; while (*e->s && !strchr(" \t=<>!()&|\r", *e->s)) e->s++;
    int len = (int)(e->s - n); if (!len) { e->known = 0; return 0; }
    int literal = decimal_token(n, len);
    int a = literal ? atoi(n) : var(n, len, &e->known);
    /* Party members, items and place-name flags are not story prerequisites. */
    int story = !literal && !strchr("@#%", n[0]) && !(len >= 4 && !memcmp(n, "\xc7\xec\xb4\xf5", 4));
    if (story) e->flag = 1;
    sp(e);
    char op[3] = { 0 }; int k = 0; while (k < 2 && *e->s && strchr("=<>!", *e->s)) op[k++] = *e->s++;
    if (!k) { if (story && a) e->met = 1; return a != 0; }
    sp(e); const char *m = e->s; while (*e->s && !strchr(" \t()&|\r", *e->s)) e->s++;
    int ml = (int)(e->s - m); if (!ml) { e->known = 0; return 0; }
    int b = decimal_token(m, ml) ? atoi(m) : var(m, ml, &e->known);
    if (story && a && ((op[0] == '=' && a == b) || (op[0] == '>' && a > b))) e->met = 1;
    if (!strcmp(op, "=") || !strcmp(op, "==")) return a == b;
    if (!strcmp(op, "!=") || !strcmp(op, "<>")) return a != b;
    if (!strcmp(op, "<")) return a < b; if (!strcmp(op, ">")) return a > b;
    if (!strcmp(op, "<=")) return a <= b; if (!strcmp(op, ">=")) return a >= b;
    e->known = 0; return 0;
}
static int ex_and(Ex *e) { int v = ex_atom(e); for (;;) { sp(e); if (*e->s != '&') return v; while (*e->s == '&') e->s++; int w = ex_atom(e); v = v && w; } }
static int ex_or(Ex *e) { int v = ex_and(e); for (;;) { sp(e); if (*e->s != '|') return v; while (*e->s == '|') e->s++; int w = ex_and(e); v = v || w; } }

/* ---- scripts ---- */
typedef struct { char map[48]; char *text; } Scr;
static Scr *scr; static int nscr, scr_tried; static volatile int scr_ready;
typedef struct { char from[48], to[48], trig[48]; int world, at, x, z; } Link;      /* at: x, z is where one comes out */      /* world: by the world map, to one of the points the section puts on it */
static Link *links; static int nlinks;

static int is_cmd(const char *l, const char *w) { size_t n = strlen(w); return !strncasecmp(l, w, n) && (!l[n] || l[n] == ' ' || l[n] == '\t' || l[n] == '\r'); }
static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }

/* a point of the world map: the map it leads to (data/worldmap.txt: name x y map ...) */
static char *world;
/* The game resolves this late-game destination to its chapter-2 archive entry. */
static void resolve_map(char *to, int cap) {
    lower(to);
    if (!strcmp(to, "merhem_field01_final")) snprintf(to, cap, "2_merhem_field01_final");
}
static int world_map(const char *pt, char *to, int n) {
    size_t pl = strcspn(pt, " \t\r\n"); if (!pl) return 0;
    for (const char *l = world; l && *l; ) {
        while (*l == ' ' || *l == '\t' || *l == '\r' || *l == '\n') l++;
        char m[48]; if (!strncasecmp(l, pt, pl) && (l[pl] == ' ' || l[pl] == '\t') && sscanf(l + pl, "%*s %*s %47s", m) == 1) { snprintf(to, n, "%s", m); resolve_map(to, n); return 1; }
        l = strchr(l, '\n');
    }
    return 0;
}
/* what a scene file does to the variables */
typedef struct { char var[48]; int n, inc; } Set;
typedef struct { char name[48]; Set *set; int nset; } Mac;
static Mac *macs; static int nmacs;
static int parse_set(const char *l, int len, Set *s) {      /* "set <name> <n>", "inc <name> [n]" */
    int inc; if (len > 4 && !strncasecmp(l, "set", 3)) inc = 0; else if (len > 4 && !strncasecmp(l, "inc", 3)) inc = 1; else return 0;
    if (l[3] != ' ' && l[3] != '\t') return 0;
    char b[96]; if (len > 95) len = 95; memcpy(b, l, len); b[len] = 0; s->n = inc; s->inc = inc;
    int k = sscanf(b + 3, "%47s %d", s->var, &s->n); return (k == 2 || (k == 1 && inc)) && !strchr("#@%", s->var[0]);
}
static void macro_name(const char *line, char *o, int n) { o[0] = 0; char b[48]; if (sscanf(line + 5, "%47s", b) == 1) { snprintf(o, n, "%s", b); lower(o); } }
static Mac *macro(const char *name) { for (int i = 0; i < nmacs; i++) if (!strcmp(macs[i].name, name)) return &macs[i]; return NULL; }
static void load_macro(const char *name) {
    if (!name[0] || macro(name)) return;
    if (nmacs % 64 == 0) { Mac *m = realloc(macs, (nmacs + 64) * sizeof *macs); if (!m) return; macs = m; }
    Mac *m = &macs[nmacs++]; memset(m, 0, sizeof *m); snprintf(m->name, sizeof m->name, "%s", name);
    char path[80]; snprintf(path, sizeof path, "data/%s", name); u32 sz = 0; u8 *b = mm_pak_load(path, &sz); if (!b) return;
    for (u32 q = 0; q + 6 < sz; q++) if ((!q || b[q - 1] < ' ') && (b[q] == 's' || b[q] == 'i')) {
        u32 k = 0; while (q + k < sz && k < 90 && b[q + k] && b[q + k] != '\n') k++;
        Set s; if (!parse_set((const char *)b + q, (int)k, &s)) continue;
        if (m->nset % 8 == 0) { Set *ns = realloc(m->set, (m->nset + 8) * sizeof *ns); if (!ns) break; m->set = ns; }
        m->set[m->nset++] = s;
    }
    free(b);
}

static void load_scripts(void) {
    { u32 wz; u8 *w = mm_pak_load("data/worldmap.txt", &wz); if (w) { w[wz] = 0; world = (char *)w; } }
    static char names[1200][64]; int n = mm_pak_list(".scr", names, 1200);
    scr = calloc(n ? n : 1, sizeof *scr);
    for (int i = 0; i < n; i++) {
        u32 sz; u8 *t = mm_pak_load(names[i], &sz); if (!t) continue;
        t[sz] = 0; Scr *s = &scr[nscr++]; s->text = (char *)t;
        const char *b = strrchr(names[i], '/'); b = b ? b + 1 : names[i];
        snprintf(s->map, sizeof s->map, "%.*s", (int)(strcspn(b, ".")), b);
        /* the links: a section that moves to another map */
        char sec[48] = ""; int in = 0;
        for (char *l = s->text; l && *l; ) {
            char *e = strchr(l, '\n'); int len = e ? (int)(e - l) : (int)strlen(l);
            while (len && (*l == ' ' || *l == '\t')) { l++; len--; }
            const char *cc = memmem(l, len, "::", 2);
            if (cc) { int k = (int)(cc - l); if (k > 47) k = 47; memcpy(sec, l, k); sec[k] = 0; in = 1; }
            else if (is_cmd(l, "macro")) { char mn[48]; macro_name(l, mn, sizeof mn); load_macro(mn); }
            else if (in && (is_cmd(l, "moveto") || is_cmd(l, "callmap") || is_cmd(l, "addworldmappoint"))) {
                char to[48] = ""; int wm = l[0] == 'a' || l[0] == 'A'; const char *nl = l + (wm ? 16 : l[0] == 'm' || l[0] == 'M' ? 6 : 7); while (*nl == ' ' || *nl == '\t') nl++;
                if (*nl > ' ' || *nl < 0) if (sscanf(nl, "%47s", to) == 1 && (!wm || world_map(to, to, sizeof to))) {
                    resolve_map(to, sizeof to);
                    if (strcmp(to, s->map)) { if (nlinks % 256 == 0) { Link *nl = realloc(links, (nlinks + 256) * sizeof *links); if (!nl) break; links = nl; } Link *k = &links[nlinks++]; snprintf(k->from, 48, "%s", s->map); snprintf(k->to, 48, "%s", to); snprintf(k->trig, 48, "%s", sec); k->world = wm; k->at = !wm && sscanf(nl, "%*s %d %d", &k->x, &k->z) == 2; }
                }
            }
            l = e ? e + 1 : NULL;
        }
    }
    emu_log("quest: %d scripts, %d links", nscr, nlinks);
}
static void find_scenes(void);
static void *loader(void *a) { (void)a; load_scripts(); find_scenes(); __atomic_store_n(&scr_ready, 1, __ATOMIC_RELEASE); return NULL; }

/* the main story's scenes are numbered by chapter: macro 1-35-3.rsa, 2-dome-1.rsa, #3-3.rsa; the first village's are rag_1-2-3-2.rsa. Returns the chapter, 0 for others */
static int main_scene(const char *line) {
    if (!is_cmd(line, "macro")) return 0;
    const char *p = line + 5; while (*p == ' ' || *p == '\t') p++;
    if (*p == '#') p++; else if (!strncasecmp(p, "rag_", 4)) p += 4;
    if (!isdigit((u8)*p)) return 0;
    int ch = atoi(p); while (isdigit((u8)*p)) p++;
    return *p == '-' && ch < 10 ? ch : 0;
}
/* the last scene of each chapter sets "제N장끝" (1-35-3.rsa, 2-16-4.rsa, 3-12-6.rsa) */
static int chapter(void) {
    int known = 1, c = 1; char n[] = "\xc1\xa6" "1" "\xc0\xe5\xb3\xa1";
    for (int k = 1; k <= 3; k++) { n[2] = (char)('0' + k); if (var(n, 7, &known)) c = k + 1; }
    return c;
}

/* ---- the journal: which main scenes have been played ----
   A scene is over when the variable that keeps it from playing again has the value it gets then. That is, in this order: one
   set beside the "macro" line that the conditions around it ask for; one with the scene's own name; the first one the scene
   file sets. Scenes with none of these are left out: whether they have been played cannot be told. */
typedef struct { int ch, ep, n; char map[48], var[48]; } Scene;
static Scene *scenes; static int nscenes;
static int next_word(const char **p, const char *e, char *o, int n) { const char *s = *p; while (s < e && (*s == ' ' || *s == '\t')) s++; int k = 0; while (s < e && (u8)*s > ' ') { if (k < n - 1) o[k++] = *s; s++; } o[k] = 0; *p = s; return k; }
/* "set <name> <n>" with n > 0 */
static int is_set(const char *l, const char *e, char *name, int nn, int *n) {
    if (e - l < 6 || strncasecmp(l, "set", 3) || (l[3] != ' ' && l[3] != '\t')) return 0;
    char v[16]; l += 3; if (!next_word(&l, e, name, nn) || !next_word(&l, e, v, sizeof v)) return 0;
    *n = atoi(v); return *n > 0 && !strchr("#@%", name[0]);
}
static int leaves_block(const char *l) { return strstr(l, "::") || is_cmd(l, "if") || !strncasecmp(l, "if(", 3) || !strncasecmp(l, "else", 4) || is_cmd(l, "endif") || is_cmd(l, "return") || is_cmd(l, "case") || is_cmd(l, "break") || is_cmd(l, "choose"); }
static void find_scenes(void) {
    enum { MAXL = 12000 }; char **ln = malloc(MAXL * sizeof *ln); if (!ln) return;
    static char cond[32][256];
    for (int i = 0; i < nscr; i++) {
        size_t tl = strlen(scr[i].text); char *t = malloc(tl + 1); if (!t) break; memcpy(t, scr[i].text, tl + 1);
        int n = 0, depth = 0;
        for (char *l = t; l && n < MAXL; ) { char *e = strchr(l, '\n'); if (e) *e = 0; while (*l == ' ' || *l == '\t') l++; for (char *c = l; *c; c++) if (*c == '\r') *c = 0; ln[n++] = l; l = e ? e + 1 : NULL; }
        for (int k = 0; k < n; k++) {
            const char *l = ln[k]; if (l[0] == '/') continue;
            if (strstr(l, "::")) { depth = 0; continue; }
            if (is_cmd(l, "if") || !strncasecmp(l, "if(", 3)) { if (depth < 32) snprintf(cond[depth++], 256, "%s", l); continue; }
            if (!strncasecmp(l, "else", 4)) { if (depth) snprintf(cond[depth - 1], 256, "%s", l); continue; }
            if (is_cmd(l, "endif")) { if (depth) depth--; continue; }
            int ch = main_scene(l); if (!ch) continue;
            char name[48] = ""; const char *p = l + 5; next_word(&p, l + strlen(l), name, sizeof name);
            char *dot = strrchr(name, '.'); if (!dot) continue; *dot = 0;
            char v[48] = "", w[48]; int vn = 0, x;
            for (int d = -1; d <= 1 && !vn; d += 2) for (int j = k + d; j >= 0 && j < n && !leaves_block(ln[j]); j += d) if (is_set(ln[j], ln[j] + strlen(ln[j]), w, sizeof w, &x)) {
                int asked = 0; for (int q = 0; q < depth; q++) asked |= strstr(cond[q], w) != NULL;
                if (asked) { snprintf(v, sizeof v, "%s", w); vn = x; break; }
            }
            if (!vn) {
                for (int j = 0; j < n && !vn; j++) if (is_set(ln[j], ln[j] + strlen(ln[j]), w, sizeof w, &x) && !strcmp(w, name)) { snprintf(v, sizeof v, "%s", w); vn = x; }
                char path[80]; snprintf(path, sizeof path, "data/%s.rsa", name); for (char *c = path; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
                u32 sz = 0; u8 *b = vn ? NULL : mm_pak_load(path, &sz); int own = 0;
                for (u32 q = 0; b && q + 6 < sz; q++) if (b[q] == 's' && !memcmp(b + q, "set ", 4) && (!q || b[q - 1] < ' ')) {
                    const char *s = (const char *)b + q; u32 m = 0; while (q + m < sz && m < 80 && s[m]) m++;
                    if (!is_set(s, s + m, w, sizeof w, &x)) continue;
                    int good = !strcmp(w, name) ? 2 : 1; if (good > own) { own = good; snprintf(v, sizeof v, "%s", w); vn = x; }
                }
                free(b);
            }
            if (!vn) continue;
            const char *num = name + (name[0] == '#' ? 1 : !strncasecmp(name, "rag_", 4) ? 4 : 0); while (isdigit((u8)*num)) num++;
            if (nscenes % 128 == 0) { Scene *ns = realloc(scenes, (nscenes + 128) * sizeof *scenes); if (!ns) break; scenes = ns; }
            Scene *s = &scenes[nscenes++]; s->ch = ch; s->ep = isdigit((u8)num[1]) ? atoi(num + 1) : 0; s->n = vn; snprintf(s->map, 48, "%s", scr[i].map); snprintf(s->var, 48, "%s", v);
        }
        free(t);
    }
    free(ln); emu_log("quest: %d main scenes whose end can be told", nscenes);
}
/* ---- reading a script as it would run now ----
   Every section's lines are gone through once with the variables as they are. What is told: the sections that would play a
   scene, and (with want_sets) every place that sets a variable, with whether it would be reached now. */
typedef struct { const char *text; int act, taken, plain, unk, gated, met; } Frame;   /* plain: an "if" or "elseif" whose own test decides */
typedef struct {
    const char *sec; int kind, talk;      /* kind 1 init, 2 a place */
    int on;                               /* reached now */
    const Frame *fr; int depth;           /* the conditions around it */
    int main, met;                        /* a scene: its chapter (0 = not of the main story); a condition on the story holds */
    const Set *set;                       /* a variable set, or NULL: a scene */
    const char *point;                    /* a point put on the world map */
} Ev;
typedef void (*ev_fn)(const Ev *, void *);
/* would it bring the story on? One that sets less than there is already has been played: they only count up, or are cleared */
static int changes(const Set *s) {
    int k = 1, a; if (s->inc) return 1; if (!memcmp(s->var, "\xc7\xec\xb4\xf5", 4)) return 0;      /* "헤더…": the place's name is to be shown */
    a = var(s->var, (int)strlen(s->var), &k); return s->n > a || (!s->n && a);
}

/* A scene counts only when it is not over yet: a section is over when everything it would set is set already (some ask for
   "= 3" and leave it at 3), and "lockplay" with nothing set is only someone barring the way or a door. Switches and
   lifts ("Action") are no scenes either, only scene files are there. */
typedef struct { int main, met, found, sets, news; } Sum;
static void end_section(Sum *s, const char *sec, int kind, int talk, ev_fn fn, void *ud) {
    if (s->found && (s->news || (s->found == 2 && s->main && !s->sets))) { Ev e = { sec, kind, talk, 1, NULL, 0, s->main, s->met, NULL, NULL }; fn(&e, ud); }
    memset(s, 0, sizeof *s);
}
static void scan(const char *text, int want_sets, ev_fn fn, void *ud) {
    char cur[48] = ""; int kind = 0, talk = 0, action = 0, depth = 0, menu = 0, over = 0; Frame fr[32]; Sum sum = { 0 };
    for (const char *l = text; l && *l; ) {
        const char *e = strchr(l, '\n'); int len = e ? (int)(e - l) : (int)strlen(l); const char *next = e ? e + 1 : NULL;
        while (len && (*l == ' ' || *l == '\t')) { l++; len--; }
        while (len && (u8)l[len - 1] <= ' ') len--;
        if (!len || l[0] == '/') { l = next; continue; }
        char line[256]; if (len > 255) len = 255; memcpy(line, l, len); line[len] = 0; const char *at = l; l = next;
        const char *cc = strstr(line, "::");
        if (cc) {
            if (kind) end_section(&sum, cur, kind, talk, fn, ud);
            int k = (int)(cc - line); if (k > 47) k = 47; memcpy(cur, line, k); cur[k] = 0;
            kind = !strncasecmp(cc + 2, "Init", 4) ? 1 : !strncasecmp(cc + 2, "Battle", 6) || !strncasecmp(cc + 2, "Leave", 5) ? 0 : 2;
            talk = !strncasecmp(cc + 2, "Talk", 4); action = !strncasecmp(cc + 2, "Action", 6); depth = menu = over = 0; continue;
        }
        if (!kind) continue;
        char c0 = line[0] | 32;
        if (c0 == 'i' && (is_cmd(line, "if") || !strncasecmp(line, "if(", 3))) {
            if (depth < 32) { Ex x = { line + 2, 1, 0, 0 }; int v = ex_or(&x); fr[depth++] = (Frame){ at, x.known && v, x.known && v, 1, !x.known, x.flag, x.met }; }
            continue;
        }
        if (c0 == 'e') {
            if (is_cmd(line, "elseif") || !strncasecmp(line, "elseif(", 7)) {
                if (depth) { Frame *f = &fr[depth - 1]; Ex x = { line + 6, 1, 0, 0 }; int v = ex_or(&x), was = f->taken; f->act = !f->unk && !was && x.known && v; f->plain = !was; f->taken |= f->act; f->gated = x.flag; f->met = x.met; f->unk |= !x.known; f->text = at; }
                continue;
            }
            if (is_cmd(line, "else")) { if (depth) { Frame *f = &fr[depth - 1]; f->act = !f->unk && !f->taken; f->taken = 1; f->plain = 0; } continue; }
            if (is_cmd(line, "endif")) { if (depth) depth--; continue; }
            if (is_cmd(line, "endchoose")) { if (menu) menu--; continue; }
            continue;
        }
        int on = !over, g = 0, met = 0; for (int i = 0; i < depth; i++) { on = on && fr[i].act; g |= fr[i].gated; met |= fr[i].met; }
        if (c0 == 'c' && is_cmd(line, "choose")) { menu++; continue; }
        /* what follows is not reached: "if <seen> = 3 ... return endif" is how a scene already played is kept from coming
           again. Not so in a menu, where it is the player's answer that returns */
        if (c0 == 'r' && on && !menu && is_cmd(line, "return")) { over = 1; continue; }
        Ev ev = { cur, kind, talk, on, fr, depth, 0, met, NULL, NULL };
        if (c0 == 'm' && is_cmd(line, "macro")) {
            int ch = main_scene(line); char mn[48]; macro_name(line, mn, sizeof mn); Mac *m = macro(mn);
            if (on && g) { if (ch > sum.main) sum.main = ch; sum.found = 2; sum.met |= met; }
            if (!on && ch && !over && want_sets) { ev.main = ch; fn(&ev, ud); ev.main = 0; }
            for (int i = 0; m && i < m->nset; i++) { if (on) { sum.sets++; sum.news += changes(&m->set[i]); } if (want_sets && !over) { ev.set = &m->set[i]; fn(&ev, ud); } }
        } else if (c0 == 'l' && on && g && !action && is_cmd(line, "lockplay")) { if (!sum.found) sum.found = 1; sum.met |= met; }
        else if (c0 == 's' || c0 == 'i') {
            Set s; if (parse_set(line, len, &s)) { if (on) { sum.sets++; sum.news += changes(&s); } if (want_sets && !over) { ev.set = &s; fn(&ev, ud); } }
        } else if (c0 == 'a' && on && is_cmd(line, "addworldmappoint")) { const char *p = line + 16; while (*p == ' ' || *p == '\t') p++; ev.point = p; fn(&ev, ud); }
    }
    if (kind) end_section(&sum, cur, kind, talk, fn, ud);
}

/* ---- what has to be done first ----
   When no scene of the main story waits anywhere one can get to, something else comes first: a talk that sets the variable a
   scene asks for (the three debts of the first village). From the scenes that do not come yet: the variables they still
   miss; who sets those now is what to do next; when that one waits for something itself, the same again for it. Variables of
   the story only count up, so a condition that asks for less than there is already is past for good. */
typedef struct { char var[48]; int upto; } Need;
#define MAXNEED 400
static Need need[MAXNEED]; static int nneed;
static void add_need(const char *v, int len, int n) {
    for (int i = 0; i < nneed; i++) if ((int)strlen(need[i].var) == len && !memcmp(need[i].var, v, len)) { if (n > need[i].upto) need[i].upto = n; return; }
    if (nneed < MAXNEED && len < 48) { memcpy(need[nneed].var, v, len); need[nneed].var[len] = 0; need[nneed++].upto = n; }
}
/* the tests of one "if" line that fail now: needs into out; 0 when it cannot come true any more, or that cannot be told */
static int failing(const char *l, Need *out, int *no, int max) {
    const char *e = strchr(l, '\n'); if (!e) e = l + strlen(l);
    if (memchr(l, '|', e - l)) return 0;
    while (l < e && !strchr(" \t(", *l)) l++;                     /* past if, elseif */
    while (l < e) {
        while (l < e && strchr(" \t()&\r", *l)) l++;
        const char *v = l; while (l < e && !strchr(" \t()&=<>!\r", *l)) l++;
        int len = (int)(l - v); if (!len) break;
        while (l < e && (*l == ' ' || *l == '\t')) l++;
        char op[3] = { 0 }; int k = 0; while (l < e && k < 2 && strchr("=<>!", *l)) op[k++] = *l++;
        while (l < e && (*l == ' ' || *l == '\t')) l++;
        if (!k || l >= e || !(isdigit((u8)*l) || *l == '-')) return 0;
        int n = atoi(l), known = 1; while (l < e && !strchr(" \t()&\r", *l)) l++;
        int a = var(v, len, &known), ok = !strcmp(op, "=") || !strcmp(op, "==") ? a == n : !strcmp(op, ">") ? a > n : !strcmp(op, ">=") ? a >= n : !strcmp(op, "<") ? a < n : !strcmp(op, "<=") ? a <= n : a != n;
        if (!known) return 0; if (ok) continue;
        if (strchr("@#%", v[0]) || op[0] == '<' || op[0] == '!' || a > n || len > 47) return 0;
        if (*no < max) { memcpy(out[*no].var, v, len); out[*no].var[len] = 0; out[(*no)++].upto = op[0] == '>' && !op[1] ? n + 1 : n; }
    }
    return 1;
}
static int begun_only;                 /* only scenes of which something is done already */
static void add_failing(const Ev *e, int seed) {
    Need f[16]; int n = 0, begun = !seed || !begun_only || e->met;
    for (int i = 0; i < e->depth; i++) if (!e->fr[i].act && (!e->fr[i].plain || e->fr[i].unk || !failing(e->fr[i].text, f, &n, 16))) return;
    for (int i = 0, k = 1; i < n; i++) if (var(f[i].var, (int)strlen(f[i].var), &k) > 0) begun = 1;
    if (!begun) return;
    for (int i = 0; i < n; i++) add_need(f[i].var, (int)strlen(f[i].var), f[i].upto);
}

enum { MAXQ = 600 };
static char q[MAXQ][48]; static int prev[MAXQ], qs[MAXQ], qt;     /* the maps one can get to, nearest first; the map before; the script */
static int script_of(const char *map) { for (int i = 0; i < nscr; i++) if (!strcmp(scr[i].map, map)) return i; return -1; }
static void visit(const char *map, int from) {
    for (int j = 0; j < qt; j++) if (!strcmp(q[j], map)) return;
    int s = script_of(map); if (qt >= MAXQ || (s < 0 && from >= 0)) return;
    snprintf(q[qt], 48, "%s", map); qs[qt] = s; prev[qt++] = from;
}

typedef struct { int map, rank, talk; char sec[48]; float x, z; int placed; } Hit;      /* rank: see seek_scene; 0 = none */
typedef struct {
    int at, now; const u8 *rw; u32 rn; float px, pz;
    Hit best, side;            /* the scene to go to; a lesser one on the party's own map */
    int only_needs, from, to; float near; Hit step;
} Seek;
static int place(const Seek *s, const Ev *e, float *x, float *z) { return e->kind == 2 && s->rw && mm_rsw_pos(s->rw, s->rn, e->sec, (int)strlen(e->sec), x, z); }
static void set_hit(Hit *h, const Seek *s, const Ev *e, int rank, int placed, float x, float z) { h->map = s->at; h->rank = rank; h->talk = e->talk; snprintf(h->sec, sizeof h->sec, "%s", e->kind == 1 ? "" : e->sec); h->placed = placed; h->x = x; h->z = z; }
/* scenes: 5 of this chapter, with something of the story done that it asks for; 4 this chapter's, only "not played yet"; 3 an
   earlier chapter's; 1 of no chapter (or of one still to come). The way: the points of the world map */
static void seek_scene(const Ev *e, void *ud) {
    Seek *s = ud; if (e->set || !e->on || strstr(e->sec, "\xc5\xd7\xbd\xba\xc6\xae")) return;
    if (e->point) { char to[48]; if (world_map(e->point, to, sizeof to)) visit(to, s->at); return; }
    int rank = e->main == s->now ? e->met ? 5 : 4 : e->main && e->main < s->now ? 3 : 1; float x = 0, z = 0; int pl = 0;
    if (s->at == 0) {                                    /* here: only what stands at a place; entering is done */
        if (!(pl = place(s, e, &x, &z))) return;
        if (rank == 1 && !s->side.rank) set_hit(&s->side, s, e, 1, 1, x, z);
    }
    if (rank > s->best.rank) set_hit(&s->best, s, e, rank, pl, x, z);
}
static void seek_needs(const Ev *e, void *ud) { Seek *s = ud; if (e->main == s->now && !e->set && !e->on) add_failing(e, 1); }
static void seek_step(const Ev *e, void *ud) {
    Seek *s = ud; if (!e->set || strstr(e->sec, "\xc5\xd7\xbd\xba\xc6\xae")) return;      /* "테스트": left over from its making */
    for (int i = s->from; i < s->to; i++) if (!strcmp(need[i].var, e->set->var)) {
        int k = 1, a = var(e->set->var, (int)strlen(e->set->var), &k), v = e->set->inc ? a + e->set->n : e->set->n;
        if (v <= a || a >= need[i].upto || (!e->set->inc && v > need[i].upto)) return;
        if (!e->on) { add_failing(e, 0); return; }
        float x = 0, z = 0; int pl = s->at == 0 && place(s, e, &x, &z); if (s->at == 0 && !pl) return;
        float d = (x - s->px) * (x - s->px) + (z - s->pz) * (z - s->pz);
        if (!s->step.rank || (s->at == 0 && s->step.map == 0 && d < s->near)) { set_hit(&s->step, s, e, 2, pl, x, z); s->near = d; }
        return;
    }
}

static char goal[48], goal_who[48]; static int goal_kind, goal_shown;     /* the map the last search was led to, "" = none; whom to talk to; 0 other, 1 main story, 2 something to do first; with a mark */
static float side_x, side_z; static int side_on;
/* the way out of this map to another, from many doors the right one: the one that comes out nearest to the goal (an inside
   map holds all the houses of a town, each with a door of its own), or else the one nearest to the party */
static int way_out(const char *from, const char *to, const u8 *rw, u32 rn, float px, float pz, const char *sec, float *qx, float *qz, char *name, int nn) {
    float gx = 0, gz = 0, best = 0; int aim = 0, found = 0;
    if (sec && sec[0] && strcmp(from, to)) { char p[80]; snprintf(p, sizeof p, "data/%s.rsw", to); u32 n = 0; u8 *w = mm_pak_load(p, &n); if (w) { aim = mm_rsw_pos(w, n, sec, (int)strlen(sec), &gx, &gz); free(w); } }
    for (int k = 0; k < nlinks; k++) {
        Link *l = &links[k]; float x, z; if (strcmp(l->from, from) || (to[0] && strcmp(l->to, to)) || !mm_rsw_pos(rw, rn, l->trig, (int)strlen(l->trig), &x, &z)) continue;
        float ax = aim && l->at ? l->x - gx : x - px, az = aim && l->at ? l->z - gz : z - pz, d = ax * ax + az * az + (aim && !l->at ? 1e8f : 0);
        if (!mm_reached(x, z)) d += 1e9f;
        if (!found || d < best) { found = 1; best = d; *qx = x; *qz = z; snprintf(name, nn, "%s", l->trig); }
    }
    return found;
}
/* the quest mark for the party on map cur at (px, pz): 1 and its place and name, or 0 */
int quest_find(const char *cur, const u8 *rw, u32 rn, float px, float pz, float *qx, float *qz, char *name, int nn) {
    /* the scripts are read once, away from the screen's thread: until then, ask again later */
    if (!scr_tried) { scr_tried = 1; pthread_t t; if (pthread_create(&t, NULL, loader, NULL)) loader(NULL); else pthread_detach(t); }
    if (!__atomic_load_n(&scr_ready, __ATOMIC_ACQUIRE)) return -1;
    goal[0] = goal_who[0] = 0; goal_kind = goal_shown = side_on = 0; if (!nscr) return 0;
    char lc[48]; snprintf(lc, sizeof lc, "%s", cur); lower(lc);
    static Seek s; memset(&s, 0, sizeof s); s.now = chapter(); s.rw = rw; s.rn = rn; s.px = px; s.pz = pz;
    /* every map one can get to, breadth first over the ways out, and the scenes that wait there: nearest of the best kind */
    qt = 0; visit(lc, -1); if (qs[0] < 0) return 0;
    for (s.at = 0; s.at < qt; s.at++) {
        scan(scr[qs[s.at]].text, 0, seek_scene, &s);
        for (int k = 0; k < nlinks; k++) if (!links[k].world && !strcmp(links[k].from, q[s.at])) visit(links[k].to, s.at);
    }
    Hit h = s.best;
    if (h.rank < 5) {                                    /* nothing sure: what has to be done before the next one */
        for (begun_only = 1; begun_only >= 0 && !s.step.rank; begun_only--) {
        nneed = 0; s.from = s.to = 0; for (s.at = 0; s.at < qt; s.at++) scan(scr[qs[s.at]].text, 1, seek_needs, &s);
        for (int round = 0; round < 8 && s.from < nneed && !s.step.rank; round++) {
            s.to = nneed; for (s.at = 0; s.at < qt; s.at++) scan(scr[qs[s.at]].text, 1, seek_step, &s);
            s.from = s.to;
        }
        }
        if (s.step.rank) h = s.step;
    }
    if (s.side.rank && h.rank > 1) { side_on = 1; side_x = s.side.x; side_z = s.side.z; }
    if (!h.rank) return 0;
    if (h.rank == 1 && s.side.rank) h = s.side;
    goal_kind = h.rank >= 3 ? 1 : h.rank == 2 ? 2 : 0; snprintf(goal, sizeof goal, "%s", q[h.map]);
    if (h.talk && !strpbrk(h.sec, "0123456789 \\")) snprintf(goal_who, sizeof goal_who, "%s", h.sec);
    emu_log("quest: %s, %s", goal, h.sec[0] ? h.sec : "on entering");
    /* in another house of this inside map: out of this one first */
    if (h.map == 0 && strstr(lc, "_inter") && !mm_reached(h.x, h.z) && way_out(lc, "", rw, rn, px, pz, NULL, qx, qz, name, nn)) return goal_shown = 1;
    if (h.map == 0) { *qx = h.x; *qz = h.z; snprintf(name, nn, "%s", h.sec); return goal_shown = 1; }
    /* back to the first step: the way out of this map */
    int st = h.map; while (prev[st] > 0) st = prev[st];
    if (rw && way_out(lc, q[st], rw, rn, px, pz, st == h.map ? h.sec : NULL, qx, qz, name, nn)) return goal_shown = 1;
    return 0;
}
/* a scene of no chapter on this map, besides the mark */
int quest_side(float *x, float *z) { *x = side_x; *z = side_z; return side_on; }
/* the journal, as lines: "C <chapter>", "H <map>" where the party is, "G <map> <0 other, 1 main story, 2 something
   to do first> <1 = marked> <whom to talk to>" where the next event waits, and one
   "D <chapter> <episode> <map>" for each finished part of the main story. Only "W" while the scripts are being read.
   Called after quest_find, with the variables read */
int quest_journal(const char *cur, char *out, int cap) {
    if (!__atomic_load_n(&scr_ready, __ATOMIC_ACQUIRE)) return snprintf(out, cap, "W\n");
    int n = snprintf(out, cap, "C %d\nH %s\n", chapter(), cur), known = 1; if (goal[0]) n += snprintf(out + n, cap - n, "G %s %d %d %s\n", goal, goal_kind, goal_shown, goal_who);
    for (int i = 0; i < nscenes && n < cap - 80; i++) {
        Scene *s = &scenes[i]; if (var(s->var, (int)strlen(s->var), &known) < s->n) continue;
        n += snprintf(out + n, cap - n, "D %d %d %s\n", s->ch, s->ep, s->map);
    }
    return n;
}
int quest_goal_kind(void) { return goal_kind; }
int quest_flag(const char *n) { int known = 1; return var(n, (int)strlen(n), &known); }
