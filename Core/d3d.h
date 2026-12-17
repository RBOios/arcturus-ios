#pragma once
#include "emu.h"
u32  hle_vtbl(const char *dll, const char *iface, int n, const int *nargs, hle_fn *fns);
void com_unimpl(void); void com_ok(void); void com_one(void);
u32  d3d_make_surface(u32 w, u32 h);              /* RGB565 system memory surface (IDirectDrawSurface4) */
int  d3d_surface_info(u32 iface, u32 *bits, u32 *pitch, u32 *w, u32 *h);
void d3d_surface_changed(u32 iface);
