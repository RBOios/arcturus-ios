/* Talking range. The game looks for someone to talk to at one point a little ahead of the leader:
     people (villagers):   8 units ahead, |dx|+|dz| under 8 and |dy| under 8      (0x47C5AF, reach: double at 0x629C80)
     other characters:     7 units ahead, inside the character's box plus 5 units (0x47C6D9, reach: double at 0x629C90,
                           margin: the float 5.0 at 0x629C88, which the rest of the game shares too)
   So the confirm button only talks when the leader all but touches someone and faces them squarely. Wider levels move the
   point a little further ahead and grow the tolerance around it. The margin gets a float of its own in the padding at the
   end of .rdata so the shared 5.0 stays as it is. Code bytes are only written when they are what we expect, and outside
   translated code (before the run, after a state load, or between two runs of the CPU loop).
   In the field the game's first key (Ctrl) jumps and the second (Alt) examines / talks; talk_near() lets the confirm
   button talk when the second key would reach someone, and jump otherwise. */
#include "emu.h"
#include "api.h"
#include "state.h"
#include <string.h>
#include <math.h>

#define NPC_REACH   0x629C80u   /* double 8.0 */
#define OBJ_REACH   0x629C90u   /* double 7.0 */
#define OBJ_MARGIN  0x629C88u   /* float 5.0, shared */
#define OWN_MARGIN  0x64DFF0u   /* zero padding after .rdata */
#define NPC_SUM_IMM 0x47C699u   /* cmp esi, 8 */
#define NPC_DY_IMM  0x47C6B5u   /* cmp eax, 8 */
static const u32 MARGIN_REF[4] = { 0x47C7A7u, 0x47C7C8u, 0x47C7E7u, 0x47C808u };   /* disp32 of fadd/fsub [0x629C88] */

/* reach ahead, |dx|+|dz| limit, |dy| limit; reach and margin for the other characters */
static const struct { double npc_reach; u8 sum, dy; double obj_reach; float margin; } LV[3] = {
    { 8.0, 8, 8, 7.0, 5.0f },        /* as the game was made */
    { 11.0, 20, 24, 10.0, 10.0f },   /* wide */
    { 15.0, 30, 32, 13.0, 15.0f },   /* very wide */
};
static volatile int level = 1, dirty = 1;

static int ours(void) {
    if (rd8(NPC_SUM_IMM - 2) != 0x83 || rd8(NPC_SUM_IMM - 1) != 0xFE || rd8(NPC_DY_IMM - 2) != 0x83 || rd8(NPC_DY_IMM - 1) != 0xF8) return 0;
    for (int i = 0; i < 4; i++) { u32 d = rd32(MARGIN_REF[i]); if (d != OBJ_MARGIN && d != OWN_MARGIN) return 0; }
    return 1;
}
static void wrd(u32 a, double v) { u64 b; memcpy(&b, &v, 8); wr32(a, (u32)b); wr32(a + 4, (u32)(b >> 32)); }
static void apply_range(void) {
    dirty = 0;
    if (!ours()) { static int said; if (!said++) emu_log("talk: game code not as expected, range left alone"); return; }
    int l = level < 0 || level > 2 ? 1 : level;
    int code = rd8(NPC_SUM_IMM) != LV[l].sum || rd8(NPC_DY_IMM) != LV[l].dy || rd32(MARGIN_REF[0]) != OWN_MARGIN;
    wrd(NPC_REACH, LV[l].npc_reach); wrd(OBJ_REACH, LV[l].obj_reach);
    u32 m; memcpy(&m, &LV[l].margin, 4); wr32(OWN_MARGIN, m);
    if (code) {
        wr8(NPC_SUM_IMM, LV[l].sum); wr8(NPC_DY_IMM, LV[l].dy);
        for (int i = 0; i < 4; i++) wr32(MARGIN_REF[i], OWN_MARGIN);
        jit_flush();
    }
    emu_log("talk: range level %d", l);
}
static float fl(u32 a) { u32 v = rd32(a); float f; memcpy(&f, &v, 4); return f; }
/* Would the game's "examine / talk" key reach a villager who has something to say? Same test as 0x47C5AF: a point
   reach ahead of the leader (by its facing), |dx|+|dz| and |dy| under the limits; only people with a talk script count,
   so the party following the leader never does. The game's objects are in a std::list at ctx+0x18 (node: next, prev, obj). */
static u32 find_target(u32 ctx, u32 pl) {
    if (!gok(ctx, 0x34) || !gok(pl, 0x18)) return 0;
    int l = level < 0 || level > 2 ? 1 : level;
    double a = fl(pl + 0x14) * 3.14159265358979 / 180, R = LV[l].npc_reach;
    float px = fl(pl + 4), py = fl(pl + 8), pz = fl(pl + 0xC);
    float qx = (float)(px + sin(a) * R), qz = (float)(pz - cos(a) * R);
    u32 head = rd32(ctx + 0x18 + 4); if (!head || !gok(head, 12)) return 0;
    u32 best = 0; float best_score = 1e30f; int n = 0;
    for (u32 nd = rd32(head); nd && nd != head && n < 0xF9F && gok(nd, 12); nd = rd32(nd), n++) {
        u32 o = rd32(nd + 8); if (!o || o == pl || !gok(o, 0x144) || rd32(o) != 0x630670 || (int)rd32(o + 0x140) == -1) continue;
        float ox = fl(o + 4), oy = fl(o + 8), oz = fl(o + 0xC);
        if ((int)fabsf(py - oy) >= LV[l].dy) continue;
        if ((int)fabsf(qx - ox) + (int)fabsf(qz - oz) >= LV[l].sum) continue;
        float dx = ox - qx, dz = oz - qz, score = dx * dx + dz * dz;
        if (score < best_score) { best_score = score; best = o; }
    }
    return best;
}
int talk_near(void) {
    u32 fr = rd32(0x6A4758); if (!fr || !gok(fr, 12)) return 0; u32 ctx = rd32(fr + 8); if (!ctx) return 0; u32 pl = rd32(ctx + 0x30); if (!pl) return 0;
    return find_target(ctx, pl) != 0;
}
static void talk_person(void) {
    if (level == 0) { hle_continue(0x47C5AF); return; }
    u32 obj = find_target(C.r[ECX], ARG(0));
    if (obj) hle_ret(obj); else hle_continue(0x47C5AF);
}
static void talk_other(void) { hle_continue(0x47C6D9); }
static void hook_call(u32 site, u32 expected, const char *name) {
    u32 thunk = hle_lookup("arcexe", name);
    if (!thunk || !gok(site, 5) || rd8(site) != 0xE8) { emu_log("talk: %s: game code not as expected, left alone", name); return; }
    u32 target = site + 5 + rd32(site + 1);
    if (target == thunk) return;
    if (target != expected && !(target >= THUNK_BASE && target < THUNK_BASE + MAX_THUNKS * 4)) {
        emu_log("talk: %s: game code not as expected, left alone", name); return;
    }
    wr32(site + 1, thunk - site - 5); jit_flush();
}
static void apply_all(void) {
    apply_range();
    hook_call(0x5AA57F, 0x47C5AF, "talk_person");
    hook_call(0x5AA5FE, 0x47C6D9, "talk_other");
}
void talk_init(void) { hle_register("arcexe", "talk_person", 1, talk_person); hle_register("arcexe", "talk_other", 1, talk_other); state_on_load(apply_all); dirty = 1; apply_all(); }
/* the CPU loop calls this between runs, when no translated code is executing */
void talk_service(void) { if (dirty) apply_range(); }
void emu_set_talk_range(int l) { level = l; dirty = 1; }
