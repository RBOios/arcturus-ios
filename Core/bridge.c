/* Doors of an upper floor that let out onto a bridge or balcony. Such a floor is the top of a collision box of a model, not
   ground, and the game only takes a top for the floor when it is less than 1 unit above the one who stands there
   (0x40D60C: y - 1 < top; heights grow downwards). Some scripts give a height that is 1 to 2.3 units under the bridge's top
   ("moveto dome1 267 -344 -65", top -66.27), others none at all, which means the ground far below: the party then falls to
   the street. All places a script sends the party to were tried against the game's files; these are the ones where a bridge
   or balcony is right at the spot and was missed. The party is put a little above it and settles on it by itself.

   The arrival (0x47B68D) reads x 0x8FE2B8, z 0x8FE2B0 and height 0x8FE2B4 (-1 = none) after its call at 0x47B859: that call
   is led through here. */
#include "emu.h"
#include "state.h"

#define CALL_AT 0x47B859u
#define CALL_TO 0x45C0D6u
#define TO_X 0x8FE2B8u
#define TO_Z 0x8FE2B0u
#define TO_Y 0x8FE2B4u

static const struct { s16 x, z, y, to; } FIX[] = {
    { 267, -344, -65, -67 }, { 247, -344, -65, -67 },     /* dome1: the bridge between the two inns */
    { 185, -216, -43, -45 },                              /* martuinie: the passage between the two inns */
    { 53, -223, -47, -49 },                               /* 2_martuinie: the tavern's upper floor */
    { -105, 188, -25, -27 },                              /* answers: the first inn's second room */
    { -67, -115, -1, -2 },                                /* sardis, 2_sardis: the inn's upper floor */
    { -77, 373, -1, 26 },                                 /* 2_philadelphia: the first inn's upper floor */
    { 265, 265, -1, 33 },                                 /* 2_philadelphia: the tavern's upper floor */
};
static float fl(u32 a) { u32 v = rd32(a); float f; memcpy(&f, &v, 4); return f; }
static void arrive(void) {
    float x = fl(TO_X), z = fl(TO_Z), y = fl(TO_Y);
    for (int i = 0; i < (int)(sizeof FIX / sizeof *FIX); i++) if (x == FIX[i].x && z == FIX[i].z && y == FIX[i].y) {
        float t = FIX[i].to; u32 v; memcpy(&v, &t, 4); wr32(TO_Y, v); emu_log("bridge: (%d, %d) from height %d to %d", FIX[i].x, FIX[i].z, FIX[i].y, FIX[i].to); break;
    }
    hle_continue(CALL_TO);                                /* the stack is as the call left it */
}
static void apply(void) {
    u32 t = hle_lookup("arcexe", "bridge_arrive"), to = CALL_AT + 5 + rd32(CALL_AT + 1);      /* a loaded state may have moved our address */
    if (!t || rd8(CALL_AT) != 0xE8 || (to != CALL_TO && (to < THUNK_BASE || to >= THUNK_BASE + MAX_THUNKS * 4))) { emu_log("bridge: game code not as expected, left alone"); return; }
    if (to != t) { wr32(CALL_AT + 1, t - CALL_AT - 5); jit_flush(); }
}
void bridge_init(void) { hle_register("arcexe", "bridge_arrive", 0, arrive); state_on_load(apply); apply(); }
