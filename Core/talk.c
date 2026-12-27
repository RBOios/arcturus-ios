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
static void apply(void) {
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
/* The game takes the first one of its list that is within reach. With its own short reach that is as good as the nearest, but with
   ours a cow next to Ravia was talked to instead of her from nearly every side, and people with nothing to say got in the way.
   The two calls that look for someone (0x5AA57F: people, 0x5AA5FE: other characters) are led through here and get the one closest
   to the line from the leader to the point ahead. */
typedef struct { float x, y, z, qx, qz; int l; } Look;
static Look look(u32 pl, double (*reach)(int)) {
    Look k; k.l = level < 0 || level > 2 ? 1 : level; double a = fl(pl + 0x14) * 3.14159265358979 / 180, R = reach(k.l);
    k.x = fl(pl + 4); k.y = fl(pl + 8); k.z = fl(pl + 0xC); k.qx = (float)(k.x + sin(a) * R); k.qz = (float)(k.z - cos(a) * R); return k;
}
static double npc_reach(int l) { return LV[l].npc_reach; }
static double obj_reach(int l) { return LV[l].obj_reach; }
/* how far (x, z) is off the line the leader looks along, and a little for being further away; one who all but shares the leader's
   place, or is behind, is not the one looked at when there is another ahead */
static float off_line(const Look *k, float x, float z) {
    float dx = k->qx - k->x, dz = k->qz - k->z, n = sqrtf(dx * dx + dz * dz), px = x - k->x, pz = z - k->z; if (n <= 0) return sqrtf(px * px + pz * pz);
    float along = (px * dx + pz * dz) / n, off = fabsf(px * dz - pz * dx) / n; return off + 0.1f * along + (along < 5 ? 0.6f * (5 - along) : 0);
}
/* the game's objects are in a std::list at ctx+0x18 (node: next, prev, obj); only people with a talk script count, so the party
   following the leader never does. Same limits as 0x47C5AF. */
static u32 find_person(u32 ctx, u32 pl) {
    Look k = look(pl, npc_reach); u32 best = 0, head = rd32(ctx + 0x18 + 4); float bs = 0; int n = 0; if (!head) return 0;
    for (u32 nd = rd32(head); nd && nd != head && n < 4000; nd = rd32(nd), n++) {
        u32 o = rd32(nd + 8); if (!o || o == pl || rd32(o) != 0x630670 || (int)rd32(o + 0x140) == -1) continue;
        float x = fl(o + 4), z = fl(o + 0xC); if ((int)fabsf(k.y - fl(o + 8)) >= LV[k.l].dy || (int)fabsf(k.qx - x) + (int)fabsf(k.qz - z) >= LV[k.l].sum) continue;
        float s = off_line(&k, x, z); if (!best || s < bs) { best = o; bs = s; }
    }
    return best;
}
/* the others have a box around them and are in the list at ctx+0x24. Same limits as 0x47C6D9. */
static u32 find_other(u32 ctx, u32 pl) {
    Look k = look(pl, obj_reach); u32 best = 0, head = rd32(ctx + 0x24 + 4); float bs = 0, m = LV[k.l].margin; int n = 0; if (!head) return 0;
    for (u32 nd = rd32(head); nd && nd != head && n < 4000; nd = rd32(nd), n++) {
        u32 o = rd32(nd + 8); if (!o || (int)rd32(o + 0x250) == -1) continue;
        float x = fl(o + 4), z = fl(o + 0xC), x0 = x + fl(o + 0x168), x1 = x + fl(o + 0x16C), z0 = z + fl(o + 0x160), z1 = z + fl(o + 0x164);
        if (!(x1 + m > k.qx && x0 - m < k.qx && z1 + m > k.qz && z0 - m < k.qz)) continue;
        float cx = k.qx < x0 ? x0 : k.qx > x1 ? x1 : k.qx, cz = k.qz < z0 ? z0 : k.qz > z1 ? z1 : k.qz, s = off_line(&k, cx, cz); if (!best || s < bs) { best = o; bs = s; }
    }
    return best;
}
#define PERSON_AT 0x5AA57Fu
#define PERSON_TO 0x47C5AFu
#define OTHER_AT  0x5AA5FEu
#define OTHER_TO  0x47C6D9u
static void h_person(void) { u32 o = level == 0 ? 0 : find_person(C.r[ECX], ARG(0)); if (o) hle_ret(o); else hle_continue(PERSON_TO); }
static void h_other(void) { u32 o = level == 0 ? 0 : find_other(C.r[ECX], ARG(0)); if (o) hle_ret(o); else hle_continue(OTHER_TO); }
static void lead(u32 at, u32 orig, const char *name) {
    u32 t = hle_lookup("arcexe", name), to = at + 5 + rd32(at + 1);      /* a loaded state may have moved our address */
    if (!t || rd8(at) != 0xE8 || (to != orig && (to < THUNK_BASE || to >= THUNK_BASE + MAX_THUNKS * 4))) { emu_log("talk: %s: game code not as expected, left alone", name); return; }
    if (to != t) { wr32(at + 1, t - at - 5); jit_flush(); }
}
/* Would the game's "examine / talk" key reach someone who has something to say? */
int talk_near(void) {
    u32 fr = rd32(0x6A4758); if (!fr) return 0; u32 ctx = rd32(fr + 8); if (!ctx) return 0; u32 pl = rd32(ctx + 0x30); if (!pl) return 0;
    return find_person(ctx, pl) != 0;
}
static void on_load(void) { dirty = 1; apply(); lead(PERSON_AT, PERSON_TO, "talk_person"); lead(OTHER_AT, OTHER_TO, "talk_other"); }
void talk_init(void) { hle_register("arcexe", "talk_person", 1, h_person); hle_register("arcexe", "talk_other", 1, h_other); state_on_load(on_load); on_load(); }
/* the CPU loop calls this between runs, when no translated code is executing */
void talk_service(void) { if (dirty) apply(); }
void emu_set_talk_range(int l) { level = l < 0 ? 0 : l > 2 ? 2 : l; dirty = 1; }
