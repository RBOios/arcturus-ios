/* Minimal stand-ins for the libavcodec/libavutil interfaces used by FFmpeg's Indeo 5 decoder (LGPL 2.1+) */
#ifndef IVI_COMPAT_H
#define IVI_COMPAT_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <inttypes.h>
#include <errno.h>
#include <assert.h>
#define av_cold
#define av_unused __attribute__((unused))
#define av_always_inline inline __attribute__((always_inline))

#define av_log(a, b, ...) ((void)0)
#define avpriv_report_missing_feature(...) ((void)0)
#define avpriv_request_sample(...) ((void)0)
#define ff_dlog(...) ((void)0)
#define FFSIGN(a) ((a) > 0 ? 1 : -1)
static const uint8_t ff_zigzag_direct[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
#define av_assert0(x) ((void)(x))
#define AV_LOG_ERROR 0
#define AV_LOG_DEBUG 0
#define AVERROR(e) (-(e))
#define AVERROR_INVALIDDATA (-1000)
#define AVERROR_PATCHWELCOME (-1001)
#define FFMIN(a,b) ((a) > (b) ? (b) : (a))
#define FFMAX(a,b) ((a) > (b) ? (a) : (b))
#define FFALIGN(x, a) (((x)+(a)-1)&~((a)-1))
#define FFSWAP(type,a,b) do{type SWAP_tmp= b; b= a; a= SWAP_tmp;}while(0)
#define FF_ARRAY_ELEMS(a) (sizeof(a) / sizeof((a)[0]))
#define AV_CEIL_RSHIFT(a,b) (-((-(a)) >> (b)))
#define DECLARE_ALIGNED(n,t,v) t __attribute__((aligned(n))) v
static inline int av_clip(int a, int lo, int hi) { return a < lo ? lo : a > hi ? hi : a; }
static inline uint8_t av_clip_uint8(int a) { return a < 0 ? 0 : a > 255 ? 255 : (uint8_t)a; }
static inline unsigned av_clip_uintp2(int a, int p) { int m = (1 << p) - 1; return a < 0 ? 0 : a > m ? m : a; }
static inline void *av_mallocz(size_t n) { return calloc(1, n ? n : 1); }
static inline void *av_calloc(size_t n, size_t s) { return calloc(n ? n : 1, s ? s : 1); }
static inline void *av_malloc(size_t n) { return malloc(n); }
static inline void av_freep(void *p) { void *v; memcpy(&v, p, sizeof v); free(v); v = NULL; memcpy(p, &v, sizeof v); }
typedef int AVOnce;
#define AV_ONCE_INIT 0
static inline int ff_thread_once(AVOnce *o, void (*f)(void)) { if (!*o) { *o = 1; f(); } return 0; }

enum { AV_CODEC_ID_INDEO4 = 1, AV_CODEC_ID_INDEO5, AV_PIX_FMT_YUV410P, AVMEDIA_TYPE_VIDEO };
typedef struct AVFrame { uint8_t *data[4]; int linesize[4]; } AVFrame;
typedef struct AVPacket { uint8_t *data; int size; } AVPacket;
typedef struct AVCodecContext { void *priv_data; int width, height, pix_fmt, codec_id; int64_t max_pixels; } AVCodecContext;
static inline void av_frame_unref(AVFrame *f) { (void)f; }
static inline void av_frame_free(AVFrame **f) { (void)f; }
static inline void av_frame_move_ref(AVFrame *a, AVFrame *b) { *a = *b; }
static inline int ff_set_dimensions(AVCodecContext *c, int w, int h) { c->width = w; c->height = h; return 0; }
static inline int ff_get_buffer(AVCodecContext *c, AVFrame *f, int x) { (void)c; (void)x; return f->data[0] ? 0 : -1; }
static inline int av_image_check_size2(unsigned w, unsigned h, int64_t m, int p, int l, void *c) { (void)m; (void)p; (void)l; (void)c; return w && h && w <= 4096 && h <= 4096 ? 0 : -1; }

/* little-endian bit reader */
typedef struct GetBitContext { const uint8_t *buffer; int index, size_in_bits; } GetBitContext;
static inline int init_get_bits8(GetBitContext *s, const uint8_t *b, int n) { s->buffer = b; s->index = 0; s->size_in_bits = n * 8; return 0; }
static inline unsigned show_bits(GetBitContext *s, int n) { int p = s->index; if (p + 64 > s->size_in_bits) { uint64_t v = 0; int b = p >> 3, e = s->size_in_bits >> 3; for (int i = 0; i < 8 && b + i < e; i++) v |= (uint64_t)s->buffer[b + i] << (8 * i); return (unsigned)((v >> (p & 7)) & ((1ull << n) - 1)); } uint64_t v; memcpy(&v, s->buffer + (p >> 3), 8); return (unsigned)((v >> (p & 7)) & ((1ull << n) - 1)); }
static inline void skip_bits(GetBitContext *s, int n) { s->index += n; }
#define skip_bits_long skip_bits
static inline unsigned get_bits(GetBitContext *s, int n) { unsigned v = show_bits(s, n); s->index += n; return v; }
#define get_bits_long get_bits
static inline unsigned get_bits1(GetBitContext *s) { return get_bits(s, 1); }
static inline void skip_bits1(GetBitContext *s) { s->index++; }
static inline int get_bits_count(const GetBitContext *s) { return s->index; }
static inline int get_bits_left(GetBitContext *s) { return s->size_in_bits - s->index; }
static inline const uint8_t *align_get_bits(GetBitContext *s) { s->index = (s->index + 7) & ~7; return s->buffer + (s->index >> 3); }

typedef struct VLCElem { int16_t sym, len; } VLCElem;
typedef struct VLC { int bits; VLCElem *table; int table_size, table_allocated; } VLC;
#define VLC_INIT_USE_STATIC 1
#define VLC_INIT_OUTPUT_LE 2
static inline int vlc_init(VLC *v, int bits, int n, const uint8_t *len, int a, int b, const uint16_t *code, int c, int d, int flags) {
    (void)a; (void)b; (void)c; (void)d;
    if (!(flags & VLC_INIT_USE_STATIC)) v->table = (VLCElem *)malloc(sizeof(VLCElem) << bits);
    v->bits = bits; memset(v->table, 0, sizeof(VLCElem) << bits); for (int i = 0; i < 1 << bits; i++) v->table[i].sym = -1;
    for (int i = 0; i < n; i++) { if (!len[i]) continue; unsigned r = 0; for (int k = 0; k < len[i]; k++) r |= ((code[i] >> k) & 1u) << (len[i] - 1 - k); for (unsigned k = r; k < 1u << bits; k += 1u << len[i]) { v->table[k].sym = (int16_t)i; v->table[k].len = len[i]; } }
    return 0;
}
static inline void ff_vlc_free(VLC *v) { free(v->table); v->table = NULL; }
static inline int get_vlc2(GetBitContext *s, const VLCElem *t, int bits, int depth) { (void)depth; const VLCElem *e = &t[show_bits(s, bits)]; s->index += e->len; return e->sym; }

typedef struct FFCodec { struct { const char *name; int type, id, capabilities; } p; int priv_data_size; int (*init)(AVCodecContext *); int (*close)(AVCodecContext *); int (*decode)(AVCodecContext *, AVFrame *, int *, AVPacket *); int caps_internal; } FFCodec;
#define CODEC_LONG_NAME(x) .p.name = x
#define FF_CODEC_DECODE_CB(f) .decode = (f)
#define AV_CODEC_CAP_DR1 0
#define FF_CODEC_CAP_INIT_CLEANUP 0
#endif
