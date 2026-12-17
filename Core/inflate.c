#include "inflate.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>

static int fill(Inflater *z) {
    if (z->s.avail_in || z->pos >= z->lim) return z->s.avail_in > 0; uint64_t w = z->lim - z->pos; if (w > sizeof z->buf) w = sizeof z->buf;
    ssize_t k = pread(z->fd, z->buf, (size_t)w, (off_t)z->pos); if (k <= 0) return 0; z->pos += (uint64_t)k; z->s.next_in = z->buf; z->s.avail_in = (uInt)k; return 1;
}
void inf_close(Inflater *z) { if (z->up) inflateEnd(&z->s); z->up = 0; }
void inf_open(Inflater *z, int fd, uint64_t start, uint64_t end) { memset(&z->s, 0, sizeof z->s); z->fd = fd; z->pos = start; z->lim = end; z->end = 0; inflateInit2(&z->s, -15); z->up = 1; }
int inf_resume(Inflater *z, int fd, const InfCheckpoint *cp, uint64_t end) {
    inf_open(z, fd, cp->in_pos, end); if (cp->bits) inflatePrime(&z->s, (int)cp->bits, (int)cp->bitval); if (cp->out_pos) inflateSetDictionary(&z->s, cp->window, cp->out_pos < 32768 ? (uInt)cp->out_pos : 32768); return 0;
}
int inf_read(Inflater *z, void *dst, uint32_t n) {
    if (z->end) return 0; z->s.next_out = dst; z->s.avail_out = n;
    while (z->s.avail_out) { if (!fill(z) && z->pos >= z->lim && !z->s.avail_in) { int r = inflate(&z->s, Z_SYNC_FLUSH); if (r == Z_STREAM_END || r) { z->end = 1; break; } } int r = inflate(&z->s, Z_NO_FLUSH); if (r == Z_STREAM_END || (r != Z_OK && r != Z_BUF_ERROR)) { z->end = 1; break; } }
    return (int)(n - z->s.avail_out);
}

/* the scan reads the file on a second thread */
typedef struct { int fd; uint64_t pos, end; uint8_t *b[2]; int n[2], full[2], stop; pthread_mutex_t m; pthread_cond_t c; } Rd;
#define RB (1 << 20)
static void *rd_thread(void *a) {
    Rd *r = a; for (int k = 0; ; k ^= 1) {
        pthread_mutex_lock(&r->m); while (r->full[k] && !r->stop) pthread_cond_wait(&r->c, &r->m); int st = r->stop; pthread_mutex_unlock(&r->m); if (st) return NULL;
        uint64_t w = r->end - r->pos; if (w > RB) w = RB; ssize_t n = w ? pread(r->fd, r->b[k], (size_t)w, (off_t)r->pos) : 0; if (n > 0) r->pos += (uint64_t)n;
        pthread_mutex_lock(&r->m); r->n[k] = n > 0 ? (int)n : 0; r->full[k] = 1; pthread_cond_broadcast(&r->c); pthread_mutex_unlock(&r->m); if (n <= 0) return NULL;
    }
}
uint64_t inf_scan(int fd, uint64_t start, uint64_t end, uint64_t span, int (*cb)(void *, const InfCheckpoint *, uint64_t), void *ud) {
    Rd r; memset(&r, 0, sizeof r); r.fd = fd; r.pos = start; r.end = end; r.b[0] = malloc(RB); r.b[1] = malloc(RB); pthread_mutex_init(&r.m, NULL); pthread_cond_init(&r.c, NULL); pthread_t t; pthread_create(&t, NULL, rd_thread, &r);
    z_stream s; memset(&s, 0, sizeof s); inflateInit2(&s, -15); uint8_t *win = malloc(65536); InfCheckpoint *cp = calloc(1, sizeof *cp); uint64_t in = start, out = 0, next = 0; int k = 0, have = 0, err = 0, eof = 0; cp->in_pos = start; uint32_t wp = 0; s.next_out = win; s.avail_out = 32768;
    if (cb(ud, cp, 0)) { next = span;
        for (;;) {
            if (!s.avail_in && !eof) { if (have) { pthread_mutex_lock(&r.m); r.full[k] = 0; pthread_cond_broadcast(&r.c); pthread_mutex_unlock(&r.m); k ^= 1; have = 0; } pthread_mutex_lock(&r.m); while (!r.full[k]) pthread_cond_wait(&r.c, &r.m); pthread_mutex_unlock(&r.m); if (!r.n[k]) eof = 1; else { have = 1; s.next_in = r.b[k]; s.avail_in = (uInt)r.n[k]; } }
            if (!s.avail_out) { wp ^= 32768; s.next_out = win + wp; s.avail_out = 32768; }
            uInt i0 = s.avail_in, o0 = s.avail_out; int z = inflate(&s, Z_BLOCK); in += i0 - s.avail_in; out += o0 - s.avail_out; if (z == Z_STREAM_END) break; if ((z != Z_OK && z != Z_BUF_ERROR) || (eof && i0 == s.avail_in && o0 == s.avail_out && o0)) { err = 1; break; }
            if ((s.data_type & 128) && !(s.data_type & 64) && out >= next) {
                cp->in_pos = in; cp->bits = (uint32_t)(s.data_type & 7); cp->bitval = cp->bits ? (uint32_t)(s.next_in[-1] >> (8 - cp->bits)) : 0; cp->out_pos = out;
                uint32_t p = (uint32_t)(s.next_out - win); for (uint32_t q = 0; q < 32768; ) { uint32_t f = (p - 32768 + q) & 65535, m = 65536 - f; if (m > 32768 - q) m = 32768 - q; memcpy(cp->window + q, win + f, m); q += m; }
                if (out < 32768) memmove(cp->window, cp->window + 32768 - out, (size_t)out);
                next = out + span; if (!cb(ud, cp, out)) { err = 1; break; }
            }
        } } else err = 1;
    pthread_mutex_lock(&r.m); r.stop = 1; pthread_cond_broadcast(&r.c); pthread_mutex_unlock(&r.m); pthread_join(t, NULL); inflateEnd(&s); free(win); free(cp); free(r.b[0]); free(r.b[1]); return err ? 0 : out;
}