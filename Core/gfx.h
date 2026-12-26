/* OpenGL ES 3 renderer behind the DirectDraw / Direct3D emulation (d3d.c).
   The emulation thread owns a private EGL context and draws into an off-screen target; finished frames go to the
   user interface through hardware buffers. */
#pragma once
#include "emu.h"

#define MAX_SURF 8192
typedef struct { float x, y, z, rhw; u32 diff, spec; float u, v; } GVert;       /* same layout as a D3DTLVERTEX */
typedef struct {                /* everything that decides how a primitive is drawn; compared with memcmp */
    u32 tex;                    /* surface index + 1, 0 = none */
    u8 blend, sblend, dblend, ztest, zwrite, zfunc, atest, afunc;
    u8 aref, ckey, magf, minf, addru, addrv, cull, fog;      /* fog: 0 off, 1 factor in specular alpha, 2 linear, 3 exp, 4 exp2 */
    u8 cop, carg1, carg2, aop, aarg1, aarg2, specular, zbias;
    u8 texalpha, wfog, pad[2];
    u32 fogcolor, tfactor; float fogstart, fogend, fogdens;
} GState;

int  gfx_ready(void);           /* creates the context on first use (emulation thread only) */
void gfx_set_scale(int s);      /* any thread; takes effect with the next frame */
int  gfx_scale(void);
void gfx_reset(void);           /* drop all textures (after loading a state) */
void gfx_draw(const GState *s, const GVert *v, int n);          /* triangle list */
void gfx_clear(int color, int depth, float r, float g, float b, float z, int x0, int y0, int x1, int y1);
void gfx_tex_dirty(int surf);
void gfx_tex_free(int surf);
void gfx_flip(void);
void gfx_read565(u16 *dst, int pitch);                          /* current back buffer, 640x480 */
void gfx_write565(const u16 *now, const u16 *before, int pitch);       /* put changed pixels back */
void gfx_write_rect(const u16 *now, int pitch, int x0, int y0, int x1, int y1);
void gfx_glyph(int font, u32 idx, const u8 *alpha, int cols, int x, int y, int skip, u32 rgb);
void gfx_speech_size(int percent, const int *bounds, int count);   /* any thread; dialogue text size (speech.h): percent 100/115/130/150 (outside 100..150 disables); bounds = count (0..32) obstacle boxes of 4 ints {left, top, right, bottom} in game coordinates (GW x GH, top-left origin), e.g. virtual-pad controls overlapping the picture; NULL when count is 0. At 100% with boxes, the dialogue is redrawn at the same size only when a letter overlaps a box; 100% with no boxes keeps the game's original dialogue box. Changing count/boxes bumps the speech generation (percent alone does not), which emu_view_frame reports as is_new bit1 for frames drawn with the older generation */
void gfx_image(const u32 *rgba, int w, int h, int x, int y);
void gfx_snapshot(u32 *rgba);                                   /* last shown frame */

/* provided by d3d.c: RGBA8 pixels of a surface */
int  d3d_surface_rgba(int surf, u32 **pix, int *w, int *h);
