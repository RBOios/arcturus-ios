/* Where the story goes on: the one place for the minimap's quest mark.

   The game keeps its script variables in a std::map<std::string, int> (MSVC6): the head node pointer is at 0x91C810
   and the count at 0x91C818; a node is { left, parent, right, (allocator), text, length, capacity, value, colour }
   and the shared nil node has no links. A variable never set reads 0.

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

/* ---- the game's variables ---- */
#define VAR_HEAD 0x91C810u
typedef struct { char name[48]; int v; } Var;
static Var vars[1024]; static int nvars;
static void walk(u32 x, int depth) {
    if (!gok(x, 0x24) || depth > 64 || nvars >= 1024) return;
    if (!rd32(x) && !rd32(x + 4) && !rd32(x + 8)) return;        /* nil */
    walk(rd32(x), depth + 1);
    u32 p = rd32(x + 0x10), n = rd32(x + 0x14);
    if (n && n < 48 && gok(p, n)) { Var *v = &vars[nvars++]; memcpy(v->name, M + p, n); v->name[n] = 0; v->v = (int)rd32(x + 0x1C); }
    walk(rd32(x + 8), depth + 1);
}
/* reads the variables; returns a hash that changes when any of them does */
u32 quest_read_vars(void) {
    nvars = 0; u32 h = rd32(VAR_HEAD);
    if (gok(h, 0x24)) walk(rd32(h + 4), 0);
    u32 k = 2166136261u;
    for (int i = 0; i < nvars; i++) { for (const char *c = vars[i].name; *c; c++) k = (k ^ (u8)*c) * 16777619u; k = (k ^ (u32)vars[i].v) * 16777619u; }
    return k ^ (u32)nvars;
}
static int var(const char *n, int len, int *known) {
    if (n[0] == '@') { *known = 0; return 0; }                    /* party members and the like: not in the table */
    for (int i = 0; i < nvars; i++) if ((int)strlen(vars[i].name) == len && !memcmp(vars[i].name, n, len)) return vars[i].v;
    return 0;
}

/* ---- conditions: (a = 1) & (b = 0) | c > 2 ---- */
typedef struct { const char *s; int known, flag; } Ex;
static void sp(Ex *e) { while (*e->s == ' ' || *e->s == '\t') e->s++; }
static int ex_or(Ex *e);
static int ex_atom(Ex *e) {
    sp(e);
    if (*e->s == '(') { e->s++; int v = ex_or(e); sp(e); if (*e->s == ')') e->s++; return v; }
    const char *n = e->s; while (*e->s && !strchr(" \t=<>!()&|\r", *e->s)) e->s++;
    int len = (int)(e->s - n); if (!len) { e->known = 0; return 0; }
    int a = isdigit((u8)n[0]) || n[0] == '-' ? atoi(n) : var(n, len, &e->known);
    if (!(isdigit((u8)n[0]) || n[0] == '-') && !(len >= 4 && !memcmp(n, "\xc7\xec\xb4\xf5", 4))) e->flag = 1;   /* not a "헤더…" (place name) flag */
    sp(e);
    char op[3] = { 0 }; int k = 0; while (k < 2 && strchr("=<>!", *e->s)) op[k++] = *e->s++;
    if (!k) return a != 0;
    sp(e); const char *m = e->s; while (*e->s && !strchr(" \t()&|\r", *e->s)) e->s++;
    int ml = (int)(e->s - m), b = ml && (isdigit((u8)m[0]) || m[0] == '-') ? atoi(m) : var(m, ml, &e->known);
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
typedef struct { char from[48], to[48], trig[48]; } Link;
static Link *links; static int nlinks;

static int is_cmd(const char *l, const char *w) { size_t n = strlen(w); return !strncasecmp(l, w, n) && (!l[n] || l[n] == ' ' || l[n] == '\t' || l[n] == '\r'); }
static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }

static void load_scripts(void) {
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
            else if (in && (is_cmd(l, "moveto") || is_cmd(l, "callmap"))) {
                char to[48] = ""; if (sscanf(l + (l[0] == 'm' || l[0] == 'M' ? 6 : 7), "%47s", to) == 1) {
                    lower(to);
                    if (strcmp(to, s->map)) { if (nlinks % 256 == 0) { Link *nl = realloc(links, (nlinks + 256) * sizeof *links); if (!nl) break; links = nl; } Link *k = &links[nlinks++]; snprintf(k->from, 48, "%s", s->map); snprintf(k->to, 48, "%s", to); snprintf(k->trig, 48, "%s", sec); }
                }
            }
            l = e ? e + 1 : NULL;
        }
    }
    emu_log("quest: %d scripts, %d links", nscr, nlinks);
    __atomic_store_n(&scr_ready, 1, __ATOMIC_RELEASE);
}
static void *loader(void *a) { (void)a; load_scripts(); return NULL; }

/* the first story scene waiting in a script: section name into sec ("" = on entering), 1 if there is one */
static int pending(const char *text, char *sec, int secn) {
    char cur[48] = ""; int kind = 0;          /* 0 none, 1 init, 2 a place, 3 battle (skipped) */
    int act[32], taken[32], gated[32], unk[32], depth = 0;
    for (const char *l = text; l && *l; ) {
        const char *e = strchr(l, '\n'); int len = e ? (int)(e - l) : (int)strlen(l);
        while (len && (*l == ' ' || *l == '\t')) { l++; len--; }
        char line[256]; if (len > 255) len = 255; memcpy(line, l, len); line[len] = 0;
        for (char *c = line; *c; c++) if (*c == '\r') *c = 0;
        const char *cc = strstr(line, "::");
        if (cc && line[0] != '/') {
            int k = (int)(cc - line); if (k > 47) k = 47; memcpy(cur, line, k); cur[k] = 0;
            kind = !strncasecmp(cc + 2, "Init", 4) ? 1 : !strncasecmp(cc + 2, "Battle", 6) || !strncasecmp(cc + 2, "Leave", 5) ? 3 : 2;
            depth = 0;
        } else if (kind && kind != 3 && line[0] != '/') {
            int on = 1, g = 0; for (int i = 0; i < depth; i++) { on = on && act[i]; g = g || gated[i]; }
            if (is_cmd(line, "if") || !strncasecmp(line, "if(", 3)) {
                Ex x = { line + 2, 1, 0 }; int v = ex_or(&x);
                if (depth < 32) { act[depth] = x.known && v; taken[depth] = act[depth]; gated[depth] = x.flag; unk[depth] = !x.known; depth++; }
            } else if (is_cmd(line, "elseif") || !strncasecmp(line, "elseif(", 7)) {
                if (depth) { Ex x = { line + 6, 1, 0 }; int v = ex_or(&x); act[depth - 1] = !unk[depth - 1] && !taken[depth - 1] && x.known && v; taken[depth - 1] |= act[depth - 1]; gated[depth - 1] = x.flag; unk[depth - 1] |= !x.known; }
            } else if (is_cmd(line, "else")) {
                if (depth) { act[depth - 1] = !unk[depth - 1] && !taken[depth - 1]; taken[depth - 1] = 1; }   /* an unknown test leaves both ways unknown */
            } else if (is_cmd(line, "endif")) {
                if (depth) depth--;
            } else if (on && g && (is_cmd(line, "macro") || is_cmd(line, "lockplay"))) {
                snprintf(sec, secn, "%s", kind == 1 ? "" : cur); return 1;
            } else if (on && is_cmd(line, "return") && depth == 0) {
                /* end of a section's straight part */
            }
        }
        l = e ? e + 1 : NULL;
    }
    return 0;
}

/* the quest mark for the party on map cur at (px, pz): 1 and its place and name, or 0 */
int quest_find(const char *cur, const u8 *rw, u32 rn, float px, float pz, float *qx, float *qz, char *name, int nn) {
    /* the scripts are read once, away from the screen's thread: until then, ask again later */
    if (!scr_tried) { scr_tried = 1; pthread_t t; if (pthread_create(&t, NULL, loader, NULL)) load_scripts(); else pthread_detach(t); }
    if (!__atomic_load_n(&scr_ready, __ATOMIC_ACQUIRE)) return -1;
    if (!nscr) return 0;
    char lc[48]; snprintf(lc, sizeof lc, "%s", cur); lower(lc);
    /* 1. a scene waiting at a place on this map */
    for (int i = 0; i < nscr; i++) if (!strcmp(scr[i].map, lc)) {
        char sec[48];
        if (pending(scr[i].text, sec, sizeof sec) && sec[0] && rw && mm_rsw_pos(rw, rn, sec, (int)strlen(sec), qx, qz)) { snprintf(name, nn, "%s", sec); return 1; }
        break;
    }
    /* 2. the way out towards the nearest map with a scene waiting (breadth first over the links) */
    enum { MAXQ = 400 };
    static char q[MAXQ][48]; static int prev[MAXQ];
    int qh = 0, qt = 0; snprintf(q[qt], 48, "%s", lc); prev[qt++] = -1;
    while (qh < qt) {
        int at = qh++;
        if (at) for (int i = 0; i < nscr; i++) if (!strcmp(scr[i].map, q[at])) {
            char sec[48];
            if (pending(scr[i].text, sec, sizeof sec)) {
                /* back to the first step: the link out of this map */
                int s = at; while (prev[s] > 0) s = prev[s];
                for (int k = 0; k < nlinks; k++) if (!strcmp(links[k].from, lc) && !strcmp(links[k].to, q[s]) && rw && mm_rsw_pos(rw, rn, links[k].trig, (int)strlen(links[k].trig), qx, qz)) {
                    snprintf(name, nn, "%s", links[k].trig); (void)px; (void)pz;
                    emu_log("quest: towards %s (%s), %d steps", q[at], sec[0] ? "a place" : "on entering", (int)(at ? 1 : 0)); return 1;
                }
                return 0;
            }
            break;
        }
        for (int k = 0; k < nlinks && qt < MAXQ; k++) if (!strcmp(links[k].from, q[at])) {
            int seen = 0; for (int j = 0; j < qt && !seen; j++) seen = !strcmp(q[j], links[k].to);
            if (!seen) { snprintf(q[qt], 48, "%s", links[k].to); prev[qt++] = at; }
        }
    }
    return 0;
}
