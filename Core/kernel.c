/* KERNEL32 / ADVAPI32 */
#include "emu.h"
#include "vfs.h"
#include "state.h"
#include <stdlib.h>
#include <ctype.h>
#include <time.h>
#include <stdarg.h>

#define CMDLINE_ADDR (KDATA_ADDR + 0x1000)
#define ENV_ADDR     (KDATA_ADDR + 0x1200)
#define ENVW_ADDR    (KDATA_ADDR + 0x1300)
#define HEAP_HANDLE  0x00560000u
#define MAX_FILES 64
#define MAX_VA 128
#define GAMEDIR "C:\\ARCTURUS"

typedef struct { int used; char rel[200]; u32 pos; int write; } GFile;
typedef struct { u32 addr, size; int used; } VA;
typedef struct { int used; int idx; char pat[200]; } Find;
typedef struct { int used; char name[48]; } Atom;
typedef struct {
    GFile f[MAX_FILES]; VA va[MAX_VA]; int nva; u32 va_top; Find fd[8]; Atom at[64];
    u32 tls[128]; u8 tls_used[128]; u32 last_error; char cwd[200]; u32 ev[64]; int nev;
} KState;
static KState K;
static VFile *fh[MAX_FILES];

static int fidx(u32 h) { if (h < 0x100 || h >= 0x100 + MAX_FILES * 4 || (h & 3)) return -1; int i = (int)(h - 0x100) / 4; return K.f[i].used ? i : -1; }
static VFile *fhandle(int i) { if (!fh[i]) fh[i] = vfs_open(K.f[i].rel); return fh[i]; }
static void fdrop(int i) { if (fh[i]) { vfs_close(fh[i]); fh[i] = NULL; } }
static void fdrop_rel(const char *rel) { for (int i = 0; i < MAX_FILES; i++) if (fh[i] && !strcmp(K.f[i].rel, rel)) fdrop(i); }
static void post_load(void) { for (int i = 0; i < MAX_FILES; i++) fdrop(i); }
static void guest_rel(const char *name, char *rel, int n) {
    char t[500];
    if ((name[0] && name[1] == ':') || name[0] == '\\' || name[0] == '/') snprintf(t, sizeof t, "%s", name);
    else snprintf(t, sizeof t, "%s\\%s", K.cwd, name);
    vfs_normalize(t, rel, n);
}
void guest_rel_path(const char *name, char *rel, int n) { guest_rel(name, rel, n); }
#define ERR(e) (K.last_error = (e))

static void k_one(void) { hle_ret(1); }
static void k_zero(void) { hle_ret(0); }
static void k_GetVersion(void) { hle_ret(0x0A280105u); }            /* Windows XP 5.1.2600 */
static void k_GetVersionExA(void) { u32 p = ARG(0); wr32(p + 4, 5); wr32(p + 8, 1); wr32(p + 12, 2600); wr32(p + 16, 2); gstrcpy_out(p + 20, "Service Pack 3"); hle_ret(1); }
static void k_GetCommandLineA(void) { hle_ret(CMDLINE_ADDR); }
static void k_GetStartupInfoA(void) { u32 p = ARG(0); memset(M + p, 0, 68); wr32(p, 68); }
static void k_GetModuleHandleA(void) {
    if (!ARG(0)) { hle_ret(EXE_BASE); return; }
    Module *m = mod_by_name(gstr(ARG(0)));
    if (m && m->refs > 0) { hle_ret(m->base); return; }
    char b[64]; snprintf(b, sizeof b, "%s", gstr(ARG(0))); for (char *q = b; *q; q++) *q = (char)tolower(*q);
    if (!strncmp(b, "kernel32", 8) || !strncmp(b, "user32", 6) || !strncmp(b, "gdi32", 5)) { hle_ret(mod_load(b)); return; }
    ERR(126); hle_ret(0);
}
static void k_LoadLibraryA(void) { u32 b = mod_load(gstr(ARG(0))); if (!b) ERR(126); hle_ret(b); }
static void k_FreeLibrary(void) { mod_free(ARG(0)); hle_ret(1); }
static void k_GetProcAddress(void) { u32 n = ARG(1); u32 a = n < 0x10000 ? mod_proc(ARG(0), NULL, n) : mod_proc(ARG(0), gstr(n), 0); if (!a) ERR(127); hle_ret(a); }
static void k_GetModuleFileNameA(void) {
    Module *m = ARG(0) ? mod_by_addr(ARG(0)) : NULL; char p[200];
    if (!m || m->base == EXE_BASE) snprintf(p, sizeof p, GAMEDIR "\\ArcExe.exe"); else snprintf(p, sizeof p, GAMEDIR "\\%s", m->name);
    u32 buf = ARG(1), sz = ARG(2), l = (u32)strlen(p); if (l >= sz) l = sz ? sz - 1 : 0;
    if (sz) { memcpy(M + buf, p, l); M[buf + l] = 0; }
    hle_ret(l);
}
static void k_HeapCreate(void) { hle_ret(HEAP_HANDLE); }
static void k_HeapAlloc(void) { hle_ret(gheap_alloc(ARG(2), ARG(1) & 8)); }
static void k_HeapReAlloc(void) { u32 o = gheap_size(ARG(2)); u32 n = gheap_realloc(ARG(2), ARG(3)); if (n && (ARG(1) & 8) && ARG(3) > o) memset(M + n + o, 0, ARG(3) - o); hle_ret(n); }
static void k_HeapFree(void) { gheap_free(ARG(2)); hle_ret(1); }
static void k_HeapSize(void) { u32 s = gheap_size(ARG(2)); hle_ret(s ? s : 0xffffffffu); }

static void k_VirtualAlloc(void) {
    u32 addr = ARG(0), size = (ARG(1) + 0xfff) & ~0xfffu;
    if (addr) { hle_ret(addr & ~0xfffu); return; }
    u32 rs = (size + 0xffff) & ~0xffffu;
    for (int i = 0; i < K.nva; i++) if (!K.va[i].used && K.va[i].size >= rs && K.va[i].size <= rs * 2) { K.va[i].used = 1; memset(M + K.va[i].addr, 0, K.va[i].size); hle_ret(K.va[i].addr); return; }
    if (K.va_top + rs > VA_HI || K.nva >= MAX_VA) { emu_log("VirtualAlloc(%x) exhausted", size); hle_ret(0); return; }
    VA *v = &K.va[K.nva++]; v->addr = K.va_top; v->size = rs; v->used = 1; K.va_top += rs;
    memset(M + v->addr, 0, rs); hle_ret(v->addr);
}
static void k_VirtualFree(void) {
    if (ARG(2) & 0x8000) for (int i = 0; i < K.nva; i++) if (K.va[i].addr == ARG(0)) { K.va[i].used = 0; break; }
    hle_ret(1);
}
static void k_VirtualProtect(void) { if (ARG(3)) wr32(ARG(3), 4); hle_ret(1); }
/* Global/Local: handles are pointers */
static void k_GlobalAlloc(void) { hle_ret(gheap_alloc(ARG(1) ? ARG(1) : 1, (ARG(0) & 0x40) != 0)); }
static void k_GlobalFree(void) { gheap_free(ARG(0)); hle_ret(0); }
static void k_GlobalLock(void) { hle_ret(ARG(0)); }
static void k_GlobalReAlloc(void) {
    if (ARG(2) & 0x80) { hle_ret(ARG(0)); return; }
    u32 p = ARG(0), sz = ARG(1), old = gheap_size(p), n = gheap_realloc(p, sz ? sz : 1);
    if (n && (ARG(2) & 0x40) && sz > old) memset(M + n + old, 0, sz - old);
    hle_ret(n);
}
static void k_GetEnvironmentStrings(void) { hle_ret(ENV_ADDR); }
static void k_GetEnvironmentStringsW(void) { hle_ret(ENVW_ADDR); }
static void k_GetACP(void) { hle_ret(949); }
static void k_GetCPInfo(void) { u32 p = ARG(1); memset(M + p, 0, 20); wr32(p, 2); M[p + 4] = '?'; M[p + 6] = 0x81; M[p + 7] = 0xFE; hle_ret(1); }
static u16 ctype1(u32 c) {
    u16 t = 0;
    if (c < 0x80) {
        if (isupper(c)) t |= 0x101; if (islower(c)) t |= 0x102; if (isdigit(c)) t |= 4; if (isspace(c)) t |= 8;
        if (ispunct(c)) t |= 0x10; if (iscntrl(c)) t |= 0x20; if (c == ' ' || c == '\t') t |= 0x40; if (isxdigit(c)) t |= 0x80;
    }
    return t;
}
static void k_GetStringTypeA(void) { u32 s = ARG(2), o = ARG(4); s32 n = (s32)ARG(3); if (n < 0) n = gstrlen(s) + 1; for (s32 i = 0; i < n; i++) wr16(o + 2 * i, ctype1(rd8(s + i))); hle_ret(1); }
static void k_GetStringTypeW(void) { u32 s = ARG(1), o = ARG(3); s32 n = (s32)ARG(2); if (n < 0) { n = 0; while (rd16(s + 2 * n)) n++; n++; } for (s32 i = 0; i < n; i++) { u16 c = rd16(s + 2 * i); wr16(o + 2 * i, c < 0x80 ? ctype1(c) : 0x100); } hle_ret(1); }
/* DBCS text is carried through as raw bytes widened to 16 bit; round-trips exactly */
static void k_MultiByteToWideChar(void) {
    u32 s = ARG(2), d = ARG(4); s32 n = (s32)ARG(3), cap = (s32)ARG(5), i; if (n < 0) n = gstrlen(s) + 1;
    if (!cap) { hle_ret((u32)n); return; }
    for (i = 0; i < n && i < cap; i++) wr16(d + 2 * i, rd8(s + i));
    hle_ret((u32)i);
}
static void k_WideCharToMultiByte(void) {
    u32 s = ARG(2), d = ARG(4); s32 n = (s32)ARG(3), cap = (s32)ARG(5), i; if (n < 0) { n = 0; while (rd16(s + 2 * n)) n++; n++; }
    if (!cap) { hle_ret((u32)n); return; }
    for (i = 0; i < n && i < cap; i++) { u16 c = rd16(s + 2 * i); wr8(d + i, c < 0x100 ? (u8)c : '?'); }
    hle_ret((u32)i);
}
static int islead(u8 c) { return c >= 0x81 && c <= 0xFE; }
static void k_LCMapStringA(void) {
    u32 fl = ARG(1), s = ARG(2), d = ARG(4); s32 n = (s32)ARG(3), cap = (s32)ARG(5), i; if (n < 0) n = gstrlen(s) + 1;
    if (!cap) { hle_ret((u32)n); return; }
    for (i = 0; i < n && i < cap; i++) {
        u8 c = rd8(s + i);
        if (islead(c) && i + 1 < n && i + 1 < cap) { wr8(d + i, c); i++; wr8(d + i, rd8(s + i)); continue; }
        if (c < 0x80) { if (fl & 0x100) c = (u8)tolower(c); if (fl & 0x200) c = (u8)toupper(c); }
        wr8(d + i, c);
    }
    hle_ret((u32)i);
}
static void k_LCMapStringW(void) {
    u32 fl = ARG(1), s = ARG(2), d = ARG(4); s32 n = (s32)ARG(3), cap = (s32)ARG(5), i; if (n < 0) { n = 0; while (rd16(s + 2 * n)) n++; n++; }
    if (!cap) { hle_ret((u32)n); return; }
    for (i = 0; i < n && i < cap; i++) { u16 c = rd16(s + 2 * i); if (c < 0x80) { if (fl & 0x100) c = (u16)tolower(c); if (fl & 0x200) c = (u16)toupper(c); } wr16(d + 2 * i, c); }
    hle_ret((u32)i);
}
static void k_CompareStringA(void) {
    const u8 *a = (const u8 *)gstr(ARG(2)), *b = (const u8 *)gstr(ARG(4)); s32 n = (s32)ARG(3), m = (s32)ARG(5); if (n < 0) n = (s32)strlen((char *)a); if (m < 0) m = (s32)strlen((char *)b);
    int ic = ARG(1) & 1;
    for (s32 i = 0; i < n && i < m; i++) { int x = a[i], y = b[i]; if (ic) { x = toupper(x); y = toupper(y); } if (x != y) { hle_ret(x < y ? 1 : 3); return; } }
    hle_ret(n < m ? 1 : n > m ? 3 : 2);
}
static void k_lstrcpyA(void) { u32 d = ARG(0), s = ARG(1); memmove(M + d, M + s, gstrlen(s) + 1); hle_ret(d); }
static void k_lstrcpynA(void) { u32 d = ARG(0), s = ARG(1); s32 n = (s32)ARG(2); if (n > 0) { int l = gstrlen(s); if (l > n - 1) l = n - 1; memmove(M + d, M + s, l); M[d + l] = 0; } hle_ret(d); }
static void k_lstrcatA(void) { u32 d = ARG(0), s = ARG(1); memmove(M + d + gstrlen(d), M + s, gstrlen(s) + 1); hle_ret(d); }
static void k_lstrlenA(void) { hle_ret((u32)gstrlen(ARG(0))); }
static void k_lstrcmpA(void) { int r = strcmp(gstr(ARG(0)), gstr(ARG(1))); hle_ret((u32)(r < 0 ? -1 : r > 0)); }
static void k_lstrcmpiA(void) { int r = strcasecmp(gstr(ARG(0)), gstr(ARG(1))); hle_ret((u32)(r < 0 ? -1 : r > 0)); }
static void k_IsBad(void) { hle_ret(gok(ARG(0), ARG(1) ? ARG(1) : 1) ? 0 : 1); }
static void k_IsBadCode(void) { hle_ret(gok(ARG(0), 1) ? 0 : 1); }
static void k_GetCurrentProcess(void) { hle_ret(0xffffffffu); }
static void k_GetCurrentThread(void) { hle_ret(0xfffffffeu); }
static void k_GetCurrentThreadId(void) { hle_ret(0x1234); }
/* A CRITICAL_SECTION must look initialised: Windows (8 and later) sets DebugInfo and LockCount to -1. Some games test it (Falcom's
   libcpu.cpp pool only frees "if (cs.DebugInfo)" - a zero there made every free a no-op and Ys I ran out of memory). */
static void cs_init(u32 cs) { if (!gok(cs, 24)) return; wr32(cs, 0xffffffffu); wr32(cs + 4, 0xffffffffu); wr32(cs + 8, 0); wr32(cs + 12, 0); wr32(cs + 16, 0); wr32(cs + 20, 0); }
static void k_InitializeCriticalSection(void) { cs_init(ARG(0)); hle_ret(0); }
/* a state saved before this fix still holds zeroed sections: entering one marks it initialised */
static void k_EnterCriticalSection(void) { u32 cs = ARG(0); if (gok(cs, 24) && !rd32(cs)) wr32(cs, 0xffffffffu); hle_ret(0); }
static void k_ExitProcess(void) { emu_log("ExitProcess(%u) from %s", ARG(0), mod_describe(rd32(C.r[ESP]))); emu_exit_req = 1; cpu_halt("game exited"); }
static void k_RtlUnwind(void) { u32 t = ARG(0), fr = rd32(TIB_ADDR); int g = 0; while (fr != 0xffffffffu && fr != t && g++ < 1000) fr = rd32(fr); if (t) wr32(TIB_ADDR, t); }
static void k_RaiseException(void) { cpu_halt("RaiseException %08x from %s", ARG(0), mod_describe(rd32(C.r[ESP]))); }
static void k_GetLastError(void) { hle_ret(K.last_error); }
static void k_SetLastError(void) { K.last_error = ARG(0); }
static void k_TlsAlloc(void) { for (int i = 0; i < 128; i++) if (!K.tls_used[i]) { K.tls_used[i] = 1; K.tls[i] = 0; hle_ret((u32)i); return; } hle_ret(0xffffffffu); }
static void k_TlsFree(void) { if (ARG(0) < 128) K.tls_used[ARG(0)] = 0; hle_ret(1); }
static void k_TlsGetValue(void) { K.last_error = 0; hle_ret(ARG(0) < 128 ? K.tls[ARG(0)] : 0); }
static void k_TlsSetValue(void) { if (ARG(0) < 128) K.tls[ARG(0)] = ARG(1); hle_ret(1); }
static void k_InterlockedIncrement(void) { u32 v = rd32(ARG(0)) + 1; wr32(ARG(0), v); hle_ret(v); }
static void k_InterlockedDecrement(void) { u32 v = rd32(ARG(0)) - 1; wr32(ARG(0), v); hle_ret(v); }
static void k_GetTickCount(void) { idle_hint(1); hle_ret(vtime_ms()); }
static void k_Sleep(void) {
    /* the retry keeps Sleep interruptible for pause / savestates; deadline kept in KDATA */
    u32 slot = KDATA_ADDR + 0x1800; double now = vtime_msf(); double due; memcpy(&due, M + slot, 8);
    if (due == 0) { due = now + ARG(0); if (!ARG(0)) { host_sleep_us(50); return; } memcpy(M + slot, &due, 8); }
    { extern int det_mode; extern double det_ms; if (det_mode) det_ms = now = due; }
    if (now >= due) { due = 0; memcpy(M + slot, &due, 8); return; }
    extern double emu_speed; double us = (due - now) * 1000 / (emu_speed > 0 ? emu_speed : 1);
    host_sleep_us(us > 2000 ? 2000 : us < 50 ? 50 : (int)us);
    hle_retry();
}
static void k_OutputDebugStringA(void) { static int n; if (n++ < 200) { char b[300]; snprintf(b, sizeof b, "%s", gstr(ARG(0))); size_t l = strlen(b); while (l && (b[l - 1] == '\n' || b[l - 1] == '\r')) b[--l] = 0; emu_log("ODS: %s", b); } }
static void k_MulDiv(void) { s32 c = (s32)ARG(2); if (!c) { hle_ret(0xffffffffu); return; } s64 v = (s64)(s32)ARG(0) * (s32)ARG(1); hle_ret((u32)(s32)((v + (((v < 0) != (c < 0)) ? -c / 2 : c / 2)) / c)); }
static void k_CreateEventA(void) { if (K.nev < 64) { K.ev[K.nev] = ARG(2); hle_ret(0x2000 + 4 * K.nev++); } else hle_ret(0x2000); }
static void k_WaitForSingleObject(void) { hle_ret(0); }
static void k_CreateThread(void) { emu_log("CreateThread(%s, arg %x) from %s", mod_describe(ARG(2)), ARG(3), mod_describe(rd32(C.r[ESP]))); if (ARG(5)) wr32(ARG(5), 0x2222); hle_ret(0x3000); }

/* ---------------- files ---------------- */
static void k_CreateFileA(void) {
    const char *name = gstr(ARG(0)); u32 access = ARG(1), disp = ARG(4); char rel[300]; guest_rel(name, rel, sizeof rel);
    int ex = vfs_stat(rel, NULL), wr = (access & 0x40000000u) != 0;
    if (ex == 2) { ERR(5); hle_ret(0xffffffffu); return; }
    if (!ex && (disp == 3 || disp == 5)) { ERR(2); if (vfs_notfound_first(rel)) emu_log("CreateFile %s: not found", name); hle_ret(0xffffffffu); return; }
    if (ex && disp == 1) { ERR(80); hle_ret(0xffffffffu); return; }
    int i; for (i = 0; i < MAX_FILES; i++) if (!K.f[i].used) break;
    if (i == MAX_FILES) { emu_log("out of file handles"); ERR(4); hle_ret(0xffffffffu); return; }
    memset(&K.f[i], 0, sizeof K.f[i]); fdrop(i);
    K.f[i].used = 1; K.f[i].write = wr; snprintf(K.f[i].rel, sizeof K.f[i].rel, "%s", rel);
    if (disp == 2 || disp == 5 || (!ex && (disp == 1 || disp == 4))) { fdrop_rel(rel); vfs_write_at(rel, 0, NULL, 0, 1); }
    if (wr) emu_log("CreateFile %s (write)", rel);
    K.last_error = ex ? (disp == 2 || disp == 4 ? 183 : 0) : 0;
    hle_ret(0x100 + 4 * (u32)i);
}
static void k_ReadFile(void) {
    int i = fidx(ARG(0)); u32 buf = ARG(1), n = ARG(2), pr = ARG(3);
    if (i < 0) { if (pr) wr32(pr, 0); ERR(6); hle_ret(0); return; }
    VFile *v = fhandle(i); if (!gok(buf, n)) n = 0;
    u32 got = v ? vfs_read(v, K.f[i].pos, M + buf, n) : 0;
    K.f[i].pos += got; if (pr) wr32(pr, got); hle_ret(1);
}
static void k_WriteFile(void) {
    int i = fidx(ARG(0)); u32 buf = ARG(1), n = ARG(2), pw = ARG(3);
    if (ARG(0) == 0x10 || ARG(0) == 0x14) { if (pw) wr32(pw, n); hle_ret(1); return; }
    if (i < 0 || (n && !gok(buf, n))) { if (pw) wr32(pw, 0); ERR(6); hle_ret(0); return; }
    fdrop_rel(K.f[i].rel);
    int ok = vfs_write_at(K.f[i].rel, K.f[i].pos, M + buf, n, 0);
    if (ok) K.f[i].pos += n; if (pw) wr32(pw, ok ? n : 0); hle_ret((u32)ok);
}
static void k_SetFilePointer(void) {
    int i = fidx(ARG(0)); s32 d = (s32)ARG(1); u32 how = ARG(3);
    if (i < 0) { ERR(6); hle_ret(0xffffffffu); return; }
    s64 np = how == 0 ? (u32)d : how == 1 ? (s64)K.f[i].pos + d : (s64)(fhandle(i) ? vfs_size(fhandle(i)) : 0) + d;
    if (np < 0) { ERR(131); hle_ret(0xffffffffu); return; }
    K.last_error = 0; K.f[i].pos = (u32)np; hle_ret((u32)np);
}
static void k_GetFileSize(void) { int i = fidx(ARG(0)); if (i < 0) { hle_ret(0xffffffffu); return; } if (ARG(1)) wr32(ARG(1), 0); hle_ret(fhandle(i) ? vfs_size(fhandle(i)) : 0); }
static void k_SetEndOfFile(void) { int i = fidx(ARG(0)); if (i >= 0) { fdrop_rel(K.f[i].rel); vfs_set_size(K.f[i].rel, K.f[i].pos); } hle_ret(1); }
static void k_CloseHandle(void) { int i = fidx(ARG(0)); if (i >= 0) { fdrop(i); K.f[i].used = 0; } hle_ret(1); }
/* 16-bit style file API */
static void k_lopen(void) {
    const char *name = gstr(ARG(0)); u32 mode = ARG(1) & 3; char rel[300]; guest_rel(name, rel, sizeof rel);
    if (vfs_stat(rel, NULL) != 1) { ERR(2); if (vfs_notfound_first(rel)) emu_log("_lopen %s: not found", name); hle_ret(0xffffffffu); return; }
    int i; for (i = 0; i < MAX_FILES; i++) if (!K.f[i].used) break; if (i == MAX_FILES) { ERR(4); hle_ret(0xffffffffu); return; }
    memset(&K.f[i], 0, sizeof K.f[i]); fdrop(i); K.f[i].used = 1; K.f[i].write = mode != 0; snprintf(K.f[i].rel, sizeof K.f[i].rel, "%s", rel);
    hle_ret(0x100 + 4 * (u32)i);
}
static void k_lread(void) {
    int i = fidx(ARG(0)); u32 buf = ARG(1), n = ARG(2); if (i < 0 || !gok(buf, n)) { ERR(6); hle_ret(0xffffffffu); return; }
    VFile *v = fhandle(i); u32 got = v ? vfs_read(v, K.f[i].pos, M + buf, n) : 0; K.f[i].pos += got; hle_ret(got);
}
static void k_lwrite(void) {
    int i = fidx(ARG(0)); u32 buf = ARG(1), n = ARG(2); if (i < 0 || (n && !gok(buf, n))) { ERR(6); hle_ret(0xffffffffu); return; }
    fdrop_rel(K.f[i].rel); emu_log("_lwrite %s %u bytes at %u", K.f[i].rel, n, K.f[i].pos);
    if (!vfs_write_at(K.f[i].rel, K.f[i].pos, M + buf, n, 0)) { hle_ret(0xffffffffu); return; } K.f[i].pos += n; hle_ret(n);
}
static void k_lclose(void) { int i = fidx(ARG(0)); if (i >= 0) { fdrop(i); K.f[i].used = 0; } hle_ret(i >= 0 ? 0 : 0xffffffffu); }
static void k_GetFileType(void) { hle_ret(fidx(ARG(0)) >= 0 ? 1 : 2); }
static void k_GetStdHandle(void) { hle_ret(ARG(0) == 0xfffffff6u ? 0x0c : ARG(0) == 0xfffffff5u ? 0x10 : 0x14); }
static void k_DeleteFileA(void) { char r[300]; guest_rel(gstr(ARG(0)), r, sizeof r); fdrop_rel(r); emu_log("DeleteFile %s", r); int ok = vfs_remove(r); if (!ok) ERR(2); hle_ret((u32)ok); }
static void k_CopyFileA(void) {
    char a[300], b[300]; guest_rel(gstr(ARG(0)), a, sizeof a); guest_rel(gstr(ARG(1)), b, sizeof b); emu_log("CopyFile %s -> %s", a, b);
    u8 *d; u32 n; if (ARG(2) && vfs_stat(b, NULL)) { ERR(80); hle_ret(0); return; }
    if (!vfs_load(a, &d, &n)) { ERR(2); hle_ret(0); return; }
    fdrop_rel(b); int ok = vfs_write_at(b, 0, d, n, 1); free(d); hle_ret((u32)ok);
}
static void k_MoveFileA(void) {
    char a[300], b[300]; guest_rel(gstr(ARG(0)), a, sizeof a); guest_rel(gstr(ARG(1)), b, sizeof b);
    u8 *d; u32 n; if (vfs_stat(b, NULL) || !vfs_load(a, &d, &n)) { ERR(2); hle_ret(0); return; }
    fdrop_rel(a); int ok = vfs_write_at(b, 0, d, n, 1); free(d); vfs_remove(a); hle_ret((u32)ok);
}
static void k_GetFileAttributesA(void) { char r[300]; guest_rel(gstr(ARG(0)), r, sizeof r); int t = vfs_stat(r, NULL); if (!t) ERR(2); hle_ret(t == 2 ? 0x10 : t == 1 ? 0x20 : 0xffffffffu); }
static void k_GetCurrentDirectoryA(void) { u32 l = (u32)strlen(K.cwd); if (ARG(0) > l) gstrcpy_out(ARG(1), K.cwd); hle_ret(ARG(0) > l ? l : l + 1); }
static void k_SetCurrentDirectoryA(void) {
    char rel[300]; guest_rel(gstr(ARG(0)), rel, sizeof rel); snprintf(K.cwd, sizeof K.cwd, "%s%s%s", GAMEDIR, *rel ? "\\" : "", rel);
    for (char *q = K.cwd; *q; q++) if (*q == '/') *q = '\\';
    emu_log("cwd = %s", K.cwd); hle_ret(1);
}
static void k_GetFullPathNameA(void) {
    char rel[300], o[400]; guest_rel(gstr(ARG(0)), rel, sizeof rel); snprintf(o, sizeof o, "%s\\%s", GAMEDIR, rel); for (char *q = o; *q; q++) if (*q == '/') *q = '\\';
    u32 l = (u32)strlen(o); if (ARG(1) > l) { gstrcpy_out(ARG(2), o); if (ARG(3)) { char *s = strrchr(o, '\\'); wr32(ARG(3), ARG(2) + (u32)(s - o) + 1); } }
    hle_ret(l);
}
static void find_fill(u32 p, const char *name, u32 size, int dir) { memset(M + p, 0, 320); wr32(p, dir ? 0x10 : 0x20); for (int i = 4; i < 28; i += 8) { wr32(p + i, 0x12340000); wr32(p + i + 4, 0x01C23456); } wr32(p + 32, size); gstrcpy_out(p + 44, name); }
static int find_step(int h, u32 p) { char n[260]; u32 sz; int dir; if (!vfs_list(K.fd[h].pat, K.fd[h].idx, n, sizeof n, &sz, &dir)) { ERR(18); return 0; } K.fd[h].idx++; find_fill(p, n, sz, dir); return 1; }
static void k_FindFirstFileA(void) {
    int h; for (h = 0; h < 8; h++) if (!K.fd[h].used) break; if (h == 8) { hle_ret(0xffffffffu); return; }
    guest_rel(gstr(ARG(0)), K.fd[h].pat, sizeof K.fd[h].pat); K.fd[h].idx = 0;
    if (!find_step(h, ARG(1))) { ERR(2); hle_ret(0xffffffffu); return; }
    K.fd[h].used = 1; hle_ret(0x4000 + (u32)h);
}
static void k_FindNextFileA(void) { u32 h = ARG(0) - 0x4000; hle_ret(h < 8 && K.fd[h].used ? (u32)find_step((int)h, ARG(1)) : 0); }
static void k_FindClose(void) { u32 h = ARG(0) - 0x4000; if (h < 8) K.fd[h].used = 0; hle_ret(1); }
static void k_GetDriveTypeA(void) { const char *r = gstr(ARG(0)); hle_ret(!*r || toupper((u8)r[0]) == 'C' ? 3 : 1); }
static void k_GetVolumeInformationA(void) { if (ARG(1)) gstrcpy_out(ARG(1), "ARCTURUS"); if (ARG(3)) wr32(ARG(3), 0x12345678); if (ARG(4)) wr32(ARG(4), 255); if (ARG(5)) wr32(ARG(5), 0); if (ARG(6)) gstrcpy_out(ARG(6), "FAT32"); hle_ret(1); }
static void k_GetDiskFreeSpaceA(void) { wr32(ARG(1), 8); wr32(ARG(2), 512); wr32(ARG(3), 500000); wr32(ARG(4), 1000000); hle_ret(1); }

/* ---------------- time ---------------- */
static void put_systemtime(u32 p, int utc) {
    extern int det_mode; time_t t = det_mode ? 1700000000 : time(NULL); struct tm *m = utc ? gmtime(&t) : localtime(&t); u32 ms = det_mode ? 0 : (u32)(host_ms() % 1000);
    u16 v[8] = { (u16)(m->tm_year + 1900), (u16)(m->tm_mon + 1), (u16)m->tm_wday, (u16)m->tm_mday, (u16)m->tm_hour, (u16)m->tm_min, (u16)(m->tm_sec > 59 ? 59 : m->tm_sec), (u16)ms };
    for (int i = 0; i < 8; i++) wr16(p + 2 * i, v[i]);
}
static void k_GetLocalTime(void) { put_systemtime(ARG(0), 0); }
static void k_GetSystemTime(void) { put_systemtime(ARG(0), 1); }
static void k_GetTimeZoneInformation(void) { memset(M + ARG(0), 0, 172); wr32(ARG(0), (u32)-540); hle_ret(0); }
static s64 days_civil(int y, int m, int d) { y -= m <= 2; int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy; return (s64)era * 146097 + doe - 719468; }
static void k_FileTimeToLocalFileTime(void) { wr32(ARG(1), rd32(ARG(0))); wr32(ARG(1) + 4, rd32(ARG(0) + 4)); hle_ret(1); }
static void k_FileTimeToSystemTime(void) {
    u64 ft = rd32(ARG(0)) | ((u64)rd32(ARG(0) + 4) << 32); s64 s = (s64)(ft / 10000000u) - 11644473600ll; time_t t = (time_t)(s < 0 ? 0 : s); struct tm *m = gmtime(&t); u32 p = ARG(1);
    u16 v[8] = { (u16)(m->tm_year + 1900), (u16)(m->tm_mon + 1), (u16)m->tm_wday, (u16)m->tm_mday, (u16)m->tm_hour, (u16)m->tm_min, (u16)m->tm_sec, (u16)(ft / 10000 % 1000) };
    for (int i = 0; i < 8; i++) wr16(p + 2 * i, v[i]); hle_ret(1);
}
static void k_SystemTimeToFileTime(void) {
    u32 p = ARG(0); s64 s = days_civil(rd16(p), rd16(p + 2), rd16(p + 6)) * 86400 + rd16(p + 8) * 3600 + rd16(p + 10) * 60 + rd16(p + 12);
    u64 ft = (u64)(s + 11644473600ll) * 10000000u + rd16(p + 14) * 10000u; wr32(ARG(1), (u32)ft); wr32(ARG(1) + 4, (u32)(ft >> 32)); hle_ret(1);
}
/* save file time stamps order the save list ("latest save") */
static void k_GetFileTime(void) {
    int i = fidx(ARG(0)); if (i < 0) { hle_ret(0); return; }
    char hp[1400]; snprintf(hp, sizeof hp, "%s/files/%s", cfg.save_dir, K.f[i].rel); extern s64 host_mtime(const char *); s64 t = host_mtime(hp); if (t < 0) t = 1558220277;
    u64 ft = (u64)(t + 11644473600ll) * 10000000u;
    for (int k = 1; k <= 3; k++) if (ARG(k)) { wr32(ARG(k), (u32)ft); wr32(ARG(k) + 4, (u32)(ft >> 32)); }
    hle_ret(1);
}
#include <sys/stat.h>
s64 host_mtime(const char *p) { struct stat st; return stat(p, &st) ? -1 : (s64)st.st_mtime; }

/* ---------------- atoms / profile / misc ---------------- */
static void k_GlobalAddAtomA(void) { const char *s = gstr(ARG(0)); int fr = -1; for (int i = 0; i < 64; i++) { if (K.at[i].used && !strcasecmp(K.at[i].name, s)) { K.at[i].used++; hle_ret(0xC000 + i); return; } if (!K.at[i].used && fr < 0) fr = i; } if (fr >= 0) { K.at[fr].used = 1; snprintf(K.at[fr].name, 48, "%s", s); hle_ret(0xC000 + (u32)fr); } else hle_ret(0); }
static void k_GlobalFindAtomA(void) { const char *s = gstr(ARG(0)); for (int i = 0; i < 64; i++) if (K.at[i].used && !strcasecmp(K.at[i].name, s)) { hle_ret(0xC000 + i); return; } hle_ret(0); }
static void k_GlobalGetAtomNameA(void) { u32 i = ARG(0) - 0xC000; if (i < 64 && K.at[i].used) { gstrcpy_out(ARG(1), K.at[i].name); hle_ret((u32)strlen(K.at[i].name)); } else hle_ret(0); }
static void k_GlobalDeleteAtom(void) { u32 i = ARG(0) - 0xC000; if (i < 64 && K.at[i].used) K.at[i].used--; hle_ret(0); }
static void k_GetPrivateProfileStringA(void) { const char *d = gstr(ARG(2)); u32 n = ARG(4); char b[256]; snprintf(b, sizeof b, "%s", d); if (n && strlen(b) >= n) b[n - 1] = 0; if (n) gstrcpy_out(ARG(3), b); hle_ret((u32)strlen(b)); }
static void k_GetProfileInt(void) { hle_ret(ARG(2)); }
static void k_GetLocaleInfoA(void) { u32 t = ARG(1) & 0xffff; const char *s = t == 0x1004 ? "949" : t == 0xB ? "437" : "1"; u32 l = (u32)strlen(s) + 1; if (ARG(3) >= l) gstrcpy_out(ARG(2), s); hle_ret(l); }
static void k_LCID(void) { hle_ret(0x412); }
static void k_FindResourceA(void) { u32 t = ARG(2), sz, a = pe_find_resource(ARG(0), t, ARG(1), &sz); if (!a) { hle_ret(0); return; } u32 h = gheap_alloc(16, 1); wr32(h, a); wr32(h + 4, sz); hle_ret(h); }
static void k_LoadResource(void) { hle_ret(ARG(1) ? rd32(ARG(1)) : 0); }
static void k_SizeofResource(void) { hle_ret(ARG(1) ? rd32(ARG(1) + 4) : 0); }
static void k_LockResource(void) { hle_ret(ARG(0)); }
static void k_retarg0(void) { hle_ret(ARG(0)); }

/* guest printf (wsprintf) */
int guest_format(char *out, int cap, const char *f, u32 va) {
    int n = 0;
    #define PUT(ch) do { if (n < cap - 1) out[n++] = (char)(ch); } while (0)
    while (*f) {
        if (*f != '%') { PUT(*f++); continue; }
        char spec[32]; int k = 0; spec[k++] = *f++;
        while (*f && strchr("-+ #0123456789.", *f) && k < 20) spec[k++] = *f++;
        while (*f == 'l' || *f == 'h') f++;
        char c = *f ? *f++ : 0; char t[600] = "";
        if (c == '%') { PUT('%'); continue; }
        if (c == 's' || c == 'S') { spec[k++] = 's'; spec[k] = 0; snprintf(t, sizeof t, spec, rd32(va) ? gstr(rd32(va)) : "(null)"); va += 4; }
        else if (c == 'c') { t[0] = (char)rd32(va); t[1] = 0; va += 4; }
        else if (strchr("diuxX", c) && c) { spec[k++] = c; spec[k] = 0; snprintf(t, sizeof t, spec, rd32(va)); va += 4; }
        for (char *q = t; *q; q++) PUT(*q);
    }
    out[n] = 0; return n;
}

static void a_GetUserNameA(void) { gstrcpy_out(ARG(0), "Player"); if (ARG(1)) wr32(ARG(1), 7); hle_ret(1); }
static void k_GetComputerNameA(void) { gstrcpy_out(ARG(0), "RETROID"); if (ARG(1)) wr32(ARG(1), 7); hle_ret(1); }
void kernel_init(void) {
    memset(&K, 0, sizeof K); for (int i = 0; i < MAX_FILES; i++) fdrop(i);
    K.va_top = VA_LO; snprintf(K.cwd, sizeof K.cwd, GAMEDIR);
    wr32(TIB_ADDR, 0xffffffffu); wr32(TIB_ADDR + 4, STACK_HI); wr32(TIB_ADDR + 8, STACK_LO); wr32(TIB_ADDR + 0x18, TIB_ADDR); wr32(TIB_ADDR + 0x30, TIB_ADDR + 0x1000);
    C.fs_base = TIB_ADDR;
    gstrcpy_out(CMDLINE_ADDR, "\"" GAMEDIR "\\ArcExe.exe\"");
    state_register("kernel", &K, sizeof K); state_on_load(post_load);
#define K32(n, a, f) hle_register("KERNEL32", n, a, f)
    K32("GetVersion", 0, k_GetVersion); K32("GetVersionExA", 1, k_GetVersionExA); K32("GetCommandLineA", 0, k_GetCommandLineA); K32("GetStartupInfoA", 1, k_GetStartupInfoA);
    K32("GetModuleHandleA", 1, k_GetModuleHandleA); K32("LoadLibraryA", 1, k_LoadLibraryA); K32("FreeLibrary", 1, k_FreeLibrary); K32("GetProcAddress", 2, k_GetProcAddress); K32("GetModuleFileNameA", 3, k_GetModuleFileNameA);
    K32("DisableThreadLibraryCalls", 1, k_one); K32("GetProcessVersion", 1, k_zero);
    K32("HeapCreate", 3, k_HeapCreate); K32("HeapDestroy", 1, k_one); K32("HeapAlloc", 3, k_HeapAlloc); K32("HeapReAlloc", 4, k_HeapReAlloc); K32("HeapFree", 3, k_HeapFree); K32("HeapSize", 3, k_HeapSize); K32("HeapValidate", 3, k_one);
    K32("VirtualAlloc", 4, k_VirtualAlloc); K32("VirtualFree", 3, k_VirtualFree); K32("VirtualProtect", 4, k_VirtualProtect);
    K32("GlobalAlloc", 2, k_GlobalAlloc); K32("GlobalFree", 1, k_GlobalFree); K32("GlobalLock", 1, k_GlobalLock); K32("GlobalUnlock", 1, k_one); K32("GlobalReAlloc", 3, k_GlobalReAlloc); K32("GlobalHandle", 1, k_retarg0); K32("GlobalFlags", 1, k_zero);
    K32("LocalAlloc", 2, k_GlobalAlloc); K32("LocalFree", 1, k_GlobalFree); K32("LocalReAlloc", 3, k_GlobalReAlloc);
    K32("GetEnvironmentStrings", 0, k_GetEnvironmentStrings); K32("GetEnvironmentStringsW", 0, k_GetEnvironmentStringsW); K32("FreeEnvironmentStringsA", 1, k_one); K32("FreeEnvironmentStringsW", 1, k_one); K32("GetEnvironmentVariableA", 3, k_zero); K32("SetEnvironmentVariableA", 2, k_one);
    K32("GetStdHandle", 1, k_GetStdHandle); K32("SetStdHandle", 2, k_one); K32("GetFileType", 1, k_GetFileType); K32("SetHandleCount", 1, k_retarg0); K32("FlushFileBuffers", 1, k_one);
    K32("GetACP", 0, k_GetACP); K32("GetOEMCP", 0, k_GetACP); K32("GetCPInfo", 2, k_GetCPInfo); K32("IsValidCodePage", 1, k_one); K32("IsValidLocale", 2, k_one); K32("GetLocaleInfoW", 4, k_zero); K32("EnumSystemLocalesA", 2, k_one);
    K32("GetStringTypeA", 5, k_GetStringTypeA); K32("GetStringTypeExA", 5, k_GetStringTypeA); K32("GetStringTypeW", 4, k_GetStringTypeW); K32("MultiByteToWideChar", 6, k_MultiByteToWideChar); K32("WideCharToMultiByte", 8, k_WideCharToMultiByte);
    K32("LCMapStringA", 6, k_LCMapStringA); K32("LCMapStringW", 6, k_LCMapStringW); K32("CompareStringA", 6, k_CompareStringA); K32("GetLocaleInfoA", 4, k_GetLocaleInfoA); K32("GetUserDefaultLCID", 0, k_LCID); K32("GetThreadLocale", 0, k_LCID);
    K32("lstrcpyA", 2, k_lstrcpyA); K32("lstrcpynA", 3, k_lstrcpynA); K32("lstrcatA", 2, k_lstrcatA); K32("lstrlenA", 1, k_lstrlenA); K32("lstrcmpA", 2, k_lstrcmpA); K32("lstrcmpiA", 2, k_lstrcmpiA);
    K32("IsBadReadPtr", 2, k_IsBad); K32("IsBadWritePtr", 2, k_IsBad); K32("IsBadCodePtr", 1, k_IsBadCode); K32("IsBadStringPtrA", 2, k_IsBad);
    K32("SetUnhandledExceptionFilter", 1, k_zero); K32("UnhandledExceptionFilter", 1, k_zero); K32("RaiseException", 4, k_RaiseException); K32("RtlUnwind", 4, k_RtlUnwind); K32("SetConsoleCtrlHandler", 2, k_one); K32("SetErrorMode", 1, k_zero);
    K32("GetCurrentProcess", 0, k_GetCurrentProcess); K32("GetCurrentThread", 0, k_GetCurrentThread); K32("GetCurrentThreadId", 0, k_GetCurrentThreadId); K32("TerminateProcess", 2, k_ExitProcess); K32("ExitProcess", 1, k_ExitProcess);
    K32("GetLastError", 0, k_GetLastError); K32("SetLastError", 1, k_SetLastError);
    K32("TlsAlloc", 0, k_TlsAlloc); K32("TlsFree", 1, k_TlsFree); K32("TlsGetValue", 1, k_TlsGetValue); K32("TlsSetValue", 2, k_TlsSetValue);
    K32("InitializeCriticalSection", 1, k_InitializeCriticalSection); K32("DeleteCriticalSection", 1, k_zero); K32("EnterCriticalSection", 1, k_EnterCriticalSection); K32("LeaveCriticalSection", 1, k_zero);
    K32("InterlockedIncrement", 1, k_InterlockedIncrement); K32("InterlockedDecrement", 1, k_InterlockedDecrement);
    K32("GetTickCount", 0, k_GetTickCount); K32("Sleep", 1, k_Sleep); K32("OutputDebugStringA", 1, k_OutputDebugStringA); K32("DebugBreak", 0, k_zero); K32("MulDiv", 3, k_MulDiv);
    K32("CreateEventA", 4, k_CreateEventA); K32("SetEvent", 1, k_one); K32("WaitForSingleObject", 2, k_WaitForSingleObject); K32("CreateThread", 6, k_CreateThread); K32("SetThreadPriority", 2, k_one); K32("GetThreadPriority", 1, k_zero); K32("TerminateThread", 2, k_one); K32("HeapLock", 1, k_one); K32("HeapUnlock", 1, k_one); K32("HeapWalk", 2, k_zero); K32("CompareStringW", 6, k_zero); K32("ResumeThread", 1, k_one); K32("SuspendThread", 1, k_one);
    K32("CreateFileA", 7, k_CreateFileA); K32("ReadFile", 5, k_ReadFile); K32("WriteFile", 5, k_WriteFile); K32("SetFilePointer", 4, k_SetFilePointer); K32("GetFileSize", 2, k_GetFileSize); K32("SetEndOfFile", 1, k_SetEndOfFile); K32("CloseHandle", 1, k_CloseHandle);
    K32("_lopen", 2, k_lopen); K32("_lread", 3, k_lread); K32("_lwrite", 3, k_lwrite); K32("_lclose", 1, k_lclose); K32("_hread", 3, k_lread); K32("_hwrite", 3, k_lwrite);
    K32("DeleteFileA", 1, k_DeleteFileA); K32("CopyFileA", 3, k_CopyFileA); K32("MoveFileA", 2, k_MoveFileA); K32("GetFileAttributesA", 1, k_GetFileAttributesA); K32("SetFileAttributesA", 2, k_one); K32("CreateDirectoryA", 2, k_one);
    K32("GetCurrentDirectoryA", 2, k_GetCurrentDirectoryA); K32("SetCurrentDirectoryA", 1, k_SetCurrentDirectoryA); K32("GetFullPathNameA", 4, k_GetFullPathNameA);
    K32("FindFirstFileA", 2, k_FindFirstFileA); K32("FindNextFileA", 2, k_FindNextFileA); K32("FindClose", 1, k_FindClose); K32("GetDriveTypeA", 1, k_GetDriveTypeA); K32("GetVolumeInformationA", 8, k_GetVolumeInformationA); K32("GetDiskFreeSpaceA", 5, k_GetDiskFreeSpaceA);
    K32("GetLocalTime", 1, k_GetLocalTime); K32("GetSystemTime", 1, k_GetSystemTime); K32("GetTimeZoneInformation", 1, k_GetTimeZoneInformation); K32("FileTimeToLocalFileTime", 2, k_FileTimeToLocalFileTime); K32("LocalFileTimeToFileTime", 2, k_FileTimeToLocalFileTime); K32("FileTimeToSystemTime", 2, k_FileTimeToSystemTime); K32("SystemTimeToFileTime", 2, k_SystemTimeToFileTime); K32("GetFileTime", 4, k_GetFileTime); K32("SetFileTime", 4, k_one);
    K32("GlobalAddAtomA", 1, k_GlobalAddAtomA); K32("GlobalFindAtomA", 1, k_GlobalFindAtomA); K32("GlobalGetAtomNameA", 3, k_GlobalGetAtomNameA); K32("GlobalDeleteAtom", 1, k_GlobalDeleteAtom);
    K32("GetPrivateProfileStringA", 6, k_GetPrivateProfileStringA); K32("GetPrivateProfileIntA", 4, k_GetProfileInt); K32("GetProfileIntA", 3, k_GetProfileInt); K32("WritePrivateProfileStringA", 4, k_one);
    K32("FindResourceA", 3, k_FindResourceA); K32("LoadResource", 2, k_LoadResource); K32("SizeofResource", 2, k_SizeofResource); K32("LockResource", 1, k_LockResource); K32("FreeResource", 1, k_zero);
#define ADV(n, a, f) hle_register("ADVAPI32", n, a, f)
    ADV("GetUserNameA", 2, a_GetUserNameA); K32("GetComputerNameA", 2, k_GetComputerNameA);
}
