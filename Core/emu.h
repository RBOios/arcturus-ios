/* Arcturus port core - shared definitions */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <strings.h>

typedef uint8_t u8;   typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8;    typedef int16_t s16;  typedef int32_t s32;  typedef int64_t s64;

/* ---------------- guest memory layout ---------------- */
#define MEM_SIZE      0x20000000u   /* 512 MB guest address space (host maps 4 GB around it) */
#define TIB_ADDR      0x00010000u
#define KDATA_ADDR    0x00012000u   /* heap state, command line, env ... */
#define STACK_LO      0x00100000u
#define STACK_HI      0x00400000u
#define EXE_BASE      0x00400000u
#define HEAP_LO       0x00A00000u
#define HEAP_HI       0x18000000u
#define VA_LO         0x18000000u   /* VirtualAlloc area */
#define VA_HI         0x1B000000u
#define MODS_LO       0x1B000000u   /* DLL images */
#define MODS_HI       0x1C000000u
#define OBJ_BASE      0x1C000000u   /* surfaces, misc HLE data */
#define OBJ_HI        0x1F000000u
#define THUNK_BASE    0x1F000000u   /* thunk code: F1 lo hi C3 per entry */

extern u8 *M;
extern int GW, GH;                /* game screen size (registry Width/Height), 640x480 .. 1280x960 */
void mem_fault(u32 addr, int write);

#ifdef JIT_VERIFY
extern int jr_on; void jr_note(u32 a, u32 n);
#define JR(a, n) do { if (jr_on) jr_note(a, n); } while (0)
#else
#define JR(a, n) ((void)0)
#endif
/* The first 64 KiB is inaccessible, including on interpreter fallback from the JIT.
   the fault branch is never taken in a running game: keep it out of the hot path */
static inline int gok(u32 a, u32 len) { return a >= TIB_ADDR && a < MEM_SIZE && len <= MEM_SIZE - a; }
static inline u8 rd8(u32 a) { if (__builtin_expect(!gok(a, 1), 0)) { mem_fault(a, 0); return 0; } return M[a]; }
static inline u16 rd16(u32 a) { if (__builtin_expect(!gok(a, 2), 0)) { mem_fault(a, 0); return 0; } u16 v; memcpy(&v, M + a, 2); return v; }
static inline u32 rd32(u32 a) { if (__builtin_expect(!gok(a, 4), 0)) { mem_fault(a, 0); return 0; } u32 v; memcpy(&v, M + a, 4); return v; }
static inline void wr8(u32 a, u8 v) { if (__builtin_expect(!gok(a, 1), 0)) { mem_fault(a, 1); return; } JR(a, 1); M[a] = v; }
static inline void wr16(u32 a, u16 v) { if (__builtin_expect(!gok(a, 2), 0)) { mem_fault(a, 1); return; } JR(a, 2); memcpy(M + a, &v, 2); }
static inline void wr32(u32 a, u32 v) { if (__builtin_expect(!gok(a, 4), 0)) { mem_fault(a, 1); return; } JR(a, 4); memcpy(M + a, &v, 4); }

/* ---------------- CPU ---------------- */
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
#define F_CF 0x0001u
#define F_PF 0x0004u
#define F_AF 0x0010u
#define F_ZF 0x0040u
#define F_SF 0x0080u
#define F_IF 0x0200u
#define F_DF 0x0400u
#define F_OF 0x0800u

typedef struct {
    u32 r[8];            /* 0  */
    u32 eip;             /* 32 */
    u32 flags;           /* 36 */
    u32 fs_base;         /* 40 */
    volatile int stop;   /* 44 request cpu_exec to return */
    u32 lf_type;         /* 48 JIT lazy flags: 0 none, 1 sub-style carry, 2 add-style carry */
    u32 lf_nzcv;         /* 52 */
    u32 lf_res;          /* 56 */
    u32 ftop;            /* 60 */
    double st[8];        /* 64 */
    u64 mm[8];           /* 128 */
    u16 fcw, fsw;        /* 192, 194 */
    u32 jit_link;        /* 196 offset of branch to patch + 1 */
    void *jit_jc;        /* 200 jump cache */
    u64 jit_sp;          /* 208 */
} CPU;

extern CPU C;
#define cpu_stop C.stop
extern int cpu_halted;            /* fatal error -> emulation stopped */
extern char cpu_halt_msg[256];
extern u32 cpu_last_eip;
extern u64 cpu_icount;
extern int cpu_use_jit;

void cpu_init(void);
void cpu_exec(void);              /* run until cpu_stop or halt */
void interp_one(void);
void flags_sync(void);
void cpu_halt(const char *fmt, ...);
int  jit_init(void);
void jit_flush(void);
void ir_flush(void);              /* interpreter IR cache invalidation */
void hotfix_init(void);           /* native hotspot hooks (hotfix.c) */
static inline void push32(u32 v) { C.r[ESP] -= 4; wr32(C.r[ESP], v); }
static inline u32 pop32(void) { u32 v = rd32(C.r[ESP]); C.r[ESP] += 4; return v; }

/* ---------------- logging ---------------- */
void emu_log(const char *fmt, ...);
extern int log_api;

/* ---------------- HLE ---------------- */
#define MAX_THUNKS 2048
typedef void (*hle_fn)(void);
u32 hle_thunk_addr(int id);
int hle_register(const char *dll, const char *name, int nargs, hle_fn fn);
u32 hle_lookup(const char *dll, const char *name);
void hle_dispatch(u32 id);
void hle_continue(u32 eip);
extern u32 hle_magic_ret;
extern int hle_depth;

static inline u32 ARG(int i) { return rd32(C.r[ESP] + 4 + 4 * i); }
void hle_ret(u32 v);
void hle_retry(void);
void hle_tailcall(u32 target, int n, const u32 *args);
u32 guest_call(u32 target, int n, const u32 *args);
u32 guest_alloca(u32 size);

u32 gheap_alloc(u32 size, int zero);
void gheap_free(u32 p);
u32 gheap_size(u32 p);
u32 gheap_realloc(u32 p, u32 size);
u32 obj_alloc(u32 size);

int gstrlen(u32 a);
void gstrcpy_out(u32 dst, const char *s);
const char *gstr(u32 a);

/* ---------------- modules (loader.c) ---------------- */
typedef struct { int used; char name[32]; u32 base, size, entry; int refs; int hle; u32 exp_rva; u32 res_rva; int inited; } Module;
void mod_init(void);
u32  mod_load(const char *path);                 /* returns base or 0 */
void mod_free(u32 base);
u32  mod_proc(u32 base, const char *name, u32 ordinal);
Module *mod_by_addr(u32 addr);
Module *mod_by_name(const char *name);
const char *mod_describe(u32 addr);
u32  pe_find_resource(u32 mod, u32 type, u32 name_or_id, u32 *size); /* guest address */

void kernel_init(void);
void user_init(void);
void ddraw_init(void);
void winmm_init(void);
void winmm_poll(void);
void media_init(void);
void input_init(void);

/* virtual time */
u32  vtime_ms(void);
double vtime_msf(void);
u64  host_us(void);
u64  host_ms(void);
void host_sleep_us(int us);
void idle_hint(int kind);          /* called from polling APIs to save power */


void user_post_message(u32 hwnd, u32 msg, u32 wp, u32 lp);
u32  user_main_hwnd(void);

typedef struct {
    char game_path[1024];
    char save_dir[1024];
    char font_path[1024];
} EmuConfig;
extern EmuConfig cfg;
extern volatile int emu_pause_req, emu_exit_req;
