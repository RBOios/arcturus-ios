/* HLE core: thunks, dispatch, nested calls, guest heap, PE module loader */
#include "emu.h"
#include "vfs.h"
#include "state.h"
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>

u8 *M;
EmuConfig cfg;
int log_api;

typedef struct { char dll[16]; char name[48]; int nargs; hle_fn fn; u32 count; } Thunk;
static Thunk thunks[MAX_THUNKS];
static int nthunks;
u32 hle_magic_ret;
int hle_depth;
static u32 cur_esp0, cur_ret, cur_nargs, cur_thunk_eip;
static int cur_mode;     /* 0 normal, 1 retry, 2 handled */
static int magic_hit;

u32 hle_thunk_addr(int id) { return THUNK_BASE + (u32)id * 4; }

static int find_thunk(const char *dll, const char *name) {
    for (int i = 0; i < nthunks; i++) if (!strcmp(thunks[i].name, name) && !strcasecmp(thunks[i].dll, dll)) return i;
    return -1;
}
int hle_register(const char *dll, const char *name, int nargs, hle_fn fn) {
    int id = find_thunk(dll, name);
    if (id < 0) {
        if (nthunks >= MAX_THUNKS) { emu_log("too many thunks"); return 0; }
        id = nthunks++;
        snprintf(thunks[id].dll, sizeof thunks[id].dll, "%s", dll);
        snprintf(thunks[id].name, sizeof thunks[id].name, "%s", name);
    }
    thunks[id].nargs = nargs; thunks[id].fn = fn;
    u32 a = hle_thunk_addr(id);
    M[a] = 0xF1; M[a + 1] = (u8)id; M[a + 2] = (u8)(id >> 8); M[a + 3] = 0xC3;
    return id;
}
static void dll_base(const char *dll, char *d, int n) { snprintf(d, n, "%s", dll); char *dot = strrchr(d, '.'); if (dot) *dot = 0; }
u32 hle_lookup(const char *dll, const char *name) {
    char d[32]; dll_base(dll, d, sizeof d);
    int i = find_thunk(d, name);
    return i < 0 ? 0 : hle_thunk_addr(i);
}
static void unknown_api(void) { Thunk *t = &thunks[(cur_thunk_eip - THUNK_BASE) / 4]; cpu_halt("unimplemented API %s!%s (ret %s)", t->dll, t->name, mod_describe(rd32(cur_esp0))); }

const char *hle_cur_name(void) { return thunks[(cur_thunk_eip - THUNK_BASE) / 4].name; }
void hle_ret(u32 v) { cur_ret = v; }
void hle_retry(void) { cur_mode = 1; }
void hle_continue(u32 eip) { C.eip = eip; cur_mode = 2; }        /* go on in guest code; the registers are as the handler left them */
void hle_tailcall(u32 target, int n, const u32 *args) {
    u32 ret = rd32(cur_esp0), esp_after = cur_esp0 + 4 + 4 * cur_nargs, tmp[16];
    for (int i = 0; i < n && i < 16; i++) tmp[i] = args[i];
    u32 ne = esp_after - 4 * (u32)(n + 1);
    wr32(ne, ret);
    for (int i = 0; i < n; i++) wr32(ne + 4 + 4 * i, tmp[i]);
    C.r[ESP] = ne; C.eip = target; cur_mode = 2;
}
u32 guest_alloca(u32 size) { C.r[ESP] -= (size + 15) & ~15u; return C.r[ESP]; }

void emu_service_pause(void);

u32 guest_call(u32 target, int n, const u32 *args) {
    u32 s_esp0 = cur_esp0, s_ret = cur_ret, s_nargs = cur_nargs, s_teip = cur_thunk_eip; int s_mode = cur_mode;
    u32 save_eip = C.eip, save[8]; memcpy(save, C.r, sizeof save);
    for (int i = n - 1; i >= 0; i--) push32(args[i]);
    push32(hle_magic_ret);
    C.eip = target;
    hle_depth++;
    for (;;) {
        cpu_exec();
        if (magic_hit || cpu_halted) break;
        emu_service_pause();
    }
    magic_hit = 0;
    hle_depth--;
    u32 r = C.r[EAX];
    memcpy(C.r, save, sizeof save); C.eip = save_eip;
    cur_esp0 = s_esp0; cur_ret = s_ret; cur_nargs = s_nargs; cur_mode = s_mode; cur_thunk_eip = s_teip;
    return r;
}
static void magic_return(void) { magic_hit = 1; cpu_stop = 1; cur_mode = 2; }

void hle_clear_magic(void) { magic_hit = 0; }
void hle_dispatch(u32 id) {
    cur_thunk_eip = C.eip - 3;
    if (id >= (u32)nthunks) { cpu_halt("bad thunk %u", id); return; }
    Thunk *t = &thunks[id]; t->count++;
    if (t->fn == magic_return) { magic_return(); return; }
    if (hle_depth == 0 && state_pending()) {
        C.eip = cur_thunk_eip;
        int loaded = state_service();
        if (emu_pause_req) cpu_stop = 1;
        if (loaded) return;
        C.eip = cur_thunk_eip + 3;
    }
    cur_esp0 = C.r[ESP]; cur_ret = 0; cur_nargs = (u32)t->nargs; cur_mode = 0;
    if (log_api) emu_log("API %s!%s(%x,%x,%x,%x) ret=%s", t->dll, t->name, ARG(0), ARG(1), ARG(2), ARG(3), mod_describe(rd32(cur_esp0)));
    t->fn();
    if (cpu_halted || cur_mode == 2) return;
    if (cur_mode == 1) { C.r[ESP] = cur_esp0; C.eip = cur_thunk_eip; return; }
    C.r[EAX] = cur_ret;
    C.eip = rd32(cur_esp0);
    C.r[ESP] = cur_esp0 + 4 + 4 * cur_nargs;
}
void hle_dump_counts(void) {
    for (int i = 0; i < nthunks; i++) if (thunks[i].count > 200) emu_log("  %8u %s!%s", thunks[i].count, thunks[i].dll, thunks[i].name);
}

/* ---------------- logging ---------------- */
void (*emu_log_sink)(const char *);
void emu_log(const char *fmt, ...) {
    char buf[2400]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (emu_log_sink) emu_log_sink(buf); else { fputs(buf, stderr); fputc('\n', stderr); }
}

/* ---------------- guest strings ---------------- */
int gstrlen(u32 a) { if (!a) return 0; int n = 0; while (a + n < MEM_SIZE && M[a + n]) n++; return n; }
const char *gstr(u32 a) { return (a >= 0x10000 && a < MEM_SIZE) ? (const char *)M + a : ""; }
void gstrcpy_out(u32 dst, const char *s) { if (!dst) return; size_t l = strlen(s); if (gok(dst, (u32)l + 1)) memcpy(M + dst, s, l + 1); }

/* ---------------- guest heap (segregated free lists, all metadata in guest memory) ---------------- */
typedef struct { u32 top, last_size, obj_top, bins[64]; } HeapState;
#define HS ((HeapState *)(M + KDATA_ADDR))
#define BSZ(h) (rd32(h) & ~15u)
#define BUSED(h) (rd32(h) & 1u)
static int bin_of(u32 sz) { if (sz < 512) return (int)(sz >> 4); int l = 31 - __builtin_clz(sz); int b = 32 + (l - 9) * 2 + (int)((sz >> (l - 1)) & 1); return b > 63 ? 63 : b; }
static void bin_add(u32 h) { u32 *b = &HS->bins[bin_of(BSZ(h))]; wr32(h + 8, *b); wr32(h + 12, 0); if (*b) wr32(*b + 12, h); *b = h; }
static void bin_del(u32 h) { u32 n = rd32(h + 8), p = rd32(h + 12); if (p) wr32(p + 8, n); else HS->bins[bin_of(BSZ(h))] = n; if (n) wr32(n + 12, p); }
static void set_next_prev(u32 h, u32 sz) { if (h + sz < HS->top) wr32(h + sz + 4, sz); else HS->last_size = sz; }

static void heap_init(void) { memset(HS, 0, sizeof(HeapState)); HS->top = HEAP_LO + 8; HS->obj_top = OBJ_BASE; }

/* Always cleared: the game leaves members unset (the field's "show a picture" switch at +0x99C for one) and stops when a reused block
   gives them a value. */
u32 gheap_alloc(u32 size, int zero) {
    zero = 1;
    if (size > 0x0B000000u) return 0;
    u32 need = (size + 8 + 15) & ~15u; if (need < 32) need = 32;
    for (int b = bin_of(need); b < 64; b++) {
        int guard = 0;
        for (u32 h = HS->bins[b]; h; h = rd32(h + 8)) {
            u32 sz = BSZ(h);
            if (sz < need) { if (++guard > 400) break; continue; }
            bin_del(h);
            if (sz - need >= 32) {
                u32 nb = h + need; wr32(nb, sz - need); wr32(nb + 4, need); set_next_prev(nb, sz - need); bin_add(nb); sz = need;
            }
            wr32(h, sz | 1);
            if (zero) memset(M + h + 8, 0, sz - 8);
            return h + 8;
        }
    }
    u32 h = HS->top;
    if (h + need >= HEAP_HI) { emu_log("guest heap exhausted (%u)", size); return 0; }
    wr32(h, need | 1); wr32(h + 4, HS->last_size); HS->last_size = need; HS->top = h + need;
    if (zero) memset(M + h + 8, 0, need - 8);
    return h + 8;
}
static int heap_ok(u32 p) { return p >= HEAP_LO + 16 && p < HS->top && !(p & 15); }
u32 gheap_size(u32 p) { return heap_ok(p) && BUSED(p - 8) ? BSZ(p - 8) - 8 : 0; }
void gheap_free(u32 p) {
    if (!heap_ok(p)) return;
    u32 h = p - 8; if (!BUSED(h)) return;
    u32 sz = BSZ(h), nx = h + sz, ps = rd32(h + 4);
    if (nx < HS->top && !BUSED(nx)) { bin_del(nx); sz += BSZ(nx); }
    if (ps && !BUSED(h - ps)) { h -= ps; bin_del(h); sz += ps; }
    if (h + sz >= HS->top) { HS->last_size = rd32(h + 4); HS->top = h; return; }
    wr32(h, sz); set_next_prev(h, sz); bin_add(h);
}
u32 gheap_realloc(u32 p, u32 size) {
    if (!p) return gheap_alloc(size, 0);
    u32 old = gheap_size(p); if (old >= size) return p;
    u32 n = gheap_alloc(size, 0); if (!n) return 0;
    memcpy(M + n, M + p, old); gheap_free(p); return n;
}
u32 obj_alloc(u32 size) {
    u32 a = HS->obj_top; HS->obj_top += (size + 63) & ~63u;
    if (HS->obj_top > OBJ_HI) { cpu_halt("obj area exhausted"); return 0; }
    memset(M + a, 0, size); return a;
}

/* ---------------- modules ---------------- */
#define MAX_MOD 96
static Module mods[MAX_MOD]; static u32 mods_top;
static const char *syslibs[] = { "kernel32", "user32", "gdi32", "winmm", "advapi32", "shell32", "ole32", "oleaut32", "comctl32", "comdlg32", "winspool", "msvfw32", "msacm32", "ddraw", "dsound", "dinput", "oledlg", "olepro32", "avifil32", "d3dim", "d3dim700", 0 };

static void base_name(const char *path, char *out, int n) {
    const char *b = path; for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    snprintf(out, n, "%s", b); for (char *p = out; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
}
void mod_init(void) {
    memset(mods, 0, sizeof mods); mods_top = MODS_LO;
    state_register("mods", mods, sizeof mods); state_register("modtop", &mods_top, sizeof mods_top);
}
Module *mod_by_addr(u32 a) { for (int i = 0; i < MAX_MOD; i++) if (mods[i].used && a >= mods[i].base && a < mods[i].base + mods[i].size) return &mods[i]; return NULL; }
Module *mod_by_name(const char *name) {
    char n[64]; base_name(name, n, sizeof n);
    for (int i = 0; i < MAX_MOD; i++) if (mods[i].used && !strcmp(mods[i].name, n)) return &mods[i];
    char n2[70]; snprintf(n2, sizeof n2, "%s.dll", n);
    for (int i = 0; i < MAX_MOD; i++) if (mods[i].used && !strcmp(mods[i].name, n2)) return &mods[i];
    return NULL;
}
const char *mod_describe(u32 a) {
    static char b[32][64]; static int k; char *o = b[k++ & 31]; Module *m = mod_by_addr(a);
    if (m) snprintf(o, 64, "%s+%x", m->name, a - m->base);
    else if (a >= THUNK_BASE && a < THUNK_BASE + MAX_THUNKS * 4) snprintf(o, 64, "thunk:%s", thunks[(a - THUNK_BASE) / 4].name);
    else snprintf(o, 64, "%08x", a);
    return o;
}
static Module *new_mod(const char *name) {
    for (int i = 0; i < MAX_MOD; i++) if (!mods[i].used) { memset(&mods[i], 0, sizeof(Module)); mods[i].used = 1; snprintf(mods[i].name, sizeof mods[i].name, "%s", name); return &mods[i]; }
    cpu_halt("too many modules"); return NULL;
}
/* pseudo modules implemented natively */
static const char *hle_mod_class(const char *n) {
    (void)n;
    return NULL;
}
static int map_image(Module *m, const u8 *d, u32 size, int first) {
    u32 pe = *(const u32 *)(d + 0x3c); const u8 *opt = d + pe + 24;
    u16 nsec = *(const u16 *)(d + pe + 6), optsz = *(const u16 *)(d + pe + 20);
    u32 pref = *(const u32 *)(opt + 28), imgsize = *(const u32 *)(opt + 56), hdr = *(const u32 *)(opt + 60);
    u32 base = m->base;
    (void)first;
    memset(M + base, 0, imgsize);
    memcpy(M + base, d, hdr < size ? hdr : size);
    const u8 *sec = opt + optsz;
    for (int i = 0; i < nsec; i++, sec += 40) {
        u32 vsz = *(const u32 *)(sec + 8), va = *(const u32 *)(sec + 12), rsz = *(const u32 *)(sec + 16), rp = *(const u32 *)(sec + 20);
        u32 vpage = (vsz + 0xfff) & ~0xfffu, n = (!vsz || rsz < vpage) ? rsz : vpage;
        if (rp > size) continue;
        if (rp + n > size) n = size - rp;
        memcpy(M + base + va, d + rp, n);
    }
    if (base != pref) {
        u32 rr = *(const u32 *)(opt + 136), rs = *(const u32 *)(opt + 140), delta = base - pref;
        if (!rr) { emu_log("%s has no relocations", m->name); return 0; }
        for (u32 o = 0; o + 8 <= rs; ) {
            u32 pg = rd32(base + rr + o), bs = rd32(base + rr + o + 4); if (bs < 8) break;
            for (u32 k = 8; k < bs; k += 2) { u16 e = rd16(base + rr + o + k); if ((e >> 12) == 3) { u32 a = base + pg + (e & 0xfff); wr32(a, rd32(a) + delta); } }
            o += bs;
        }
    }
    u32 imp = *(const u32 *)(opt + 104);
    if (imp) for (u32 desc = base + imp; rd32(desc + 12); desc += 20) {
        const char *dll = gstr(base + rd32(desc + 12));
        u32 lookup = rd32(desc) ? rd32(desc) : rd32(desc + 16), iat = base + rd32(desc + 16);
        char db[32]; dll_base(dll, db, sizeof db);
        /* Arcturus_Win_261208: the DOOGIE launcher rewrote ArcExe's ADVAPI32 import (RegOpenKeyExA,
           RegQueryValueExA, RegCloseKey) to its ARCREG32.dll shim; bind those to our registry HLE */
        if (!strcasecmp(db, "arcreg32")) snprintf(db, sizeof db, "ADVAPI32");
        for (u32 k = 0; ; k++) {
            u32 ent = rd32(base + lookup + 4 * k); if (!ent) break;
            char nm[64];
            if (ent & 0x80000000u) snprintf(nm, sizeof nm, "#%u", ent & 0xffff); else snprintf(nm, sizeof nm, "%s", gstr(base + ent + 2));
            int t = find_thunk(db, nm); if (t < 0) t = hle_register(db, nm, 0, unknown_api);
            wr32(iat + 4 * k, hle_thunk_addr(t));
        }
    }
    m->size = imgsize; m->entry = *(const u32 *)(opt + 16); m->exp_rva = *(const u32 *)(opt + 96); m->res_rva = *(const u32 *)(opt + 112);
    return 1;
}
u32 mod_load(const char *path) {
    char n[64]; base_name(path, n, sizeof n);
    if (!strchr(n, '.')) strcat(n, ".dll");
    Module *m = mod_by_name(n);
    if (m && m->refs > 0) { m->refs++; return m->base; }
    if (!m) {
        char b[64]; dll_base(n, b, sizeof b);
        for (int i = 0; syslibs[i]; i++) if (!strcmp(b, syslibs[i])) {
            m = new_mod(n); m->hle = 1; m->refs = 1; m->base = 0x1FE00000u + (u32)(m - mods) * 0x1000; m->size = 0x1000; return m->base;
        }
        if (hle_mod_class(n)) { m = new_mod(n); m->hle = 1; m->refs = 1; m->base = 0x1FE00000u + (u32)(m - mods) * 0x1000; m->size = 0x1000; emu_log("native driver for %s", n); return m->base; }
    }
    if (m && m->hle) { m->refs = 1; return m->base; }
    char rel[300]; vfs_normalize(path, rel, sizeof rel);
    u8 *d; u32 sz;
    if (!vfs_load(rel, &d, &sz)) { emu_log("LoadLibrary(%s): not found", path); return 0; }
    u32 pe = sz > 0x40 ? *(u32 *)(d + 0x3c) : 0;
    if (sz < 0x200 || d[0] != 'M' || pe + 0x100 > sz || memcmp(d + pe, "PE\0\0", 4)) { free(d); emu_log("LoadLibrary(%s): bad image", path); return 0; }
    int first = !m;
    if (!m) {
        m = new_mod(n); u32 isz = *(u32 *)(d + pe + 24 + 56), pref = *(u32 *)(d + pe + 24 + 28);
        if (pref == EXE_BASE && strstr(n, ".exe")) m->base = EXE_BASE;
        else {
            m->base = mods_top; mods_top += (isz + 0xffff) & ~0xffffu;
            if (mods_top > MODS_HI) { cpu_halt("module space exhausted"); free(d); return 0; }
        }
    }
    int ok = map_image(m, d, sz, first); free(d);
    if (!ok) return 0;
    m->refs = 1;
    if (first) emu_log("module %s at %08x size %x entry %x", n, m->base, m->size, m->entry);
    if (m->entry && m->base != EXE_BASE) {
        u32 a[3] = { m->base, 1, 0 };
        if (!guest_call(m->base + m->entry, 3, a) && !cpu_halted) { emu_log("DllMain(%s) failed", n); }
    }
    return m->base;
}
void mod_free(u32 base) {
    Module *m = mod_by_addr(base);
    if (!m || m->refs <= 0) return;
    if (--m->refs == 0 && !m->hle && m->entry) { u32 a[3] = { m->base, 0, 0 }; guest_call(m->base + m->entry, 3, a); }
}
u32 mod_proc(u32 base, const char *name, u32 ord) {
    Module *m = mod_by_addr(base); if (!m) return 0;
    if (m->hle) {
        const char *cls = hle_mod_class(m->name); char b[32]; dll_base(m->name, b, sizeof b);
        u32 a = hle_lookup(cls ? cls : b, name);
        if (!a) emu_log("GetProcAddress(%s,%s) -> 0", m->name, name);
        return a;
    }
    if (!m->exp_rva) return 0;
    u32 e = m->base + m->exp_rva, nf = rd32(e + 20), nn = rd32(e + 24), af = m->base + rd32(e + 28), an = m->base + rd32(e + 32), ao = m->base + rd32(e + 36);
    if (!name) { u32 i = ord - rd32(e + 16); return i < nf ? m->base + rd32(af + 4 * i) : 0; }
    for (u32 i = 0; i < nn; i++) if (!strcmp(gstr(m->base + rd32(an + 4 * i)), name)) return m->base + rd32(af + 4 * rd16(ao + 2 * i));
    return 0;
}

static u32 res_child(u32 root, u32 dir, u32 id, int any) {
    u32 nn = rd16(dir + 12), ni = rd16(dir + 14), e = dir + 16;
    for (u32 i = 0; i < nn + ni; i++, e += 8) {
        u32 nm = rd32(e), off = rd32(e + 4); int hit = any;
        if (!hit && !(nm & 0x80000000u)) hit = id < 0x10000 && nm == id;
        else if (!hit && id >= 0x10000) {
            u32 s = root + (nm & 0x7fffffffu), l = rd16(s); const char *w = gstr(id); hit = strlen(w) == l;
            for (u32 k = 0; hit && k < l; k++) if (toupper((u8)w[k]) != toupper(rd16(s + 2 + 2 * k) & 0xff)) hit = 0;
        }
        if (hit) return off;
    }
    return 0;
}
u32 pe_find_resource(u32 mod, u32 type, u32 id, u32 *size) {
    Module *m = mod_by_addr(mod ? mod : EXE_BASE); if (!m || !m->res_rva) return 0;
    u32 root = m->base + m->res_rva, t, n, l;
    if (!((t = res_child(root, root, type, 0)) & 0x80000000u)) return 0;
    if (!((n = res_child(root, root + (t & 0x7fffffffu), id, 0)) & 0x80000000u)) return 0;
    if (!(l = res_child(root, root + (n & 0x7fffffffu), 0, 1))) return 0;
    l = root + (l & 0x7fffffffu);
    if (size) *size = rd32(l + 4);
    return m->base + rd32(l);
}

/* thunk addresses are baked into guest memory: after loading a state, re-order our table to match */
int hle_names_size(void) { return 4 + nthunks * 64; }
void hle_names_save(void *p) { u8 *o = p; memset(o, 0, hle_names_size()); memcpy(o, &nthunks, 4); for (int i = 0; i < nthunks; i++) { memcpy(o + 4 + 64 * i, thunks[i].dll, 16); memcpy(o + 20 + 64 * i, thunks[i].name, 48); } }
void hle_names_load(const void *p, int n) {
    const u8 *o = p; int cnt; memcpy(&cnt, o, 4); if (cnt < 0 || 4 + cnt * 64 > n || cnt > MAX_THUNKS) return;
    Thunk *t = calloc(MAX_THUNKS, sizeof(Thunk)); int k = cnt;
    for (int i = 0; i < cnt; i++) { char d[17] = "", nm[49] = ""; memcpy(d, o + 4 + 64 * i, 16); memcpy(nm, o + 20 + 64 * i, 48); int f = find_thunk(d, nm); if (f >= 0) { t[i] = thunks[f]; thunks[f].name[0] = 0; } else { snprintf(t[i].dll, 16, "%s", d); snprintf(t[i].name, 48, "%s", nm); t[i].fn = unknown_api; } }
    for (int i = 0; i < nthunks; i++) if (thunks[i].name[0] && k < MAX_THUNKS) t[k++] = thunks[i];
    memcpy(thunks, t, sizeof thunks); nthunks = k; free(t);
    for (int i = 0; i < nthunks; i++) { u32 a = hle_thunk_addr(i); M[a] = 0xF1; M[a + 1] = (u8)i; M[a + 2] = (u8)(i >> 8); M[a + 3] = 0xC3; }
}
void hle_init(void) {
    nthunks = 0; hle_depth = 0; magic_hit = 0;
    heap_init(); mod_init();
    hle_magic_ret = hle_thunk_addr(hle_register("HLE", "MagicReturn", 0, magic_return));
}
