/* Script engine guards and world-map data fixes, ported from Android v1.3.28
   (see android-port-v1328/NATIVE_ANALYSIS.md §3).  Four HLE hooks keep a script that
   runs an endif without an if, or looks at / speaks through nobody, from stopping the
   game; the world-map point table in RAM is corrected on init and after every state
   load (the file-side correction lives with the pak routing).  Hooks are only installed
   when the guest code is exactly what we expect, or already points at a thunk. */
#include "emu.h"
#include "state.h"

/* ---- handlers --------------------------------------------------------- */
/* this = ECX; an empty if-stack (+0xC == +0x1C) yields the sentinel instead of the top */
static void script_top(void) {
    u32 self = C.r[ECX];
    if (gok(self, 0x20) && rd32(self + 0xC) == rd32(self + 0x1C)) hle_ret(0x6670C0u);
    else hle_continue(0x5B26E0u);
}
static void script_pop(void) {
    u32 self = C.r[ECX];
    if (gok(self, 0x20) && rd32(self + 0xC) == rd32(self + 0x1C)) {
        emu_log("script: endif without an if, let be");
        hle_ret(0);
    } else hle_continue(0x4A0E60u);
}
/* inline hook replacing mov ebx,[ebp-8]; mov ecx,[ebp-0x40] */
static void script_see(void) {
    u32 ebx = gok(C.r[EBP] - 8, 4) ? rd32(C.r[EBP] - 8) : 0;
    C.r[EBX] = ebx;
    C.r[ECX] = gok(C.r[EBP] - 0x40, 4) ? rd32(C.r[EBP] - 0x40) : 0;
    if (ebx) { hle_ret(ebx); return; }
    emu_log("script: nobody there to look at");
    C.r[ESP] += 4;                          /* drop the return address, we jump past the block */
    hle_continue(0x5AAB3Du);
}
static u32 first_speaker(void) {
    int n = (int)rd32(0x92C954u);
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++) {
        u32 id = rd32(0x92C8BCu + 4 * (u32)i);
        if (id >= 64) continue;
        u32 ch = 0x91C83Cu + id * 0x804u;
        if (!gok(ch, 0x6F8)) continue;
        u32 v = rd32(ch + 0x6F4);
        if (v) return v;
    }
    u32 last = 0;
    for (int i = 0; i < 6; i++) {
        u32 v = rd32(0x93018Cu + (u32)i * 0xC8u);
        last = v;
        if (v) return v;
    }
    return last;                            /* may still be 0 */
}
/* inline hook replacing mov [ebp-0x4E4],eax */
static void script_say(void) {
    u32 ebx = C.r[EAX];
    if (!ebx) {
        ebx = first_speaker();
        emu_log("script: the one to speak is not in this battle");
    }
    C.r[EBX] = ebx;
    if (gok(C.r[EBP] - 0x4E4, 4)) wr32(C.r[EBP] - 0x4E4, ebx);
    hle_ret(ebx);
}

/* ---- hook installation ------------------------------------------------- */
static void hook_call(u32 site, u32 expected, const char *name) {
    u32 thunk = hle_lookup("arcexe", name);
    if (!thunk || !gok(site, 5)) { emu_log("script: %s: game code not as expected, left alone", name); return; }
    u32 target = site + 5 + rd32(site + 1);
    if (rd8(site) != 0xE8 || (target != expected && !(target >= THUNK_BASE && target < THUNK_BASE + MAX_THUNKS * 4))) {
        emu_log("script: %s: game code not as expected, left alone", name);
        return;
    }
    if (target == thunk) return;
    wr32(site + 1, thunk - site - 5);
    jit_flush();
}
/* replace 6 original bytes with call thunk; nop (a loaded state may hold our own hook,
   possibly at a thunk address from a previous run) */
static void hook_inline(u32 site, const u8 orig[6], const char *name) {
    u32 thunk = hle_lookup("arcexe", name);
    if (!thunk || !gok(site, 6)) { emu_log("script: %s: game code not as expected, left alone", name); return; }
    int is_orig = 1;
    for (int i = 0; i < 6; i++) if (rd8(site + (u32)i) != orig[i]) is_orig = 0;
    if (!is_orig) {
        u32 target = site + 5 + rd32(site + 1);         /* call at site, 5 bytes, then nop */
        if (rd8(site) != 0xE8 || rd8(site + 5) != 0x90 ||
            !(target >= THUNK_BASE && target < THUNK_BASE + MAX_THUNKS * 4)) {
            emu_log("script: %s: game code not as expected, left alone", name);
            return;
        }
        if (target == thunk) return;
    }
    wr8(site, 0xE8);
    wr32(site + 1, thunk - site - 5);
    wr8(site + 5, 0x90);
    jit_flush();
}

/* ---- world-map point table in RAM -------------------------------------- */
static int read_name(u32 p, u32 len, char out[64]) {
    if (len >= 0x40) return 0;
    if (!len) { out[0] = 0; return 1; }
    if (!gok(p, len)) return 0;
    for (u32 i = 0; i < len; i++) out[i] = (char)rd8(p + i);
    out[len] = 0;
    return 1;
}
static void fix_worldmap_ram(void) {
    int count = (int)rd32(0x934EECu);
    if (count < 1 || count > 0x200) return;
    for (int i = 0; i < count; i++) {
        u32 e = 0x9353A0u + (u32)i * 0x5Cu;
        if (!gok(e, 0x38)) continue;
        char name1[64], name2[64];
        if (!read_name(rd32(e + 0xC), rd32(e + 0x10), name1)) continue;
        u32 p2 = rd32(e + 0x24);
        if (!read_name(p2, rd32(e + 0x28), name2)) continue;
        s32 x = (s32)rd32(e + 0x30), y = (s32)rd32(e + 0x34);
        if ((!strcmp(name1, "lachfield03") || !strcmp(name1, "2_lachfield03")) && x == 679 && y == -42) {
            wr32(e + 0x30, 376); wr32(e + 0x34, (u32)-41);
        } else if ((!strcmp(name1, "merhemfield02-2") || !strcmp(name1, "2_merhemfield02-2")) && x == -3946 && y == 352) {
            wr32(e + 0x30, (u32)-394);
        } else if (!strcmp(name1, "final_field04") && !strcmp(name2, "merhem_field01_final") &&
                   rd32(e + 0x2C) >= 0x16 && gok(p2 - 1, 1) && rd8(p2 - 1) == 0 && gok(p2, 0x17)) {
            const char *s = "2_merhem_field01_final";    /* 22 chars, in place */
            for (int k = 0; k < 22; k++) wr8(p2 + (u32)k, (u8)s[k]);
            wr8(p2 + 22, 0);
            wr32(e + 0x28, 0x16);
        }
    }
}

static void scriptfix_apply(void) {
    if (!M) return;
    hook_call(0x5B3B4Fu, 0x5B26E0u, "script_top");
    hook_call(0x5B3CCBu, 0x5B26E0u, "script_top");
    hook_call(0x5B3E8Bu, 0x4A0E60u, "script_pop");
    hook_call(0x5B416Eu, 0x4A0E60u, "script_pop");
    static const u8 see_orig[6] = { 0x8B, 0x45, 0xF8, 0x8B, 0x4D, 0xC0 };
    static const u8 say_orig[6] = { 0x89, 0x85, 0x1C, 0xFB, 0xFF, 0xFF };
    hook_inline(0x5AAAEFu, see_orig, "script_see");
    hook_inline(0x5B0B55u, say_orig, "script_say");
    fix_worldmap_ram();
}
void scriptfix_init(void) {
    hle_register("arcexe", "script_top", 0, script_top);
    hle_register("arcexe", "script_pop", 0, script_pop);
    hle_register("arcexe", "script_see", 0, script_see);
    hle_register("arcexe", "script_say", 0, script_say);
    state_on_load(scriptfix_apply);
    scriptfix_apply();
}
