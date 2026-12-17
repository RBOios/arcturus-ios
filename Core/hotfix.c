/* Native reimplementations of two hot guest leaf functions, installed as
   E9 jumps to HLE thunks (same mechanism as d3d.c ddraw_hooks).
   Addresses/signatures verified by disassembling ArcExe.exe (image base
   0x400000); original bytes are checked before patching, so a different
   exe build is left untouched.  Pattern follows RBOFF hooks.c: byte
   verification, fallback to the original code, env toggles, optional
   shadow comparison.
     ARC_NOHOOK=1     disable all hooks
     ARC_HOOKMASK=n   bitmask: 1=stricmp, 2=min, 4=max
     ARC_HOOKCHECK=1  recompute independently, log mismatches (slow)
   This file is game-specific; keep it out of the public repo if desired
   (the build picks up every Core/*.c, so excluding it is just deleting
   this file and the hotfix_init() call in emu.c). */
#include "emu.h"
#include "state.h"
#include <stdlib.h>
#include <string.h>

static int hook_mask = -1, hook_check;

static int hooks_enabled(int bit) {
    if (hook_mask < 0) {
        hook_mask = 7;
        if (getenv("ARC_NOHOOK")) hook_mask = 0;
        const char *m = getenv("ARC_HOOKMASK");
        if (m) hook_mask = atoi(m);
        hook_check = getenv("ARC_HOOKCHECK") != NULL;
    }
    return (hook_mask & bit) != 0;
}

/* ---- 0x616CB0: CRT stricmp variant ------------------------------------
   cdecl, plain ret.  Returns sign(lower(arg1) - lower(arg0)) clamped to
   -1/0/+1 (note the reversed order), A-Z-only lowering.  If the locale
   global at 0x93C0D0 is nonzero the original takes a per-char helper
   path; we fall back to the original code then. */
#define STRICMP_ADDR 0x616CB0u
#define STRICMP_LOCALE 0x93C0D0u
static const u8 stricmp_sig[] = { 0x55, 0x8B, 0xEC, 0x57, 0x56, 0x53, 0x8B, 0x75, 0x0C, 0x8B, 0x7D, 0x08 };

static int guest_str_ok(u32 p) { return p >= 0x10000 && p < MEM_SIZE - 1; }

static s32 stricmp_native(u32 a0, u32 a1) {
    for (;;) {
        u8 c1 = M[a1++], c0 = M[a0++];
        if (c1 == c0) { if (!c1) return 0; continue; }
        u8 l1 = (c1 >= 'A' && c1 <= 'Z') ? c1 + 32 : c1;
        u8 l0 = (c0 >= 'A' && c0 <= 'Z') ? c0 + 32 : c0;
        if (l1 != l0) return l1 > l0 ? 1 : -1;
        if (!c1) return 0;   /* unreachable: c1!=c0 but lower equal and c1==0 => c0==0 */
    }
}

static void hook_stricmp(void) {
    u32 a0 = ARG(0), a1 = ARG(1);
    if (!hooks_enabled(1) || rd32(STRICMP_LOCALE) != 0 || !guest_str_ok(a0) || !guest_str_ok(a1)) {
        /* replicate prologue, resume original body */
        push32(C.r[EBP]); C.r[EBP] = C.r[ESP];
        push32(C.r[EDI]); push32(C.r[ESI]); push32(C.r[EBX]);
        hle_continue(STRICMP_ADDR + 6);
        return;
    }
    s32 r = stricmp_native(a0, a1);
    if (hook_check) {
        /* independent recomputation with libc-style walk */
        u32 p = a0, q = a1; s32 want = 0;
        for (;;) {
            int c0 = M[p++], c1 = M[q++];
            if (c0 >= 'A' && c0 <= 'Z') c0 += 32;
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c1 != c0) { want = c1 > c0 ? 1 : -1; break; }
            if (!c0) break;
        }
        static int logged;
        if (want != r && !logged) { logged = 1; emu_log("hotfix stricmp mismatch: got %d want %d", r, want); }
    }
    C.flags = (C.flags & ~(F_ZF | F_SF | F_CF | F_OF | F_PF | F_AF))
            | (r == 0 ? F_ZF : 0) | (r < 0 ? F_SF : 0) | F_PF;
    hle_ret((u32)r);
}

/* ---- 0x464650 / 0x464680: signed min/max(ECX, EDX) -> EAX, plain ret -- */
#define MIN_ADDR 0x464650u
#define MAX_ADDR 0x464680u
static const u8 min_sig[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x55, 0xF8, 0x89, 0x4D, 0xFC };
static const u8 max_sig[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x89, 0x55, 0xF8, 0x89, 0x4D, 0xFC };

static void minmax_fallback(u32 addr) {
    push32(C.r[EBP]); C.r[EBP] = C.r[ESP]; C.r[ESP] -= 12;
    hle_continue(addr + 6);
}
static void hook_min(void) {
    if (!hooks_enabled(2)) { minmax_fallback(MIN_ADDR); return; }
    s32 a = (s32)C.r[ECX], b = (s32)C.r[EDX];
    hle_ret((u32)(a < b ? a : b));
}
static void hook_max(void) {
    if (!hooks_enabled(4)) { minmax_fallback(MAX_ADDR); return; }
    s32 a = (s32)C.r[ECX], b = (s32)C.r[EDX];
    hle_ret((u32)(a > b ? a : b));
}

typedef struct { u32 addr; const u8 *sig; int siglen; int bit; const char *name; hle_fn fn; } Hook;
static const Hook hooks[] = {
    { STRICMP_ADDR, stricmp_sig, sizeof stricmp_sig, 1, "hot_stricmp", hook_stricmp },
    { MIN_ADDR, min_sig, sizeof min_sig, 2, "hot_min", hook_min },
    { MAX_ADDR, max_sig, sizeof max_sig, 4, "hot_max", hook_max },
};

static void hotfix_apply(void) {
    for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; i++) {
        const Hook *h = &hooks[i];
        /* Always register the thunk: a state saved with hooks on contains
           the E9 patch, and loading it with hooks off must still resolve
           (the handler then falls back to the original code). */
        u32 t = hle_thunk_addr(hle_register("arcexe", h->name, 0, h->fn));
        if (!hooks_enabled(h->bit)) continue;
        if (M[h->addr] == 0xE9) {
            /* already patched (state load): only rewrite if it points at us */
            u32 cur = h->addr + 5 + (u32)rd32(h->addr + 1);
            if (cur != t) { emu_log("hotfix %s: foreign patch at %x, skipped", h->name, h->addr); continue; }
        } else if (memcmp(M + h->addr, h->sig, h->siglen) != 0) {
            emu_log("hotfix %s: signature mismatch at %x, skipped", h->name, h->addr);
            continue;
        }
        M[h->addr] = 0xE9;
        wr32(h->addr + 1, t - h->addr - 5);
    }
}

void hotfix_init(void) {
    hotfix_apply();
    state_on_load(hotfix_apply);
}
