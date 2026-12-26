/* Reflow the game's original column fonts. Preserve explicit line breaks,
   inter-glyph spacing and colour, without modifying the game text or timing. */
#pragma once
#include <stdint.h>
#define SPEECH_LIMIT 512
typedef struct {
    int font, cols, x, y, skip;
    uint32_t idx, color;
    const uint8_t *alpha;
} SpeechLetter;
typedef struct { float x, y; } SpeechPoint;
typedef struct { int percent, count, boxes[32][4]; } SpeechConfig;

/* Each row can use a different gap between controls. Prefer the widest interval. */
static int speech_span(const SpeechConfig *c, int width, int y, int bottom, int *start) {
    int best = 0;
    *start = 0;
    for (int i = -1; i < c->count; i++) {
        int a = i < 0 ? 0 : c->boxes[i][2], b = width;
        if (a < 0 || a >= width) continue;
        for (int k = 0; k < c->count; k++) {
            const int *p = c->boxes[k];
            if (p[1] < bottom && p[3] > y && p[2] > a && p[0] < b) b = p[0];
        }
        if (b > a && b - a > best) { best = b - a; *start = a + 8; }
    }
    return best - 16;
}
/* 1.3.28: at 100% the dialogue is redrawn only when a letter actually
   overlaps a control box; otherwise the game's own dialogue box is left
   exactly as drawn. No boxes (pad hidden, or the original-box setting
   passing none) never overlaps. */
static int speech_overlaps(const SpeechLetter *g, int n, const SpeechConfig *c) {
    for (int i = 0; i < n; i++)
        for (int k = 0; k < c->count; k++) {
            const int *b = c->boxes[k];
            if (g[i].x < b[2] && g[i].x + g[i].cols > b[0] &&
                g[i].y < b[3] && g[i].y + 18 > b[1]) return 1;
        }
    return 0;
}
static int speech_fit(const SpeechLetter *g, int n, SpeechPoint *pos, int width, int height,
                      const SpeechConfig *c, int *top) {
    if (n <= 0 || n > SPEECH_LIMIT || c->percent < 100 || c->percent > 150 ||
        c->count < 0 || c->count > 32 || width < 64 || width > 4096 || height < 128 || height > 4096) return 0;
    for (int i = 0; i < n; i++) {
        if (g[i].cols < 1 || g[i].cols > 18 || g[i].x < 0 || g[i].x >= width) return 0;
        if (i && (g[i].y < g[i-1].y || (g[i].y == g[i-1].y && g[i].x < g[i-1].x))) return 0;
    }
    for (int pct = c->percent; pct >= 100; pct -= 5) {   /* 1.3.28: shrinking may reach 100 */
        int step = (21 * pct + 50) / 100;
        int size = (18 * pct + 99) / 100;
        int first = height - 115;
        for (; first >= height / 7; first -= step) {
            int i = 0;
            for (int y = first; i < n && y + size <= height - 7; y += step) {
                int left;
                int available = speech_span(c,width,y-3,y+size+3,&left);
                int j = i, blank = -1;
                for (; j < n && g[j].y == g[i].y; j++) {
                    if ((g[j].x - g[i].x + g[j].cols) * pct > available * 100) break;
                    if (g[j].font == 3 && g[j].idx == 32) blank = j;
                    pos[j] = (SpeechPoint){left + (g[j].x - g[i].x) * pct / 100.f, y};
                }
                if (j < n && g[j].y == g[i].y && blank > i && blank - i >= (j - i) * 2 / 3)
                    j = blank + 1;
                i = j;
            }
            if (i == n) { *top = first - 10; return pct; }
        }
    }
    return 0; /* The untouched frame is safer than incomplete dialogue. */
}
