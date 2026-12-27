/* Cheats, chosen in the app menu. All of them are off unless the player turns them on, and turning one off puts the game's own code
   back byte for byte.

   Characters: h = 0x91C83C + id * 0x804, the party's ids at 0x92C8BC, their number at 0x92C954. The names of the fields are those the
   game's own test commands use (0x5C3DF8 on): +0x20 level, +0x2C / +0x30 hp and its maximum, +0x34 / +0x38 "shp" (the armour bar),
   +0x3C..+0x50 the three kinds of magic points and their maxima, +0x54 cp (up to 100), +0x69C state bits, +0x6F4 the figure on the
   battle field, +0x77C experience. Enemies: six of 0xC8 bytes at 0x93017C: hp, maximum, armour.

   No harm:  the game has a state in which hits leave the last point of hp (bit 0x40: "and eax, 0x40; test; je"). Every such test in
             the party's hit code (0x5478A7) takes that way, so a blow stronger than all hp cannot kill either; the bars are filled up
             in every frame. Bad states are not entered (0x5CE6C7) and the messages "die" and "turn to stone" are not heard. Someone
             whose hp are already gone dies as usual, so switching it on in the middle of a fall leaves nobody half dead.
   No fights: only the two places where a wandering enemy that touches the leader starts a fight (0x467F8A, 0x471A63), and only if its
             fight has no scenes of its own. Fights the story starts, and enemies the story needs, stay as they are.
   One blow: enemies have one point of hp. In a fight with scenes (frame + 0x524 is the line of its ::Event block, -1 without) only
             from the first hit on: scenes such as "hp < 100" and "death" then come in their order. Not in the two fights that end by
             retreating and not in the training ground, where the way to win is part of the lesson.
   Rewards:  experience and gold are summed up at 0x919574 / 0x919578 as enemies fall and handed out when the fight is over: what is
             added there is multiplied. */
#include "emu.h"
#include "api.h"
#include "state.h"
#include "cheat.h"
#include <string.h>

#define PARTY_N   0x92C954u
#define PARTY_ID  0x92C8BCu
#define HERO(id)  (0x91C83Cu + (id) * 0x804u)
#define ENEMY(i)  (0x93017Cu + (u32)(i) * 0xC8u)
#define GOLD      0x91C800u
#define GOLD_MAX  999999u
#define EXP_SUM   0x919574u
#define GOLD_SUM  0x919578u
#define HEALALL   0x5CD18Au

static volatile int flags, reward = 1, dirty = 1; static u32 todo; static u32 seen[2]; static volatile int fits = 1;
extern u32 guest_call(u32 target, int n, const u32 *args);
static int s32at(u32 a) { return (s32)rd32(a); }

/* ---------------- code ---------------- */
typedef struct { u32 at; u8 n, group; u8 was[52], now[52]; } Patch;
static const u32 LAST_POINT[10] = { 0x547DA8, 0x547E91, 0x547F22, 0x548200, 0x5482E9, 0x54837A, 0x5486ED, 0x5487A8, 0x548AF6, 0x548BB1 };
static const Patch PATCH[] = {
    { 0x5479FE, 2, CHEAT_GOD, { 0x74, 0x05 }, { 0x90, 0x90 } },         /* 0x2739 "die" */
    { 0x547930, 2, CHEAT_GOD, { 0x74, 0x05 }, { 0x90, 0x90 } },         /* 0x2749 "turn to stone" */
    /* setting a state: cmp [state], 0x80; jne out; mov eax, [who]; cmp [eax + hp], 0; jle on; out: jmp 0x5CEAA1. The way that
       clears states has left before this point */
    { 0x5CE6DA, 23, CHEAT_GOD,
      { 0x83, 0x7D, 0x0C, 0x01, 0x74, 0x0C, 0x83, 0x7D, 0x0C, 0x02, 0x74, 0x06, 0x83, 0x7D, 0x0C, 0x04, 0x75, 0x32, 0x68, 0x6C, 0x9F, 0x66, 0x00 },
      { 0x81, 0x7D, 0x0C, 0x80, 0x00, 0x00, 0x00, 0x75, 0x09, 0x8B, 0x45, 0x08, 0x83, 0x78, 0x2C, 0x00, 0x7E, 0x32, 0xE9, 0xB0, 0x03, 0x00, 0x00 } },
    /* touching an enemy: the frame is asked for once instead of three times, which leaves room for
       mov ecx, [who]; cmp [ecx + 0x114], -1; je out */
    { 0x467F8A, 51, CHEAT_CALM,
      { 0x8B, 0x4D, 0xF8, 0xE8, 0x9E, 0x48, 0, 0, 0x83, 0xB8, 0x10, 0x09, 0, 0, 0, 0x75, 0x66, 0x8B, 0x4D, 0xF8, 0xE8, 0x8D, 0x48, 0, 0, 0x83, 0xB8, 0x7C, 0x08, 0, 0, 0, 0x75, 0x55,
        0x8B, 0x4D, 0xF8, 0xE8, 0x7C, 0x48, 0, 0, 0x83, 0xB8, 0x34, 0x09, 0, 0, 0, 0x75, 0x44 },
      { 0x8B, 0x4D, 0xF8, 0xE8, 0x9E, 0x48, 0, 0, 0x83, 0xB8, 0x10, 0x09, 0, 0, 0, 0x75, 0x66, 0x83, 0xB8, 0x7C, 0x08, 0, 0, 0, 0x75, 0x5D, 0x83, 0xB8, 0x34, 0x09, 0, 0, 0, 0x75, 0x54,
        0x8B, 0x4D, 0xF8, 0x83, 0xB9, 0x14, 0x01, 0, 0, 0xFF, 0x74, 0x48, 0x90, 0x90, 0x90, 0x90 } },
    { 0x471A63, 51, CHEAT_CALM,
      { 0x8B, 0x4D, 0xF8, 0xE8, 0xC5, 0xAD, 0xFF, 0xFF, 0x83, 0xB8, 0x10, 0x09, 0, 0, 0, 0x75, 0x66, 0x8B, 0x4D, 0xF8, 0xE8, 0xB4, 0xAD, 0xFF, 0xFF, 0x83, 0xB8, 0x7C, 0x08, 0, 0, 0, 0x75, 0x55,
        0x8B, 0x4D, 0xF8, 0xE8, 0xA3, 0xAD, 0xFF, 0xFF, 0x83, 0xB8, 0x34, 0x09, 0, 0, 0, 0x75, 0x44 },
      { 0x8B, 0x4D, 0xF8, 0xE8, 0xC5, 0xAD, 0xFF, 0xFF, 0x83, 0xB8, 0x10, 0x09, 0, 0, 0, 0x75, 0x66, 0x83, 0xB8, 0x7C, 0x08, 0, 0, 0, 0x75, 0x5D, 0x83, 0xB8, 0x34, 0x09, 0, 0, 0, 0x75, 0x54,
        0x8B, 0x4D, 0xF8, 0x83, 0xB9, 0x14, 0x01, 0, 0, 0xFF, 0x74, 0x48, 0x90, 0x90, 0x90, 0x90 } },
};
#define NPATCH (int)(sizeof PATCH / sizeof PATCH[0])
static int is(u32 a, const u8 *b, int n) { for (int i = 0; i < n; i++) if (rd8(a + (u32)i) != b[i]) return 0; return 1; }
static int known(void) {
    for (int i = 0; i < NPATCH; i++) if (!is(PATCH[i].at, PATCH[i].was, PATCH[i].n) && !is(PATCH[i].at, PATCH[i].now, PATCH[i].n)) return 0;
    for (int i = 0; i < 10; i++) { u32 a = LAST_POINT[i]; int v = rd8(a) << 8 | rd8(a + 1); if (v != 0x741F && v != 0x9090) return 0; }
    return 1;
}
static int put(u32 a, const u8 *b, int n) { if (is(a, b, n)) return 0; for (int i = 0; i < n; i++) wr8(a + (u32)i, b[i]); return 1; }
static void apply(void) {
    dirty = 0; fits = known(); if (!fits) { emu_log("cheat: game code not as expected, left alone"); return; }
    static const u8 je[2] = { 0x74, 0x1F }, nop[2] = { 0x90, 0x90 }; int changed = 0, f = flags;
    for (int i = 0; i < NPATCH; i++) changed |= put(PATCH[i].at, f & PATCH[i].group ? PATCH[i].now : PATCH[i].was, PATCH[i].n);
    for (int i = 0; i < 10; i++) changed |= put(LAST_POINT[i], f & CHEAT_GOD ? nop : je, 2);
    if (changed) jit_flush();
}
/* A pause can stop the game anywhere, even between two instructions that are about to be replaced, or in the little function they
   call (0x46C830, it only returns the frame): let it walk out of there first. */
static int inside(void) {
    u32 e = C.eip; if (e >= 0x46C830 && e < 0x46C840) return 1;
    for (int i = 0; i < NPATCH; i++) if (e > PATCH[i].at && e < PATCH[i].at + PATCH[i].n) return 1;
    for (int i = 0; i < 10; i++) if (e == LAST_POINT[i] + 1) return 1;
    return 0;
}

/* ---------------- data, once per game frame ---------------- */
static u32 frame_(void) { u32 f = rd32(0x6A4758); return gok(f, 0x990) && rd32(f) == 0x629D70 ? f : 0; }
static int party(void) { int n = s32at(PARTY_N); if (n < 1 || n > 16) return 0; for (int i = 0; i < n; i++) if (rd32(PARTY_ID + 4 * (u32)i) > 31) return 0; return n; }
static void fill(u32 cur, u32 max) { int m = s32at(max); if (m > 0 && s32at(cur) < m) wr32(cur, (u32)m); }
static int falling(u32 h, int fight) {
    if (rd32(h + 0x69C) & 0x80) return 1; u32 o = rd32(h + 0x6F4); if (!fight || !gok(o, 0x60)) return 0;
    u32 st = rd32(o + 0x54); return st == 0x2718 || st == 0x272B;
}
/* the training ground, and the two fights that end by retreating */
static int lesson(u32 f) {
    static const char *const no[] = { "tran_training", "emperor_dungeon07", "2_lachry_vally02" };
    char m[32] = ""; u32 cx = rd32(f + 8); if (!gok(cx, 0xE8)) return 0; u32 p = rd32(cx + 0xE0), n = rd32(cx + 0xE4); if (!gok(p, 32) || n >= sizeof m) return 0;
    for (u32 i = 0; i < n; i++) { u8 c = rd8(p + i); m[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    for (int i = 0; i < 3; i++) if (!strcmp(m, no[i])) return 1;
    return 0;
}
static u32 more(u32 at, u32 *last, int by) {
    u32 v = rd32(at); if (v > *last && v <= GOLD_MAX && by > 1) { u64 w = *last + (u64)(v - *last) * (u32)by; v = w > GOLD_MAX ? GOLD_MAX : (u32)w; wr32(at, v); }
    return *last = v;
}
void cheat_tick(void) {
    if (dirty) cpu_stop = 1;                    /* a menu closed while the game was in a call from Windows: come out to cheat_service() */
    if (!fits) return;
    more(EXP_SUM, &seen[0], reward); more(GOLD_SUM, &seen[1], reward);
    int f = flags; u32 fr; int n; if (!f && !todo) return;
    if (!(fr = frame_()) || !(n = party())) return;
    int mode = s32at(fr + 0x64), fight = mode == 2 || mode == 3;
    for (int i = 0; i < n && f & (CHEAT_GOD | CHEAT_MAGIC); i++) {
        u32 h = HERO(rd32(PARTY_ID + 4 * (u32)i));
        if (f & CHEAT_GOD && !falling(h, fight)) { fill(h + 0x2C, h + 0x30); fill(h + 0x34, h + 0x38); }
        if (f & CHEAT_MAGIC) { for (u32 k = 0x3C; k < 0x54; k += 8) fill(h + k, h + k + 4); if (fight && s32at(h + 0x54) < 100) wr32(h + 0x54, 100); }
    }
    if (f & CHEAT_BLOW && fight) {
        int scenes = s32at(fr + 0x524) != -1;
        if (!scenes || !lesson(fr)) for (int i = 0; i < 6; i++) { u32 e = ENEMY(i); int hp = s32at(e), max = s32at(e + 4); if (hp > 1 && (!scenes || hp < max)) wr32(e, 1); }
    }
    if (__atomic_fetch_and(&todo, ~(u32)CHEAT_DO_GOLD, __ATOMIC_SEQ_CST) & CHEAT_DO_GOLD) wr32(GOLD, GOLD_MAX);
    /* the game's own "healall"; not while the picture changes from one place to the next */
    if (rd32(fr + 0x34) == 0 && __atomic_fetch_and(&todo, ~(u32)CHEAT_DO_HEAL, __ATOMIC_SEQ_CST) & CHEAT_DO_HEAL) { u32 cx = C.r[ECX]; C.r[ECX] = 0x91C4E0; guest_call(HEALALL, 0, NULL); C.r[ECX] = cx; }
}
/* the emulation thread's loop calls this before it runs game code */
void cheat_service(void) {
    if (!dirty) return; extern void interp_one(void);
    for (int i = 0; i < 200 && inside() && !cpu_halted; i++) interp_one();
    if (!inside()) apply();
}
static void on_load(void) { seen[0] = rd32(EXP_SUM); seen[1] = rd32(GOLD_SUM); __atomic_store_n(&todo, 0, __ATOMIC_SEQ_CST); apply(); }
void cheat_init(void) { seen[0] = seen[1] = 0; todo = 0; state_on_load(on_load); apply(); }

/* ---------------- any thread ---------------- */
void emu_set_cheats(int f, int times) { flags = f & (CHEAT_GOD | CHEAT_MAGIC | CHEAT_BLOW | CHEAT_CALM); reward = times < 1 ? 1 : times > 10 ? 10 : times; dirty = 1; }
int emu_cheat_do(int what) { if (emu_cheat_gold() < 0) return 0; __atomic_or_fetch(&todo, (u32)what & (CHEAT_DO_HEAL | CHEAT_DO_GOLD), __ATOMIC_SEQ_CST); return 1; }
int emu_cheat_gold(void) { if (!fits) return -2; if (!M || !frame_() || !party()) return -1; int g = s32at(GOLD); return g < 0 ? 0 : g; }
