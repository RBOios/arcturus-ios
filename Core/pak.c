/* Reads single files out of the game's data*.pak (directory at the end, LZSS) for the app's own menus */
#include "emu.h"
#include "api.h"
#include "vfs.h"
#include <stdlib.h>

static u32 le(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static int pak_get(const char *pak, const char *name, u8 **out) {
    VFile *f = vfs_open(pak); if (!f) return 0; u32 sz = vfs_size(f); u8 t[9], *d = NULL; int r = 0; size_t nl = strlen(name);
    if (sz > 16 && vfs_read(f, sz - 9, t, 9) == 9) { u32 o = le(t); if (o < sz - 9) { u32 n = sz - 9 - o; d = malloc(n); if (vfs_read(f, o, d, n) == n) for (u32 i = 0; i + 14 < n; i += 14 + d[i] + 1) {
        if (d[i] != nl || i + 14 + nl > n || strncasecmp((char *)d + i + 14, name, nl) || d[i + 1] == 2) continue;
        u32 pos = le(d + i + 2), c = le(d + i + 6), u = le(d + i + 10); if (u > 1u << 24 || c > 1u << 24) break; u8 *s = malloc(c + 4), *q = malloc(u + 4);
        if (vfs_read(f, pos, s, c) == c) {
            if (d[i + 1] != 1) { if (c > u) c = u; memcpy(q, s, c); } else { u32 a = 0, k = 0; while (k < u && a < c) { int fl = s[a++]; for (int b = 0; b < 8 && k < u && a < c; b++) if (!(fl >> b & 1)) q[k++] = s[a++]; else { int w = s[a] | s[a + 1] << 8; a += 2; for (int m = (w >> 12) + 2, g = w & 0xfff; m > 0 && k < u; m--, k++) q[k] = k >= (u32)g ? q[k - g] : 0; } } }
            *out = q; r = (int)u;
        } else free(q);
        free(s); break;
    } } }
    free(d); vfs_close(f); return r;
}
/* newest patch archive first, like the game. Returns the size, 0 if missing; *out is malloc'ed */
int emu_asset(const char *name, uint8_t **out) { char p[32]; for (int i = 99; i >= 20; i--) { snprintf(p, sizeof p, "data%d.pak", i); if (vfs_stat(p, NULL) == 1) { int r = pak_get(p, name, out); if (r) return r; } } return pak_get("data.pak", name, out); }