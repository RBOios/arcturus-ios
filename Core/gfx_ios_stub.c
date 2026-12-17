/* iOS milestone 1: headless renderer stub.
   Replaces gfx.c (EGL + AHardwareBuffer, Android only) so the core builds and runs on iOS
   before the EAGL renderer lands. Frames are counted and paced at 60 Hz, nothing is drawn.
   This exists to measure interpreter speed and memory behaviour on a real device. */
#include "gfx.h"
#include <string.h>

static int scale = 1;
static unsigned long frame_no;
static double fps_v;
static u64 fps_t;
static int fps_n;
static u64 next_tick;

int gfx_ready(void) { return 1; }
void gfx_set_scale(int s) { if (s >= 1 && s <= 4) scale = s; }
int gfx_scale(void) { return scale; }
void gfx_reset(void) { }
void gfx_draw(const GState *s, const GVert *v, int n) { (void)s; (void)v; (void)n; }
void gfx_clear(int color, int depth, float r, float g, float b, float z, int x0, int y0, int x1, int y1)
{ (void)color; (void)depth; (void)r; (void)g; (void)b; (void)z; (void)x0; (void)y0; (void)x1; (void)y1; }
void gfx_tex_dirty(int surf) { (void)surf; }
void gfx_tex_free(int surf) { (void)surf; }
void gfx_read565(u16 *dst, int pitch) { for (int y = 0; y < GH; y++) memset((u8 *)dst + (size_t)y * pitch, 0, GW * 2); }
void gfx_write565(const u16 *now, const u16 *before, int pitch) { (void)now; (void)before; (void)pitch; }
void gfx_write_rect(const u16 *now, int pitch, int x0, int y0, int x1, int y1)
{ (void)now; (void)pitch; (void)x0; (void)y0; (void)x1; (void)y1; }
void gfx_glyph(int font, u32 idx, const u8 *alpha, int cols, int x, int y, int skip, u32 rgb)
{ (void)font; (void)idx; (void)alpha; (void)cols; (void)x; (void)y; (void)skip; (void)rgb; }
void gfx_image(const u32 *rgba, int w, int h, int x, int y) { (void)rgba; (void)w; (void)h; (void)x; (void)y; }
void gfx_snapshot(u32 *rgba) { memset(rgba, 0, 640 * 480 * 4); }
void gfx_service(void) { }

void gfx_flip(void) {
    frame_no++;
    u64 tn = host_us();
    fps_n++;
    if (tn - fps_t > 1000000) { fps_v = fps_n * 1e6 / (double)(tn - fps_t); fps_n = 0; fps_t = tn; }
}

double gfx_fps(void) { return fps_v; }

/* Pace flips at 60 Hz of host time so CPU% in emu_perf shows interpreter headroom. */
int gfx_vblank_wait(void) {
    extern double emu_speed;
    if (emu_speed > 1.01) { next_tick = 0; return 0; }
    u64 now = host_us();
    if (!next_tick || now > next_tick + 50000) { next_tick = now + 16667; return 0; }
    if (now < next_tick) return (int)(next_tick - now) + 1;
    next_tick += 16667;
    return 0;
}

int emu_view_frame(int *w, int *h, int *is_new) { *w = GW; *h = GH; *is_new = 0; return 0; }
void emu_view_reset(void) { }
int emu_get_frame(uint32_t *rgba, int *seq) { (void)seq; memset(rgba, 0, 640 * 480 * 4); return 0; }
