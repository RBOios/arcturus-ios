/* Cheats, ported from Android v1.3.28 (see android-port-v1328/NATIVE_ANALYSIS.md §2).
   Code patches are only written when every site holds either the original or the patched
   bytes, so a different exe build is left alone (ready stays 0 and every entry point is a
   no-op).  Patches are applied outside translated code: cheat_tick() (input polling) asks
   the CPU loop to stop, cheat_service() (between cpu_exec runs) steps the interpreter out
   of the patched regions before writing.  Flag meanings are the analysis' best reading:
     bit0 invincible, bit1 magic/CP refill, bit2 one-hit battle win, bit3 no contact battle
   plus an experience/money multiplier on two guest counters and one-shot heal/money. */
#include "emu.h"
#include "state.h"

static volatile int apply_pending, ready, flags, mult = 1;
static volatile int pending_do;            /* bit0 heal, bit1 money */
static u32 prev_counter[2];

#define FRAME_PTR   0x6A4758u
#define VT_FIELD    0x629D70u
#define PARTY_N     0x92C954u
#define PARTY_IDS   0x92C8BCu
#define CHAR_BASE   0x91C83Cu
#define CHAR_STRIDE 0x804u
#define GOLD        0x91C800u
static const u32 COUNTER[2] = { 0x919574u, 0x919578u };

/* the field frame is up and the party list is sane */
static int valid_party(u32 *frame_out, int *n_out) {
    if (!M) return 0;
    u32 frame = rd32(FRAME_PTR);
    if (!gok(frame, 0x98F) || rd32(frame) != VT_FIELD) return 0;
    int n = (int)rd32(PARTY_N);
    if (n < 1 || n > 16) return 0;
    for (int i = 0; i < n; i++) if (rd32(PARTY_IDS + 4 * (u32)i) > 0x1F) return 0;
    if (frame_out) *frame_out = frame;
    if (n_out) *n_out = n;
    return 1;
}

/* ---- code patches ---------------------------------------------------- */
static const u8 je5[] = { 0x74, 0x05 }, nop2[] = { 0x90, 0x90 }, je1f[] = { 0x74, 0x1F };
static const u8 p3_orig[] = { 0x83,0x7D,0x0C,0x01,0x74,0x0C,0x83,0x7D,0x0C,0x02,0x74,0x06,
                              0x83,0x7D,0x0C,0x04,0x75,0x32,0x68,0x6C,0x9F,0x66,0x00 };
static const u8 p3_patch[] = { 0x81,0x7D,0x0C,0x80,0x00,0x00,0x00,0x75,0x09,0x8B,0x45,0x08,
                               0x83,0x78,0x2C,0x00,0x7E,0x32,0xE9,0xB0,0x03,0x00,0x00 };
/* contact-battle trigger: three getter calls checking +0x910/+0x87C/+0x934, patched to
   reuse the first result and skip the trigger when the contact object's +0x114 is -1 */
static const u8 p4_orig[] = { 0x8B,0x4D,0xF8,0xE8,0x9E,0x48,0x00,0x00,0x83,0xB8,0x10,0x09,0x00,0x00,0x00,0x75,0x66,
                              0x8B,0x4D,0xF8,0xE8,0x8D,0x48,0x00,0x00,0x83,0xB8,0x7C,0x08,0x00,0x00,0x00,0x75,0x55,
                              0x8B,0x4D,0xF8,0xE8,0x7C,0x48,0x00,0x00,0x83,0xB8,0x34,0x09,0x00,0x00,0x00,0x75,0x44 };
static const u8 p4_patch[] = { 0x8B,0x4D,0xF8,0xE8,0x9E,0x48,0x00,0x00,0x83,0xB8,0x10,0x09,0x00,0x00,0x00,0x75,0x66,
                               0x83,0xB8,0x7C,0x08,0x00,0x00,0x00,0x75,0x5D,
                               0x83,0xB8,0x34,0x09,0x00,0x00,0x00,0x75,0x54,
                               0x8B,0x4D,0xF8,0x83,0xB9,0x14,0x01,0x00,0x00,0xFF,0x74,0x48,0x90,0x90,0x90,0x90 };
static const u8 p5_orig[] = { 0x8B,0x4D,0xF8,0xE8,0xC5,0xAD,0xFF,0xFF,0x83,0xB8,0x10,0x09,0x00,0x00,0x00,0x75,0x66,
                              0x8B,0x4D,0xF8,0xE8,0xB4,0xAD,0xFF,0xFF,0x83,0xB8,0x7C,0x08,0x00,0x00,0x00,0x75,0x55,
                              0x8B,0x4D,0xF8,0xE8,0xA3,0xAD,0xFF,0xFF,0x83,0xB8,0x34,0x09,0x00,0x00,0x00,0x75,0x44 };
static const u8 p5_patch[] = { 0x8B,0x4D,0xF8,0xE8,0xC5,0xAD,0xFF,0xFF,0x83,0xB8,0x10,0x09,0x00,0x00,0x00,0x75,0x66,
                               0x83,0xB8,0x7C,0x08,0x00,0x00,0x00,0x75,0x5D,
                               0x83,0xB8,0x34,0x09,0x00,0x00,0x00,0x75,0x54,
                               0x8B,0x4D,0xF8,0x83,0xB9,0x14,0x01,0x00,0x00,0xFF,0x74,0x48,0x90,0x90,0x90,0x90 };
_Static_assert(sizeof p3_orig == 23 && sizeof p3_patch == 23, "patch 3 length");
_Static_assert(sizeof p4_orig == 51 && sizeof p4_patch == 51, "patch 4 length");
_Static_assert(sizeof p5_orig == 51 && sizeof p5_patch == 51, "patch 5 length");

typedef struct { u32 addr; u8 len, mask; const u8 *orig, *patch; } Patch;
static const Patch PATCHES[] = {
    { 0x5479FEu, 2, 1, je5, nop2 },
    { 0x547930u, 2, 1, je5, nop2 },
    { 0x5CE6DAu, 23, 1, p3_orig, p3_patch },
    { 0x467F8Au, 51, 8, p4_orig, p4_patch },
    { 0x471A63u, 51, 8, p5_orig, p5_patch },
};
/* ten more je +0x1f tied to flag bit0 */
static const u32 EXTRA[] = { 0x547DA8u, 0x547E91u, 0x547F22u, 0x548200u, 0x5482E9u,
                             0x54837Au, 0x5486EDu, 0x5487A8u, 0x548AF6u, 0x548BB1u };

static int bytes_eq(u32 a, const u8 *b, int n) {
    if (!gok(a, (u32)n)) return 0;
    for (int i = 0; i < n; i++) if (rd8(a + (u32)i) != b[i]) return 0;
    return 1;
}
static void write_bytes(u32 a, const u8 *b, int n) { for (int i = 0; i < n; i++) wr8(a + (u32)i, b[i]); }

static void cheat_apply(void) {
    if (!M) return;
    apply_pending = 0;
    for (unsigned i = 0; i < sizeof PATCHES / sizeof *PATCHES; i++) {
        const Patch *p = &PATCHES[i];
        if (!bytes_eq(p->addr, p->orig, p->len) && !bytes_eq(p->addr, p->patch, p->len)) goto unexpected;
    }
    for (unsigned i = 0; i < sizeof EXTRA / sizeof *EXTRA; i++)
        if (!bytes_eq(EXTRA[i], je1f, 2) && !bytes_eq(EXTRA[i], nop2, 2)) goto unexpected;
    ready = 1;
    int f = flags, changed = 0;
    for (unsigned i = 0; i < sizeof PATCHES / sizeof *PATCHES; i++) {
        const Patch *p = &PATCHES[i];
        const u8 *want = f & p->mask ? p->patch : p->orig;
        if (!bytes_eq(p->addr, want, p->len)) { write_bytes(p->addr, want, p->len); changed = 1; }
    }
    for (unsigned i = 0; i < sizeof EXTRA / sizeof *EXTRA; i++) {
        const u8 *want = f & 1 ? nop2 : je1f;
        if (!bytes_eq(EXTRA[i], want, 2)) { write_bytes(EXTRA[i], want, 2); changed = 1; }
    }
    if (changed) jit_flush();
    return;
unexpected:
    ready = 0;
    emu_log("cheat: game code not as expected, left alone");
}

/* eip inside (or just past) a patch site: do not rewrite code under the CPU */
static int eip_danger(u32 eip) {
    static const u32 range[][2] = { { 0x46C830u, 0x46C83Fu }, { 0x467F8Bu, 0x467FBDu },
                                    { 0x471A64u, 0x471A96u }, { 0x5CE6DBu, 0x5CE6F1u } };
    static const u32 exact[] = { 0x547931u, 0x5479FFu, 0x547DA9u, 0x547E92u, 0x547F23u, 0x548201u,
                                 0x5482EAu, 0x54837Bu, 0x5486EEu, 0x5487A9u, 0x548AF7u, 0x548BB2u };
    for (unsigned i = 0; i < sizeof range / sizeof *range; i++)
        if (eip >= range[i][0] && eip <= range[i][1]) return 1;
    for (unsigned i = 0; i < sizeof exact / sizeof *exact; i++) if (eip == exact[i]) return 1;
    return 0;
}

/* called between cpu_exec runs, when no translated code is executing */
void cheat_service(void) {
    if (!apply_pending) return;
    for (int i = 0; i < 200 && C.stop == 0 && eip_danger(C.eip); i++) interp_one();
    if (eip_danger(C.eip)) return;          /* try again next time */
    cheat_apply();
}

/* ---- per-frame tick (input polling) ---------------------------------- */
static void fill(u32 ch, u32 cur, u32 max) {
    s32 mx = (s32)rd32(ch + max), cu = (s32)rd32(ch + cur);
    if (mx > 0 && cu < mx) wr32(ch + cur, (u32)mx);
}
static void map_name(u32 frame, char out[32]) {
    out[0] = 0;
    u32 ctx = rd32(frame + 8);
    if (!gok(ctx, 0xF0)) return;
    u32 p = rd32(ctx + 0xE0), len = rd32(ctx + 0xE4);   /* std::string at ctx+0xDC */
    if (len >= 0x20 || !gok(p, len)) return;
    for (u32 i = 0; i < len; i++) { u8 c = rd8(p + i); out[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
    out[len] = 0;
}

void cheat_tick(void) {
    if (apply_pending) C.stop = 1;          /* make cheat_service get its chance */
    if (!ready) return;
    int m = mult;
    for (int i = 0; i < 2; i++) {           /* experience / money counters */
        u32 cur = rd32(COUNTER[i]);
        if (m >= 2 && cur <= 999999 && cur > prev_counter[i]) {
            u32 v = prev_counter[i] + (cur - prev_counter[i]) * (u32)m;
            cur = v > 999999 ? 999999 : v;
        }
        wr32(COUNTER[i], cur);
        prev_counter[i] = cur;              /* spending lowers it too, so re-earning multiplies again */
    }
    int f = flags;
    if (!(f | pending_do)) return;
    u32 frame; int party_n;
    if (!valid_party(&frame, &party_n)) return;
    int in_battle = (rd32(frame + 0x64) & ~1u) == 2;    /* screen mode 2 or 3 */

    if ((f & 3) && party_n > 0) {
        for (int i = 0; i < party_n; i++) {
            u32 ch = CHAR_BASE + rd32(PARTY_IDS + 4 * (u32)i) * CHAR_STRIDE;
            if (!gok(ch, 0x6F8)) continue;
            if ((f & 1) && !(rd8(ch + 0x69C) & 0x80)) {         /* not dead/down */
                u32 ptr = rd32(ch + 0x6F4);
                int skip = in_battle && gok(ptr, 0x58) &&
                           (rd32(ptr + 0x54) == 10008 || rd32(ptr + 0x54) == 10027);
                if (!skip) { fill(ch, 0x2C, 0x30); fill(ch, 0x34, 0x38); }
            }
            if (f & 2) {
                fill(ch, 0x3C, 0x40); fill(ch, 0x44, 0x48); fill(ch, 0x4C, 0x50);
                if (in_battle && (s32)rd32(ch + 0x54) < 100) wr32(ch + 0x54, 100);
            }
        }
    }
    if ((f & 4) && in_battle) {             /* enemies drop to 1, except where that breaks the scene */
        char map[32]; map_name(frame, map);
        if (strcmp(map, "tran_training") && strcmp(map, "emperor_dungeon07") && strcmp(map, "2_lachry_vally02")) {
            int force = (s32)rd32(frame + 0x524) == -1;
            for (int i = 0; i < 6; i++) {
                u32 base = 0x93017Cu + (u32)i * 0xC8;
                s32 cur = (s32)rd32(base), max = (s32)rd32(base + 4);
                if (cur >= 2 && (force || cur < max)) wr32(base, 1);
            }
        }
    }
    if (__atomic_fetch_and(&pending_do, ~2, __ATOMIC_SEQ_CST) & 2) wr32(GOLD, 999999);
    if ((pending_do & 1) && rd32(frame + 0x34) == 0) {          /* else keep the bit and retry next tick */
        __atomic_fetch_and(&pending_do, ~1, __ATOMIC_SEQ_CST);
        u32 saved = C.r[ECX]; C.r[ECX] = 0x91C4E0u;
        guest_call(0x5CD18Au, 0, NULL);
        C.r[ECX] = saved;
    }
}

/* ---- frontend API ----------------------------------------------------- */
void emu_set_cheats(int f, int m) {
    flags = f & 0xF;
    mult = m > 10 ? 10 : m;
    if (mult < 2) mult = 1;
    apply_pending = 1;
}
int emu_cheat_do(int what) {
    if (!ready || !valid_party(NULL, NULL)) return 0;
    __atomic_or_fetch(&pending_do, what & 3, __ATOMIC_SEQ_CST);
    return 1;
}
int emu_cheat_gold(void) {
    if (!ready) return -2;
    if (!valid_party(NULL, NULL)) return -1;
    int g = (int)rd32(GOLD);
    return g > 0 ? g : 0;
}

static void cheat_on_load(void) {
    prev_counter[0] = rd32(COUNTER[0]);
    prev_counter[1] = rd32(COUNTER[1]);
    __atomic_exchange_n(&pending_do, 0, __ATOMIC_SEQ_CST);
    cheat_apply();
}
void cheat_init(void) {
    prev_counter[0] = prev_counter[1] = 0;
    __atomic_exchange_n(&pending_do, 0, __ATOMIC_SEQ_CST);
    state_on_load(cheat_on_load);
    cheat_apply();
}
