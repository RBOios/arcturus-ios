/* core main: init, boot, emulation thread, virtual time, presentation, frontend API */
#include "emu.h"
#include "api.h"
#include "vfs.h"
#include "state.h"
#include "user.h"
#include <stdlib.h>
#include <stdatomic.h>
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#endif

volatile int emu_pause_req, emu_exit_req;
static _Atomic int emu_paused_now;
static volatile int emu_quit; static pthread_t thr; static int thr_started; static FrontendCallbacks *fecb;
double emu_speed = 1.0; static volatile double speed_req = 1.0;

u64 host_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER fq; LARGE_INTEGER c; if (!fq.QuadPart) QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&c); return (u64)(c.QuadPart * 1000000.0 / fq.QuadPart);
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u64)ts.tv_sec * 1000000u + (u64)ts.tv_nsec / 1000u;
#endif
}
u64 host_ms(void) { return host_us() / 1000; }
static u64 slept_us;
void host_sleep_us(int us) {
    u64 t = host_us();
#ifdef _WIN32
    static int tb; if (!tb) { tb = 1; HMODULE h = LoadLibraryA("winmm.dll"); if (h) ((UINT(WINAPI *)(UINT))GetProcAddress(h, "timeBeginPeriod"))(1); }
    if (us < 900) { while (host_us() - t < (u64)us) SwitchToThread(); } else Sleep(us / 1000);
#else
    usleep((useconds_t)us);
#endif
    if (thr_started && pthread_equal(pthread_self(), thr)) slept_us += host_us() - t;
}
static pthread_mutex_t tmx = PTHREAD_MUTEX_INITIALIZER;
static double vt_base, vt_frozen = -1; static u64 rt_base;
/* test mode: time advances only through polls and frame waits, so two runs (interpreter / JIT) are comparable */
int det_mode; double det_ms;
double vtime_msf(void) {
    if (det_mode) return det_ms;
    pthread_mutex_lock(&tmx); double r;
    if (vt_frozen >= 0) r = vt_frozen;
    else {
        u64 now = host_us();
        if (speed_req != emu_speed) { vt_base += (now - rt_base) / 1000.0 * emu_speed; rt_base = now; emu_speed = speed_req; }
        r = vt_base + (now - rt_base) / 1000.0 * emu_speed;
    }
    pthread_mutex_unlock(&tmx); return r;
}
u32 vtime_ms(void) { return (u32)(u64)vtime_msf(); }
void vtime_set(double v) { det_ms = v; pthread_mutex_lock(&tmx); if (vt_frozen >= 0) vt_frozen = v; vt_base = v; rt_base = host_us(); pthread_mutex_unlock(&tmx); }
static void vtime_freeze(int f) { double v = vtime_msf(); pthread_mutex_lock(&tmx); if (f) { if (vt_frozen < 0) vt_frozen = v; } else if (vt_frozen >= 0) { vt_base = vt_frozen; rt_base = host_us(); vt_frozen = -1; } pthread_mutex_unlock(&tmx); }

/* busy-wait loops (timeGetTime / empty PeekMessage) yield the CPU instead of burning it */
void idle_hint(int kind) {
    if (det_mode) { det_ms += 0.05; return; }
    static u32 last_t; static int polls; u32 t = vtime_ms();
    if (t != last_t) { last_t = t; polls = 0; return; }
    if (++polls > (kind ? 60 : 4)) { host_sleep_us(120); }
}

/* ---------------- presentation (gfx.c) ---------------- */
extern double gfx_fps(void); extern void gfx_snapshot(u32 *); extern void gfx_service(void); extern void gfx_set_scale(int);
void frame_snapshot(u32 *p) { gfx_snapshot(p); }
void emu_perf(double *f, double *c) { static u64 t, s; u64 n = host_us(); *f = gfx_fps(); *c = t ? 1.0 - (double)(slept_us - s) / (double)(n - t) : 0; t = n; s = slept_us; }
void emu_set_scale(int s) { gfx_set_scale(s); }
int GW = 640, GH = 480;
void emu_set_game_size(int w, int h) { if (w >= 640 && w <= 1600 && h >= 480 && h <= 1200) { GW = w & ~7; GH = h; } }
void emu_game_size(int *w, int *h) { *w = GW; *h = GH; }

/* ---------------- frontend API ---------------- */
extern void mouse_enable(int), winmm_set_frontend(FrontendCallbacks *); extern int mouse_enabled(void);
void emu_key(int vk, int down) { user_input_push(0, vk, down); }
void emu_mouse_abs(int x, int y) { user_input_push(1, x, y); }
void emu_mouse_rel(int dx, int dy) { user_input_push(3, dx, dy); }
void emu_mouse_button(int r, int d) { user_input_push(2, r, d); }
void emu_mouse_enable(int on) { user_input_push(4, on, 0); }
int emu_mouse_enabled(void) { return mouse_enabled(); }
int emu_message(char *cp949, int cap) { static int seen; if (user_msgbox_seq == seen) return 0; seen = user_msgbox_seq; snprintf(cp949, cap, "%s", user_msgbox_text); return 1; }
void emu_set_speed(double s) { speed_req = s > 0 ? s : 1; }
void emu_set_pause(int p) { emu_pause_req = p; cpu_stop = 1; }
int emu_wait_paused(int timeout_ms) {
    if (!thr_started || cpu_halted || emu_quit) return 1;
    emu_set_pause(1);
    u64 t0 = host_ms();
    while (thr_started && !cpu_halted && !emu_quit && !emu_paused_now) {
        if (timeout_ms >= 0 && (int)(host_ms() - t0) >= timeout_ms) return 0;
        host_sleep_us(1000);
    }
    return 1;
}
const char *emu_error(void) { return cpu_halted && !emu_exit_req ? cpu_halt_msg : ""; }
int emu_exited(void) { return emu_exit_req || cpu_halted; }
extern void (*emu_log_sink)(const char *); void emu_set_log(void (*s)(const char *)) { emu_log_sink = s; }
int emu_state_save(const char *p) { return thr_started && !cpu_halted && state_blocking(1, p); }
int emu_state_load(const char *p) { return thr_started && !cpu_halted && state_blocking(2, p); }
int emu_state_peek_thumb(const char *p, uint32_t *o) { return state_peek_thumb(p, o); }

void emu_service_pause(void) {
    if (!emu_pause_req) return; vtime_freeze(1);
    emu_paused_now = 1;
    while (emu_pause_req && !emu_quit) { if (state_pending() && hle_depth == 0) break; gfx_service(); host_sleep_us(5000); }
    emu_paused_now = 0;
    vtime_freeze(0);
}
/* ---------------- boot ---------------- */
extern void hle_init(void);
static void *thread_fn(void *arg) {
    (void)arg; vtime_set(1000);
    extern void talk_service(void), cheat_service(void); talk_service(); cheat_service();
    while (!emu_quit && !cpu_halted) { cpu_exec(); talk_service(); if (emu_pause_req && !state_pending()) emu_service_pause(); talk_service(); cheat_service(); }
    emu_log("emulation thread end: %s", cpu_halted ? cpu_halt_msg : "quit");
    if (fecb && fecb->on_exit) fecb->on_exit(fecb->ud); return NULL;
}
int emu_init(const char *game, const char *save, const char *font, FrontendCallbacks *cb, char *err, int errlen) {
    fecb = cb; snprintf(cfg.game_path, sizeof cfg.game_path, "%s", game); snprintf(cfg.save_dir, sizeof cfg.save_dir, "%s", save); snprintf(cfg.font_path, sizeof cfg.font_path, "%s", font ? font : ""); winmm_set_frontend(cb);
    cpu_halted = 0; emu_exit_req = 0; emu_quit = 0; emu_pause_req = 0; emu_paused_now = 0;
    if (!M) {
#ifdef _WIN32
        M = VirtualAlloc(NULL, MEM_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
        /* whole 4 GB guest range + guard is reserved so translated code needs no bounds checks.
           Some sandboxes (iOS) refuse the 4 GB reservation or the 512 MB commit; fall back to
           just the guest range + guard, which the interpreter's bounds checks make safe. */
        emu_log("[boot] guest memory: reserving 4 GB");
        M = mmap(NULL, 0x100010000ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (M == MAP_FAILED) { emu_log("[boot] 4 GB mmap failed: %s", strerror(errno)); M = NULL; }
        else if (mprotect(M + 0x10000, MEM_SIZE - 0x10000, PROT_READ | PROT_WRITE)) {
            emu_log("[boot] 512 MB mprotect failed: %s", strerror(errno));
            munmap(M, 0x100010000ull); M = NULL;
        }
        if (!M) {
            size_t sz = (size_t)MEM_SIZE + 0x10000;
            M = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (M == MAP_FAILED) { emu_log("[boot] fallback mmap failed: %s", strerror(errno)); M = NULL; }
            else if (mprotect(M + 0x10000, MEM_SIZE - 0x10000, PROT_READ | PROT_WRITE)) {
                emu_log("[boot] fallback mprotect failed: %s", strerror(errno));
                munmap(M, sz); M = NULL;
            } else emu_log("[boot] guest memory: fallback reservation");
        }
#endif
        if (!M) { snprintf(err, errlen, "out of memory (guest memory)"); return 0; }
    } else {
#ifdef _WIN32
        memset(M, 0, MEM_SIZE);
#else
        madvise(M + 0x10000, MEM_SIZE - 0x10000, MADV_DONTNEED);
#endif
    }
    emu_log("[boot] vfs_init %s", game);
    if (!vfs_init(game, err, errlen)) { emu_log("[boot] vfs_init failed: %s", err); return 0; }
    emu_log("[boot] core init");
    cpu_init(); hle_init(); kernel_init(); user_init(); ddraw_init(); winmm_init(); media_init(); input_init();
    emu_log("[boot] jit_init (cpu_use_jit=%d)", cpu_use_jit);
    if (cpu_use_jit && !jit_init()) cpu_use_jit = 0;
    emu_log("[boot] jit %s", cpu_use_jit ? "on" : "off (interpreter)");
    char exe[64] = ""; for (int i = 0; vfs_exe_names[i]; i++) { snprintf(exe, sizeof exe, "C:\\ARCTURUS\\%s", vfs_exe_names[i]); if (vfs_stat(vfs_exe_names[i], NULL) == 1) break; }
    emu_log("[boot] loading %s", exe);
    if (mod_load(exe) != EXE_BASE) { snprintf(err, errlen, "cannot load %s", exe); emu_log("[boot] mod_load failed"); return 0; }
    C.r[ESP] = STACK_HI - 0x100; push32(0); C.eip = EXE_BASE + mod_by_addr(EXE_BASE)->entry; extern void ddraw_hooks(void); ddraw_hooks(); hotfix_init(); extern void talk_init(void); talk_init(); extern void uifix_init(void); uifix_init(); extern void bridge_init(void); bridge_init();
    extern void cheat_init(void); cheat_init(); extern void scriptfix_init(void); scriptfix_init();
    return 1;
}
void emu_start(void) {
    if (thr_started) return; emu_quit = 0;
    /* iOS gives secondary threads a 512 KB stack; the interpreter + HLE recursion
       wants far more (Android/Linux default to 8 MB). Ask for 64 MB explicitly. */
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20);
#ifdef __APPLE__
    /* the emulation thread is the frame rate: keep it on the fast cores,
       ahead of background work (it still sleeps in vblank waits) */
    pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    int r = pthread_create(&thr, &at, thread_fn, NULL); pthread_attr_destroy(&at);
    if (r) { emu_log("[boot] emu thread create failed: %s", strerror(r)); r = pthread_create(&thr, NULL, thread_fn, NULL); }
    thr_started = !r;
    emu_log("[boot] emu_start: thread %s", thr_started ? "running" : "FAILED");
}
void emu_shutdown(void) { if (!thr_started) return; emu_quit = 1; emu_pause_req = 0; emu_exit_req = 1; cpu_halt("shutdown"); pthread_join(thr, NULL); thr_started = 0; }

int emu_game_file(const char *rel, uint8_t **out) { u32 n; return vfs_load(rel, out, &n) ? (int)n : -1; }
int emu_need_index(void) { return vfs_need_index(); }
int emu_build_index(void) { return vfs_build_indexes(); }
int emu_index_progress(void) { return vfs_index_progress; }
