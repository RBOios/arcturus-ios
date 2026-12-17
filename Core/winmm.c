/* WINMM timers + DSOUND + the audio mixer.
   The game decodes its ADPCM music into a looping 5 second DirectSound buffer that it refills from the main loop. Such
   looping buffers are mixed live from guest memory on the clock of the audio device, so music keeps its normal speed and
   pitch while fast-forwarding. Other sounds are copied when they start and follow virtual time. */
#include "emu.h"
#include "state.h"
#include "api.h"
#include "d3d.h"
#include <stdlib.h>
#include <math.h>
#include <pthread.h>

#define NBUF 1024
#define NTIM 16
typedef struct { int used, playing, loop; u32 bits, size, rate, chn, sbits; s32 vol, pan; double start, pos; } DSBuf;   /* pos: bytes while stopped */
typedef struct { int used; u32 id, cb, user, delay, flags; double due; } Tim;
typedef struct { DSBuf b[NBUF]; Tim t[NTIM]; u32 tid, vt_ds, vt_buf, ds_iface, objs; } WState;
static WState WS;
void winmm_set_frontend(FrontendCallbacks *cb) { (void)cb; }

/* ---------------- mixer ---------------- */
static pthread_mutex_t amx = PTHREAD_MUTEX_INITIALIZER;
typedef struct { s16 *pcm; u32 n, rate; int on, loop, live; double pos; float l, r; } Wave;      /* pcm: mono copy, unused for live buffers */
static Wave wv[NBUF]; static int top; static float vol_bgm = 1, vol_se = 1;
void emu_set_volumes(float b, float s) { pthread_mutex_lock(&amx); vol_bgm = b * b; vol_se = s * s; pthread_mutex_unlock(&amx); }
static float db(s32 hundredths) { return hundredths <= -9900 ? 0 : hundredths >= 0 ? 1 : powf(10.0f, hundredths / 2000.0f); }
static u32 bpf(DSBuf *b) { u32 k = b->chn * b->sbits / 8; return k ? k : 2; }
static int is_music(DSBuf *b) { return b->loop && b->size >= b->rate * bpf(b) * 3; }
static inline float smpl(DSBuf *b, u32 f, u32 k, u32 c) { const u8 *q = M + b->bits + k * f + (b->chn > 1 ? c * b->sbits / 8 : 0); return b->sbits == 8 ? (q[0] - 128) * 256.0f : (float)(s16)(q[0] | (q[1] << 8)); }
void media_mix(float *L, float *R, int n, float vol);
void emu_audio_render(s16 *out, int frames) {
    static float L[1024], R[1024];
    pthread_mutex_lock(&amx);
    while (frames > 0) {
        int n = frames > 1024 ? 1024 : frames;
        memset(L, 0, n * sizeof(float)); memset(R, 0, n * sizeof(float)); media_mix(L, R, n, vol_bgm * 0.8f);
        if (!emu_pause_req) for (int d = 0; d < top; d++) {
            Wave *w = &wv[d]; if (!w->on) continue; double st = w->rate / 44100.0;
            if (w->live) {
                DSBuf *b = &WS.b[d]; u32 f = bpf(b), tot = b->size / f; if (!b->used || !b->bits || !tot) { w->on = 0; continue; } float g = (is_music(b) ? vol_bgm : vol_se) * 0.8f / 32768.0f, gl = g * w->l, gr = g * w->r;
                for (int i = 0; i < n; i++) { u32 p = (u32)w->pos, q = p + 1 < tot ? p + 1 : 0; float x = (float)(w->pos - p), a = smpl(b, f, p, 0), c = smpl(b, f, p, 1); L[i] += (a + (smpl(b, f, q, 0) - a) * x) * gl; R[i] += (c + (smpl(b, f, q, 1) - c) * x) * gr; w->pos += st; if (w->pos >= tot) w->pos -= tot; }
                continue;
            }
            if (!w->pcm) continue; float g = vol_se * 0.8f / 32768.0f;
            for (int i = 0; i < n; i++) {
                u32 p = (u32)w->pos; if (p >= w->n) { w->on = 0; break; }
                float f = (float)(w->pos - p), a = w->pcm[p], b = p + 1 < w->n ? w->pcm[p + 1] : 0, s = (a + (b - a) * f) * g;
                L[i] += s * w->l; R[i] += s * w->r; w->pos += st;
            }
        }
        for (int i = 0; i < n; i++) for (int c = 0; c < 2; c++) {
            float x = c ? R[i] : L[i]; if (x > 0.8f) x = 0.8f + 0.2f * (1 - 1 / (1 + (x - 0.8f) * 5)); else if (x < -0.8f) x = -0.8f - 0.2f * (1 - 1 / (1 + (-x - 0.8f) * 5));
            out[i * 2 + c] = (s16)(x * 32767);
        }
        out += n * 2; frames -= n;
    }
    pthread_mutex_unlock(&amx);
}

/* ---------------- DirectSound ---------------- */
static int bidx(void) { u32 i = rd32(ARG(0) + 4); return i < NBUF && WS.b[i].used ? (int)i : -1; }
static void wave_free(int i) { pthread_mutex_lock(&amx); wv[i].on = 0; free(wv[i].pcm); wv[i].pcm = NULL; pthread_mutex_unlock(&amx); }
static void wave_gain(int i) { DSBuf *b = &WS.b[i]; float g = db(b->vol); wv[i].l = g * (b->pan > 0 ? db(-b->pan) : 1); wv[i].r = g * (b->pan < 0 ? db(b->pan) : 1); wv[i].rate = b->rate; }
/* byte position of a buffer; a buffer that ran to its end stops */
static double buf_pos(DSBuf *b) {
    if (!b->playing) return b->pos; int i = (int)(b - WS.b); if (b->loop && wv[i].live && wv[i].on) return wv[i].pos * bpf(b);
    double p = b->pos + (vtime_msf() - b->start) * b->rate / 1000.0 * bpf(b);
    if (p >= b->size) { if (b->loop && b->size) p = fmod(p, b->size); else { b->playing = 0; b->pos = p = 0; } }
    return p;
}
static void wave_start(int i, double from) {           /* from: byte position */
    DSBuf *b = &WS.b[i]; u32 f = bpf(b), n = b->size / f; if (!b->bits || !n) return;
    s16 *o = NULL; if (!b->loop) { o = malloc(n * 2); for (u32 k = 0; k < n; k++) { float s = smpl(b, f, k, 0); if (b->chn > 1) s = (s + smpl(b, f, k, 1)) / 2; o[k] = (s16)s; } }
    pthread_mutex_lock(&amx); free(wv[i].pcm); wv[i].pcm = o; wv[i].n = n; wv[i].loop = wv[i].live = b->loop; wv[i].pos = from / f; wave_gain(i); wv[i].on = 1; if (i >= top) top = i + 1; pthread_mutex_unlock(&amx);
}
static void b_QI(void) { static int n; if (n++ < 3) emu_log("sound buffer QueryInterface %08x", rd32(ARG(1))); wr32(ARG(2), 0); hle_ret(0x80004002u); }
static void b_Release(void) {
    int i = bidx(); if (i < 0) { hle_ret(0); return; } wave_free(i); u32 p = WS.b[i].bits; WS.b[i].used = 0; WS.b[i].bits = 0;
    if (p) { for (int k = 0; k < NBUF; k++) if (WS.b[k].used && WS.b[k].bits == p) { p = 0; break; } if (p) gheap_free(p); } hle_ret(0);
}
static void b_GetCurrentPosition(void) { int i = bidx(); u32 p = i < 0 ? 0 : (u32)buf_pos(&WS.b[i]); if (i >= 0) p -= p % bpf(&WS.b[i]); if (ARG(1)) wr32(ARG(1), p); if (ARG(2)) wr32(ARG(2), p); hle_ret(0); }
static void b_GetFormat(void) { int i = bidx(); if (i < 0) { hle_ret(0x88780064u); return; } DSBuf *b = &WS.b[i]; u32 p = ARG(1); if (p && ARG(2) >= 16) { wr16(p, 1); wr16(p + 2, (u16)b->chn); wr32(p + 4, b->rate); wr32(p + 8, b->rate * bpf(b)); wr16(p + 12, (u16)bpf(b)); wr16(p + 14, (u16)b->sbits); if (ARG(2) >= 18) wr16(p + 16, 0); } if (ARG(3)) wr32(ARG(3), 18); hle_ret(0); }
static void b_GetCaps(void) { int i = bidx(); u32 p = ARG(1); wr32(p + 4, 0xE0); wr32(p + 8, i < 0 ? 0 : WS.b[i].size); wr32(p + 12, 0); wr32(p + 16, 0); hle_ret(0); }
static void b_GetVolume(void) { int i = bidx(); wr32(ARG(1), i < 0 ? 0 : (u32)WS.b[i].vol); hle_ret(0); }
static void b_GetPan(void) { int i = bidx(); wr32(ARG(1), i < 0 ? 0 : (u32)WS.b[i].pan); hle_ret(0); }
static void b_GetFrequency(void) { int i = bidx(); wr32(ARG(1), i < 0 ? 22050 : WS.b[i].rate); hle_ret(0); }
static void b_GetStatus(void) { int i = bidx(); u32 s = 0; if (i >= 0) { buf_pos(&WS.b[i]); if (WS.b[i].playing) s = 1 | (WS.b[i].loop ? 4 : 0); } wr32(ARG(1), s); hle_ret(0); }
static void b_Lock(void) {
    int i = bidx(); if (i < 0) { hle_ret(0x88780064u); return; } DSBuf *b = &WS.b[i];
    u32 off = ARG(1), n = ARG(2); if (ARG(7) & 1) off = (u32)buf_pos(b); if (ARG(7) & 2) n = b->size; if (off >= b->size || !b->size) off = 0; if (n > b->size) n = b->size;
    u32 n1 = n > b->size - off ? b->size - off : n, n2 = n - n1;
    wr32(ARG(3), b->bits + off); wr32(ARG(4), n1); if (ARG(5)) wr32(ARG(5), n2 ? b->bits : 0); if (ARG(6)) wr32(ARG(6), n2); hle_ret(0);
}
static void b_Play(void) {
    int i = bidx(); if (i < 0) { hle_ret(0x88780064u); return; } DSBuf *b = &WS.b[i]; double p = buf_pos(b); if (b->playing && b->loop && (ARG(3) & 1)) { hle_ret(0); return; }
    b->pos = p; b->start = vtime_msf(); b->loop = ARG(3) & 1; b->playing = 1; wave_start(i, p); hle_ret(0);
}
static void b_Stop(void) { int i = bidx(); if (i >= 0) { DSBuf *b = &WS.b[i]; b->pos = buf_pos(b); b->playing = 0; pthread_mutex_lock(&amx); wv[i].on = 0; pthread_mutex_unlock(&amx); } hle_ret(0); }
static void b_SetCurrentPosition(void) {
    int i = bidx(); if (i >= 0) { DSBuf *b = &WS.b[i]; buf_pos(b); b->pos = ARG(1) < b->size ? ARG(1) : 0; b->start = vtime_msf(); pthread_mutex_lock(&amx); wv[i].pos = b->pos / bpf(b); pthread_mutex_unlock(&amx); } hle_ret(0);
}
static void b_SetVolume(void) { int i = bidx(); if (i >= 0) { pthread_mutex_lock(&amx); WS.b[i].vol = (s32)ARG(1); wave_gain(i); pthread_mutex_unlock(&amx); } hle_ret(0); }
static void b_SetPan(void) { int i = bidx(); if (i >= 0) { pthread_mutex_lock(&amx); WS.b[i].pan = (s32)ARG(1); wave_gain(i); pthread_mutex_unlock(&amx); } hle_ret(0); }
static void b_SetFrequency(void) { int i = bidx(); if (i >= 0 && ARG(1)) { DSBuf *b = &WS.b[i]; b->pos = buf_pos(b); b->start = vtime_msf(); pthread_mutex_lock(&amx); b->rate = ARG(1); wave_gain(i); pthread_mutex_unlock(&amx); } hle_ret(0); }
static int new_buf(void) { for (int i = 0; i < NBUF; i++) if (!WS.b[i].used) { memset(&WS.b[i], 0, sizeof WS.b[i]); u32 o = WS.objs + (u32)i * 16; wr32(o, WS.vt_buf); wr32(o + 4, (u32)i); return i; } emu_log("out of sound buffers"); return -1; }
static void ds_CreateSoundBuffer(void) {
    u32 d = ARG(1), fl = rd32(d + 4), sz = rd32(d + 8), wf = rd32(d + 16); int i = new_buf(); if (i < 0) { hle_ret(0x8007000Eu); return; }
    DSBuf *b = &WS.b[i]; b->rate = 22050; b->chn = 2; b->sbits = 16;
    if (!(fl & 1)) {
        if (!wf || !sz || rd16(wf) != 1) { hle_ret(0x88780064u); return; }
        b->chn = rd16(wf + 2); b->rate = rd32(wf + 4); b->sbits = rd16(wf + 14); if (!b->chn || b->chn > 2 || (b->sbits != 8 && b->sbits != 16)) { hle_ret(0x88780064u); return; }
        b->bits = gheap_alloc(sz, 1); b->size = sz; if (!b->bits) { hle_ret(0x8007000Eu); return; }
    }
    b->used = 1; wr32(ARG(2), WS.objs + (u32)i * 16); hle_ret(0);
}
static void ds_Duplicate(void) {
    u32 k = rd32(ARG(1) + 4); int i = new_buf(); if (i < 0 || k >= NBUF) { hle_ret(0x8007000Eu); return; } DSBuf *b = &WS.b[i]; *b = WS.b[k]; b->playing = b->loop = 0; b->pos = 0; b->used = 1; wr32(ARG(2), WS.objs + (u32)i * 16); hle_ret(0);
}
static void ds_GetCaps(void) { u32 p = ARG(1), n = rd32(p); if (n > 4 && n < 256) memset(M + p + 4, 0, n - 4); wr32(p + 4, 0xF5F); hle_ret(0); }
static void ds_Create(void) { wr32(ARG(1), WS.ds_iface); hle_ret(0); }
static void ds_Enumerate(void) { u32 m = gheap_alloc(64, 1); gstrcpy_out(m, "Sound"); u32 a[4] = { 0, m, m, ARG(1) }; guest_call(ARG(0), 4, a); gheap_free(m); hle_ret(0); }

/* ---------------- WINMM ---------------- */
void winmm_poll(void) {                        /* timeSetEvent callbacks run on the emulation thread */
    static int busy; if (busy) return; double now = 0;
    for (int i = 0; i < NTIM; i++) {
        Tim *t = &WS.t[i]; if (!t->used) continue; if (!now) now = vtime_msf(); int n = 0;
        while (t->used && now >= t->due) { if (++n > 200) { t->due = now + t->delay; break; } u32 a[5] = { t->id, 0, t->user, 0, 0 }, cb = t->cb; if (t->flags & 1) t->due += t->delay; else t->used = 0; busy = 1; guest_call(cb, 5, a); busy = 0; if (cpu_halted) return; }
    }
}
static void w_timeGetTime(void) { winmm_poll(); idle_hint(1); hle_ret(vtime_ms()); }
static void w_timeSetEvent(void) { for (int i = 0; i < NTIM; i++) if (!WS.t[i].used) { Tim *t = &WS.t[i]; t->used = 1; t->id = ++WS.tid; t->delay = ARG(0) ? ARG(0) : 1; t->cb = ARG(2); t->user = ARG(3); t->flags = ARG(4); t->due = vtime_msf() + t->delay; hle_ret(t->id); return; } hle_ret(0); }
static void w_timeKillEvent(void) { for (int i = 0; i < NTIM; i++) if (WS.t[i].used && WS.t[i].id == ARG(0)) { WS.t[i].used = 0; hle_ret(0); return; } hle_ret(97); }

/* restart the sound that was playing when the state was saved */
static void post_load(void) {
    for (int i = 0; i < NBUF; i++) { wave_free(i); wv[i].live = 0; DSBuf *b = &WS.b[i]; if (!b->used || !b->playing) continue; double p = b->loop ? b->pos : buf_pos(b); if (b->playing) wave_start(i, p); }
}
void winmm_presave(void) { for (int i = 0; i < top; i++) if (WS.b[i].used && WS.b[i].playing && WS.b[i].loop) WS.b[i].pos = buf_pos(&WS.b[i]); }
void winmm_init(void) {
    for (int i = 0; i < NBUF; i++) wave_free(i); top = 0;
    memset(&WS, 0, sizeof WS); state_register("winmm", &WS, sizeof WS); state_on_load(post_load); WS.objs = obj_alloc(NBUF * 16);
    hle_register("WINMM", "timeGetTime", 0, w_timeGetTime); hle_register("WINMM", "timeSetEvent", 5, w_timeSetEvent); hle_register("WINMM", "timeKillEvent", 1, w_timeKillEvent); hle_register("WINMM", "timeBeginPeriod", 1, com_ok); hle_register("WINMM", "timeEndPeriod", 1, com_ok);
    { int a[] = { 3, 1, 1, 4, 2, 3, 3, 1, 2, 2, 2 }; hle_fn f[] = { b_QI, com_one, com_ok, ds_CreateSoundBuffer, ds_GetCaps, ds_Duplicate, com_ok, com_ok, com_ok, com_ok, com_ok }; WS.vt_ds = hle_vtbl("DSOUND", "IDirectSound", 11, a, f); }
    { int a[] = { 3, 1, 1, 2, 3, 4, 2, 2, 2, 2, 3, 8, 4, 2, 2, 2, 2, 2, 1, 5, 1 };
      hle_fn f[] = { b_QI, com_one, b_Release, b_GetCaps, b_GetCurrentPosition, b_GetFormat, b_GetVolume, b_GetPan, b_GetFrequency, b_GetStatus, com_ok, b_Lock, b_Play, b_SetCurrentPosition, com_ok, b_SetVolume, b_SetPan, b_SetFrequency, b_Stop, com_ok, com_ok };
      WS.vt_buf = hle_vtbl("DSOUND", "IDirectSoundBuffer", 21, a, f); }
    WS.ds_iface = obj_alloc(16); wr32(WS.ds_iface, WS.vt_ds);
    hle_register("DSOUND", "DirectSoundCreate", 3, ds_Create); hle_register("DSOUND", "#1", 3, ds_Create); hle_register("DSOUND", "DirectSoundEnumerateA", 2, ds_Enumerate); hle_register("DSOUND", "#2", 2, ds_Enumerate);
}