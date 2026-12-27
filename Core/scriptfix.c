/* The game's script reader (0x5B375D) keeps, per running section, a deque of how its open "if"s came out: "if" and "elseif" put
   one on, "endif" takes one off, "else" and "elseif" look at the top one. What comes after a "choose" is found again by name,
   and when two sections overlap (a way out that speaks by itself, and the praying machine beside it in Tynie) the rest of the
   chosen part runs with another section's deque: the next "endif" then takes from an empty one and reads address 0. The game
   dies there. With nothing on it, an "endif" has nothing to close, and an "else" can only come after a part that was done. */
/* "see2 A B" turns A towards B. That A is there is looked at, that B is there is not: with someone missing from the party the place of
   nobody is read (Dorm, second chapter). A then stays as it stands. */
#include "emu.h"
#include "api.h"
#include "state.h"

#define TOP_FN 0x5B26E0u        /* thiscall: the address of the top one */
#define POP_FN 0x4A0E60u        /* thiscall: takes it off */
static const u32 TOP_AT[2] = { 0x5B3B4Fu, 0x5B3CCBu };      /* else, elseif */
static const u32 POP_AT[2] = { 0x5B3E8Bu, 0x5B416Eu };      /* elseif, endif */
#define NOT_ZERO 0x6670C0u      /* "endi": any int that is not 0 */

static int none(u32 dq) { return rd32(dq + 0x0C) == rd32(dq + 0x1C); }       /* first and one past the last */
static void h_top(void) { if (none(C.r[ECX])) hle_ret(NOT_ZERO); else hle_continue(TOP_FN); }
static void h_pop(void) { if (none(C.r[ECX])) { emu_log("script: endif without an if, let be"); hle_ret(0); } else hle_continue(POP_FN); }

static void lead(u32 at, u32 orig, const char *name) {
    u32 t = hle_lookup("arcexe", name), to = at + 5 + rd32(at + 1);      /* a loaded state may have moved our address */
    if (!t || rd8(at) != 0xE8 || (to != orig && (to < THUNK_BASE || to >= THUNK_BASE + MAX_THUNKS * 4))) { emu_log("script: %s: game code not as expected, left alone", name); return; }
    if (to != t) { wr32(at + 1, t - at - 5); jit_flush(); }
}
/* in the people's message 6 (0x5AA909), "mov eax, [ebp-8]; mov ecx, [ebp-40h]": who is to be looked at, and who looks */
#define SEE_AT   0x5AAAEFu
#define SEE_SKIP 0x5AAB3Du
static const u8 SEE_WAS[6] = { 0x8B, 0x45, 0xF8, 0x8B, 0x4D, 0xC0 };
static void h_see(void) {
    u32 to = rd32(C.r[EBP] - 8); C.r[ECX] = rd32(C.r[EBP] - 0x40);
    if (to) { hle_ret(to); return; }
    emu_log("script: nobody there to look at"); C.r[ESP] += 4; hle_continue(SEE_SKIP);
}
static void see(void) {
    u32 t = hle_lookup("arcexe", "script_see"); int own = rd8(SEE_AT) == 0xE8 && rd8(SEE_AT + 5) == 0x90, was = 1;
    for (int i = 0; i < 6; i++) if (rd8(SEE_AT + i) != SEE_WAS[i]) was = 0;
    if (!t || (!was && !own)) { emu_log("script: script_see: game code not as expected, left alone"); return; }
    if (!own || rd32(SEE_AT + 1) != t - SEE_AT - 5) { wr8(SEE_AT, 0xE8); wr32(SEE_AT + 1, t - SEE_AT - 5); wr8(SEE_AT + 5, 0x90); jit_flush(); }
}
/* a battle's "say A ..." (0x5B0AA2) with A not among the four who fight: the reader leaves without going on to the next line and comes back
   to this one for ever. With Sizz fifth in the party the battle in the subway of Eden stood still. The words name who speaks, so whoever
   does fight says them. Here is "mov [ebp-4E4h], eax", with who was found */
#define SAY_AT   0x5B0B55u
#define SAY_KEEP 0x4E4u
static const u8 SAY_WAS[6] = { 0x89, 0x85, 0x1C, 0xFB, 0xFF, 0xFF };
static void h_say(void) {
    u32 who = C.r[EAX];
    if (!who) {
        for (u32 i = 0, n = rd32(0x92C954); i < n && i < 8 && !who; i++) { u32 c = rd32(0x92C8BC + 4 * i); if (c < 64) who = rd32(0x91C4E0 + c * 0x804 + 0xA50); }
        for (u32 i = 0; i < 6 && !who; i++) who = rd32(0x91C4E0 + 0x13CAC + i * 0xC8);
        emu_log("script: the one to speak is not in this battle");
    }
    wr32(C.r[EBP] - SAY_KEEP, who); hle_ret(who);
}
static void say(void) {
    u32 t = hle_lookup("arcexe", "script_say"); int own = rd8(SAY_AT) == 0xE8 && rd8(SAY_AT + 5) == 0x90, was = 1;
    for (int i = 0; i < 6; i++) if (rd8(SAY_AT + i) != SAY_WAS[i]) was = 0;
    if (!t || (!was && !own)) { emu_log("script: script_say: game code not as expected, left alone"); return; }
    if (!own || rd32(SAY_AT + 1) != t - SAY_AT - 5) { wr8(SAY_AT, 0xE8); wr32(SAY_AT + 1, t - SAY_AT - 5); wr8(SAY_AT + 5, 0x90); jit_flush(); }
}
/* Repair already-parsed worldmap entries in guest RAM when loading an older save state or non-261208 archive (0x934EEC count, 0x9353A8 stride 0x5C). */
#define WM_CNT  0x934EECu
#define WM_BASE 0x9353A8u
#define WM_STEP 0x5Cu
static u32 wm_checked_cnt;
static int wm_str(u32 a, char *out, int cap) {
    if (!gok(a, 16)) return 0;
    u32 p = rd32(a + 4), len = rd32(a + 8);
    if (!len || len >= (u32)cap || !gok(p, len)) return 0;
    memcpy(out, M + p, len); out[len] = 0; return 1;
}
static void fix_worldmap_ram(void) {
    u32 n = rd32(WM_CNT);
    if (!n || n > 512) return;
    wm_checked_cnt = n;
    for (u32 i = 0; i < n; i++) {
        u32 e = WM_BASE + i * WM_STEP;
        char wp[64] = "", mn[64] = "";
        if (!wm_str(e, wp, sizeof wp) || !wm_str(e + 0x18, mn, sizeof mn)) continue;
        s32 x = (s32)rd32(e + 0x28), z = (s32)rd32(e + 0x2C);
        if ((!strcmp(wp, "lachfield03") || !strcmp(wp, "2_lachfield03")) && x == 679 && z == -42) {
            wr32(e + 0x28, 376u); wr32(e + 0x2C, (u32)-41);
            emu_log("script: worldmap RAM %s (679,-42) -> (376,-41)", wp);
        } else if ((!strcmp(wp, "merhemfield02-2") || !strcmp(wp, "2_merhemfield02-2")) && x == -3946 && z == 352) {
            wr32(e + 0x28, (u32)-394);
            emu_log("script: worldmap RAM %s (-3946,352) -> (-394,352)", wp);
        } else if (!strcmp(wp, "final_field04") && !strcmp(mn, "merhem_field01_final")) {
            u32 p = rd32(e + 0x18 + 4), cap = rd32(e + 0x18 + 12);
            if (cap >= 22 && p > 0x10000 && gok(p - 1, 24) && rd8(p - 1) == 0) {
                memcpy(M + p, "2_merhem_field01_final", 23);
                wr32(e + 0x18 + 8, 22);
                emu_log("script: worldmap RAM final_field04 -> 2_merhem_field01_final");
            }
        }
    }
}
void scriptfix_tick(void) {
    if (!M) return;
    u32 n = rd32(WM_CNT);
    if (n && n <= 512 && n != wm_checked_cnt) fix_worldmap_ram();
}
static void on_load(void) {
    wm_checked_cnt = 0; see(); say(); fix_worldmap_ram(); for (int i = 0; i < 2; i++) { lead(TOP_AT[i], TOP_FN, "script_top"); lead(POP_AT[i], POP_FN, "script_pop"); } }
void scriptfix_init(void) { hle_register("arcexe", "script_top", 0, h_top); hle_register("arcexe", "script_pop", 0, h_pop); hle_register("arcexe", "script_see", 0, h_see); hle_register("arcexe", "script_say", 0, h_say); state_on_load(on_load); on_load(); }
