/* x86 -> ARM64 dynamic recompiler.
   Guest registers live permanently in host registers, so blocks chain with plain branches:
     w19..w26 = EAX..EDI   x27 = guest memory base   x28 = &C   x29 = cached host pointer of EBP
     d8..d15  = x87 physical registers (the stack top is a compile-time constant per block)
     d16..d23 = MMX registers
   Flags: kept in host NZCV; carry polarity tracked at compile time; spilled only when live. */
#define _XOPEN_SOURCE 600 /* Darwin ucontext.h requires this */
#include "emu.h"
#if defined(__aarch64__)
#include <stdlib.h>
#include <stddef.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <math.h>
#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
static inline void jit_clear_cache(void *start, void *end) {
    sys_icache_invalidate(start, (size_t)((char *)end - (char *)start));
}
#else
#define jit_clear_cache(start, end) __builtin___clear_cache((char *)(start), (char *)(end))
#endif

#define CACHE_SIZE (64u << 20)
static u32 *cc_base, *cc, *cc_end, *cc_start;         /* code cache */
typedef struct { u64 key; void *host; } JC;
static JC *jc;
typedef struct Blk { u32 eip, top; u32 *host; u32 *end; struct Blk *next; } Blk;
static Blk *bt[65536]; static Blk *bpool; static int nblk, capblk;
static u32 *L_exit_raw, *L_exit_link, *L_exit_nolink, *L_interp, *L_loadflags, *L_getpf, *L_round, *L_cfn;
static void (*jit_enter)(void *);
static int ops_native, ops_fallback;
static u32 fb_hist[1024];

#define O(f) ((int)offsetof(CPU, f))
enum { W0, W1, W2, W3, W4, W5, W6, W7, W8, W9, W10, W11, W12, W13, W14, W15, X16, X17, WZ = 31 };
#define G(r) (19 + (r))
#define XM 27
#define XC 28
#define XB 29
enum { EQ, NE, CS, CCc, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };

static inline void e(u32 v) { *cc++ = v; }
/* ---------- encoders ---------- */
static void movi(int d, u32 v) {
    if (!(v >> 16)) { e(0x52800000 | v << 5 | d); return; }
    if (!(v & 0xffff)) { e(0x52A00000 | (v >> 16) << 5 | d); return; }
    if ((v >> 16) == 0xffff) { e(0x12800000 | (~v & 0xffff) << 5 | d); return; }
    if ((v & 0xffff) == 0xffff) { e(0x12A00000 | (~v >> 16) << 5 | d); return; }
    e(0x52800000 | (v & 0xffff) << 5 | d); e(0x72A00000 | (v >> 16) << 5 | d);
}
static void movx(int d, u64 v) { e(0xD2800000 | (u32)(v & 0xffff) << 5 | d); for (int i = 1; i < 4; i++) if ((v >> (16 * i)) & 0xffff) e(0xF2800000 | i << 21 | (u32)((v >> (16 * i)) & 0xffff) << 5 | d); }
static void mov(int d, int s) { if (d != s) e(0x2A0003E0 | s << 16 | d); }
static void rrr(u32 op, int d, int n, int m) { e(op | m << 16 | n << 5 | d); }
static void rrrs(u32 op, int d, int n, int m, int sh, int am) { e(op | sh << 22 | m << 16 | am << 10 | n << 5 | d); }
#define ADD 0x0B000000u
#define ADDS 0x2B000000u
#define SUB 0x4B000000u
#define SUBS 0x6B000000u
#define AND 0x0A000000u
#define ORR 0x2A000000u
#define EOR 0x4A000000u
#define ANDS 0x6A000000u
static void lsli(int d, int n, int s) { if (s) e(0x53000000 | ((32 - s) & 31) << 16 | (31 - s) << 10 | n << 5 | d); else mov(d, n); }
static void lsri(int d, int n, int s) { e(0x53000000 | s << 16 | 31 << 10 | n << 5 | d); }
static void asri(int d, int n, int s) { e(0x13000000 | s << 16 | 31 << 10 | n << 5 | d); }
static void bfi(int d, int n, int lsb, int w) { e(0x33000000 | ((32 - lsb) & 31) << 16 | (w - 1) << 10 | n << 5 | d); }
static void ubfx(int d, int n, int lsb, int w) { e(0x53000000 | lsb << 16 | (lsb + w - 1) << 10 | n << 5 | d); }
static void sbfx(int d, int n, int lsb, int w) { e(0x13000000 | lsb << 16 | (lsb + w - 1) << 10 | n << 5 | d); }
/* add/sub immediate, returns 0 if not encodable. sub=1 for subtract, s=1 sets flags */
static int addsub_imm(int sub, int s, int d, int n, u32 v) {
    u32 op = 0x11000000 | (u32)sub << 30 | (u32)s << 29;
    if (v < 4096) { e(op | v << 10 | n << 5 | d); return 1; }
    if (!(v & 0xfff) && v < (4096u << 12)) { e(op | 1 << 22 | (v >> 12) << 10 | n << 5 | d); return 1; }
    return 0;
}
static void addi(int d, int n, s32 v) {   /* no flags */
    if (!v) { mov(d, n); return; }
    if (v > 0 && addsub_imm(0, 0, d, n, (u32)v)) return;
    if (v < 0 && addsub_imm(1, 0, d, n, (u32)-v)) return;
    movi(W15, (u32)v); rrr(ADD, d, n, W15);
}
static int bitmask(u32 v, u32 *enc) {     /* logical immediate for 32 bit */
    if (!v || v == 0xffffffffu) return 0;
    for (int size = 2; size <= 32; size *= 2) {
        u32 m = size == 32 ? 0xffffffffu : (1u << size) - 1, p = v & m; int ok = 1;
        for (int i = size; i < 32; i += size) if (((v >> i) & m) != p) ok = 0;
        if (!ok) continue;
        for (int r = 0; r < size; r++) {
            u32 q = r ? ((p << r) | (p >> (size - r))) & m : p;       /* rotate left r */
            if (q & (q + 1)) continue;
            int ones = __builtin_popcount(q);
            u32 imms = (u32)(ones - 1) | (size == 32 ? 0 : (u32)((~(size - 1) << 1) & 0x3f));
            *enc = (u32)(r & (size - 1)) << 16 | imms << 10; return 1;
        }
        return 0;
    }
    return 0;
}
static u32 logop(int op) { return op == 1 ? 0x32000000u : op == 4 ? 0x12000000u : 0x52000000u; } /* orr/and/eor imm */
static void ldo(u32 scaled, int t, int off, int sz) { e(scaled | (u32)(off / sz) << 10 | XC << 5 | t); }
#define LDC(t, f) ldo(0xB9400000, t, O(f), 4)
#define STC(t, f) ldo(0xB9000000, t, O(f), 4)
#define LDCH(t, f) ldo(0x79400000, t, O(f), 2)
#define STCH(t, f) ldo(0x79000000, t, O(f), 2)
static void b_to(u32 *t) { e(0x14000000 | ((u32)(t - cc) & 0x3ffffff)); }
static void bl_to(u32 *t) { e(0x94000000 | ((u32)(t - cc) & 0x3ffffff)); }
static u32 *bc(int cond) { e(0x54000000 | cond); return cc - 1; }
static u32 *cbz(int r) { e(0x34000000 | r); return cc - 1; }
static u32 *cbnz(int r) { e(0x35000000 | r); return cc - 1; }
static u32 *bfwd(void) { e(0x14000000); return cc - 1; }
static void here(u32 *p) { u32 d = (u32)(cc - p); if ((*p >> 26) == 5) *p |= d & 0x3ffffff; else *p |= (d & 0x7ffff) << 5; }
static void cset(int d, int cond) { e(0x1A9F07E0 | (cond ^ 1) << 12 | d); }

static void spill(void) {
    for (int i = 0; i < 8; i += 2) e(0x29000000 | (u32)(O(r) / 4 + i) << 15 | G(i + 1) << 10 | XC << 5 | G(i));
    for (int i = 0; i < 8; i += 2) e(0x6D000000 | (u32)(O(st) / 8 + i) << 15 | (9 + i) << 10 | XC << 5 | (8 + i));
    for (int i = 0; i < 8; i += 2) e(0x6D000000 | (u32)(O(mm) / 8 + i) << 15 | (17 + i) << 10 | XC << 5 | (16 + i));
}
static void reload(void) {
    for (int i = 0; i < 8; i += 2) e(0x29400000 | (u32)(O(r) / 4 + i) << 15 | G(i + 1) << 10 | XC << 5 | G(i));
    for (int i = 0; i < 8; i += 2) e(0x6D400000 | (u32)(O(st) / 8 + i) << 15 | (9 + i) << 10 | XC << 5 | (8 + i));
    for (int i = 0; i < 8; i += 2) e(0x6D400000 | (u32)(O(mm) / 8 + i) << 15 | (17 + i) << 10 | XC << 5 | (16 + i));
}

/* ---------- decoder ---------- */
#define FC 1
#define FZ 2
#define FPf 4
typedef struct {
    u32 eip; u8 len, op, op2, modrm, mod, reg, rm, opsz16, rep, seg, two; s8 base, index; u8 scale; s32 disp; u32 imm, imm2;
    u8 reads, writes, modifies, live; u8 end, kind; u32 target;
} I;
enum { K_NONE, K_JCC, K_JMP, K_CALL, K_RET, K_JIND, K_CIND, K_OTHER };

static int cond_reads(int c) { switch (c >> 1) { case 1: return FC; case 3: return FC | FZ; case 5: return FPf; default: return FZ; } }

static void dec_modrm(I *x, u32 *p) {
    x->modrm = M[(*p)++]; x->mod = x->modrm >> 6; x->reg = (x->modrm >> 3) & 7; x->rm = x->modrm & 7; x->base = x->index = -1; x->disp = 0; x->scale = 0;
    if (x->mod == 3) return;
    if (x->rm == 4) { u8 s = M[(*p)++]; x->scale = s >> 6; x->index = (s >> 3) & 7; if (x->index == 4) x->index = -1; x->base = s & 7; if (x->base == 5 && x->mod == 0) { x->base = -1; memcpy(&x->disp, M + *p, 4); *p += 4; } }
    else if (x->rm == 5 && x->mod == 0) { memcpy(&x->disp, M + *p, 4); *p += 4; }
    else x->base = x->rm;
    if (x->mod == 1) x->disp = (s8)M[(*p)++]; else if (x->mod == 2) { memcpy(&x->disp, M + *p, 4); *p += 4; }
}
static int decode(u32 eip, I *x) {
    memset(x, 0, sizeof *x); x->eip = eip; u32 p = eip; if (eip < 0x10000 || eip > MEM_SIZE - 32) { x->end = 1; x->kind = K_OTHER; return 0; }
    u8 op;
    for (;;) { op = M[p++]; if (op == 0x66) x->opsz16 = 1; else if (op == 0x64) x->seg = 1; else if (op == 0xF2 || op == 0xF3) x->rep = op; else if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x65 || op == 0xF0) ; else break; if (p - eip > 10) break; }
    x->op = op; int iv = x->opsz16 ? 2 : 4;
    #define IMM8S() do { x->imm = (u32)(s32)(s8)M[p++]; } while (0)
    #define IMM8() do { x->imm = M[p++]; } while (0)
    #define IMMV() do { if (iv == 2) { u16 v; memcpy(&v, M + p, 2); x->imm = v; } else memcpy(&x->imm, M + p, 4); p += iv; } while (0)
    if (op < 0x40 && (op & 7) < 6) {
        int o = op >> 3; if ((op & 7) < 4) dec_modrm(x, &p); else if ((op & 7) == 4) IMM8(); else IMMV();
        x->writes = 7; if (o == 2 || o == 3) x->reads = FC; goto done;
    }
    if (op < 0x40) { if (op == 0x0F) goto two; goto done; }
    if (op < 0x50) { x->writes = FZ | FPf; goto done; }
    if (op < 0x60) goto done;
    if (op >= 0x70 && op < 0x80) { IMM8S(); x->kind = K_JCC; x->reads = (u8)cond_reads(op & 15); x->target = p + x->imm; goto done; }
    if (op >= 0xB0 && op < 0xB8) { IMM8(); goto done; }
    if (op >= 0xB8 && op < 0xC0) { IMMV(); goto done; }
    if (op >= 0x91 && op < 0x98) goto done;
    if (op >= 0xD8 && op < 0xE0) { dec_modrm(x, &p); if (x->mod == 3 && ((op == 0xDB || op == 0xDF) && (x->reg == 5 || x->reg == 6))) { x->writes = 7; } if (x->mod == 3 && (op == 0xDA || op == 0xDB) && x->reg < 4) x->reads = 7; goto done; }
    switch (op) {
    case 0x60: case 0x61: case 0x90: case 0x98: case 0x99: case 0x9B: case 0xC9: case 0xF4: case 0xFC: case 0xFD: case 0xFA: case 0xFB: case 0xD7: break;
    case 0x68: IMMV(); break; case 0x6A: IMM8S(); break;
    case 0x69: dec_modrm(x, &p); IMMV(); x->writes = 7; break; case 0x6B: dec_modrm(x, &p); IMM8S(); x->writes = 7; break;
    case 0x80: case 0x82: dec_modrm(x, &p); IMM8(); x->writes = 7; if (x->reg == 2 || x->reg == 3) x->reads = FC; break;
    case 0x81: dec_modrm(x, &p); IMMV(); x->writes = 7; if (x->reg == 2 || x->reg == 3) x->reads = FC; break;
    case 0x83: dec_modrm(x, &p); IMM8S(); x->writes = 7; if (x->reg == 2 || x->reg == 3) x->reads = FC; break;
    case 0x84: case 0x85: dec_modrm(x, &p); x->writes = 7; break;
    case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F: dec_modrm(x, &p); break;
    case 0x9C: case 0x9F: x->reads = 7; break; case 0x9D: case 0x9E: x->writes = 7; break;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: memcpy(&x->disp, M + p, 4); p += 4; x->base = x->index = -1; x->mod = 0; break;
    case 0xA4: case 0xA5: case 0xAA: case 0xAB: case 0xAC: case 0xAD: break;
    case 0xA6: case 0xA7: case 0xAE: case 0xAF: x->reads = 7; x->modifies = 7; break;
    case 0xA8: IMM8(); x->writes = 7; break; case 0xA9: IMMV(); x->writes = 7; break;
    case 0xC0: case 0xC1: dec_modrm(x, &p); IMM8(); x->imm &= 31; goto shift_imm;
    case 0xD0: case 0xD1: dec_modrm(x, &p); x->imm = 1;
    shift_imm:
        if (x->imm) { if (x->reg < 4) { x->modifies = FC; if (x->reg >= 2) x->reads = FC; } else x->writes = 7; } break;
    case 0xD2: case 0xD3: dec_modrm(x, &p); x->modifies = 7; if (x->reg == 2 || x->reg == 3) x->reads = FC; break;
    case 0xC2: { u16 v; memcpy(&v, M + p, 2); x->imm = v; p += 2; x->kind = K_RET; x->end = 1; break; }
    case 0xC3: x->kind = K_RET; x->end = 1; break;
    case 0xC6: dec_modrm(x, &p); IMM8(); break; case 0xC7: dec_modrm(x, &p); IMMV(); break;
    case 0xC8: p += 3; break; case 0xCC: x->end = 1; x->kind = K_OTHER; break; case 0xCD: p++; x->end = 1; x->kind = K_OTHER; break;
    case 0xE0: case 0xE1: IMM8S(); x->reads = FZ; x->end = 1; x->kind = K_OTHER; break;
    case 0xE2: case 0xE3: IMM8S(); x->target = p + x->imm; x->end = 1; x->kind = K_OTHER; break;
    case 0xE8: memcpy(&x->imm, M + p, 4); p += 4; x->target = p + x->imm; x->kind = K_CALL; x->end = 1; break;
    case 0xE9: memcpy(&x->imm, M + p, 4); p += 4; x->target = p + x->imm; x->kind = K_JMP; x->end = 1; break;
    case 0xEB: IMM8S(); x->target = p + x->imm; x->kind = K_JMP; x->end = 1; break;
    case 0xF1: { u16 v; memcpy(&v, M + p, 2); x->imm = v; p += 2; x->end = 1; x->kind = K_OTHER; break; }
    case 0xF5: x->reads = 7; x->modifies = FC; break; case 0xF8: case 0xF9: x->writes = FC; break;
    case 0xF6: dec_modrm(x, &p); if (x->reg < 2) IMM8(); if (x->reg != 2) x->writes = 7; break;
    case 0xF7: dec_modrm(x, &p); if (x->reg < 2) IMMV(); if (x->reg != 2) x->writes = 7; break;
    case 0xFE: dec_modrm(x, &p); x->writes = FZ | FPf; break;
    case 0xFF: dec_modrm(x, &p); if (x->reg < 2) x->writes = FZ | FPf; else if (x->reg == 2) { x->kind = K_CIND; x->end = 1; } else if (x->reg == 4) { x->kind = K_JIND; x->end = 1; } else if (x->reg != 6) { x->end = 1; x->kind = K_OTHER; } break;
    default: x->end = 1; x->kind = K_OTHER; break;
    }
    goto done;
two:
    x->two = 1; op = x->op2 = M[p++];
    if (op >= 0x80 && op < 0x90) { memcpy(&x->imm, M + p, 4); p += 4; x->kind = K_JCC; x->reads = (u8)cond_reads(op & 15); x->target = p + x->imm; goto done; }
    if (op >= 0x40 && op < 0x50) { dec_modrm(x, &p); x->reads = (u8)cond_reads(op & 15); goto done; }
    if (op >= 0x90 && op < 0xA0) { dec_modrm(x, &p); x->reads = (u8)cond_reads(op & 15); goto done; }
    if (op >= 0xC8 && op < 0xD0) goto done;
    if (op == 0x71 || op == 0x72 || op == 0x73) { dec_modrm(x, &p); IMM8(); goto done; }
    if (op == 0x77 || op == 0x31 || op == 0xA2) goto done;
    if ((op >= 0x60 && op < 0x80) || op >= 0xD1) { dec_modrm(x, &p); goto done; }
    switch (op) {
    case 0xB6: case 0xB7: case 0xBE: case 0xBF: case 0x1F: dec_modrm(x, &p); break;
    case 0xAF: case 0xC0: case 0xC1: case 0xB0: case 0xB1: dec_modrm(x, &p); x->writes = 7; break;
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: dec_modrm(x, &p); x->writes = FC; break;
    case 0xBA: dec_modrm(x, &p); IMM8(); x->writes = FC; break;
    case 0xBC: case 0xBD: dec_modrm(x, &p); x->writes = 7; break;
    case 0xA4: case 0xAC: dec_modrm(x, &p); IMM8(); x->modifies = 7; break; case 0xA5: case 0xAD: dec_modrm(x, &p); x->modifies = 7; break;
    default: x->end = 1; x->kind = K_OTHER; break;
    }
done:
    x->len = (u8)(p - eip); return 1;
}
/* which flags may be read before being overwritten, starting at eip */
static int scan_live(u32 eip) {
    int need = 0, undecided = 7, jumps = 0;
    for (int n = 0; n < 24 && undecided; n++) {
        I x; if (!decode(eip, &x)) return need;
        need |= x.reads & undecided; undecided &= ~x.writes; eip += x.len;
        if (x.kind == K_JMP) { if (++jumps > 3) return need | undecided; eip = x.target; continue; }
        if (x.kind == K_JCC) { /* look a little down the fall-through; assume the other side may need them */ I y; u32 t = x.target; int u2 = undecided, k = 0; for (; k < 6 && u2; k++) { if (!decode(t, &y)) break; need |= y.reads & u2; u2 &= ~y.writes; t += y.len; if (y.kind) { if (y.kind == K_CIND) u2 = 0; break; } } need |= u2; continue; }
        /* the C runtime's math helpers really do pass flags through call and ret */
        if (x.kind == K_CALL) { if (++jumps > 3) return need | undecided; eip = x.target; continue; }
        if (x.kind == K_CIND) return need;
        if (x.kind == K_RET || x.kind == K_JIND) return need | (undecided & (FC | FZ));
        if (x.end) return x.op == 0xF1 ? need : need | undecided;
    }
    return need | undecided;
}

/* ---------- compile state ---------- */
static int top, fl_state, fl_pol, fl_dirty;            /* fl_state: 0 = in memory, 1 = in NZCV */
static int ebp_ok;
static I ins[160]; static int nins, ncomp;
typedef struct { u32 *from; u32 target; int top, flush, pol; int isb; } Stub;
static Stub stubs[160]; static int nstub;

static void flags_flush(void) {           /* NZCV -> memory (keeps NZCV) */
    if (fl_state && fl_dirty) { e(0xD53B4200 | W9); STC(W9, lf_nzcv); movi(W9, (u32)fl_pol); STC(W9, lf_type); fl_dirty = 0; }
}
static void flags_need(void) { if (!fl_state) { bl_to(L_loadflags); fl_state = 1; fl_pol = 1; fl_dirty = 0; } }
static void flags_set(int pol) { fl_state = 1; fl_pol = pol; fl_dirty = 1; }
static void nzcv_clobber(int live) { if (live) flags_flush(); fl_state = 0; }

typedef struct { int mode, reg; s32 imm; } Ea;         /* 0: [XM, wreg, uxtw]  1: [xreg, #imm] */
static void ebp_ptr(void) { if (!ebp_ok) { e(0x8B204000 | G(EBP) << 16 | XM << 5 | XB); ebp_ok = 1; } }
static void ea_reg(I *x, int d) {                      /* d = effective address (w) */
    s32 disp = x->disp + (x->seg ? (s32)C.fs_base : 0);
    if (x->base < 0 && x->index < 0) { movi(d, (u32)disp); return; }
    if (x->base >= 0 && x->index < 0) { addi(d, G(x->base), disp); return; }
    if (x->base < 0) { if (disp) { int t = d == G(x->index) ? W15 : d; movi(t, (u32)disp); rrrs(ADD, d, t, G(x->index), 0, x->scale); } else lsli(d, G(x->index), x->scale); return; }
    rrrs(ADD, d, G(x->base), G(x->index), 0, x->scale); addi(d, d, disp);
}
static Ea ea_mem(I *x, int sz) {
    Ea a = { 0, X17, 0 };
    if (!x->seg && x->index < 0 && x->base >= 0) {
        s32 d = x->disp; if (!d && x->base != EBP) { a.reg = G(x->base); return a; }
        if ((d >= -256 && d < 256) || (d >= 0 && d < 4096 * sz && !(d % sz))) {
            a.mode = 1; a.imm = d; if (x->base == EBP) { ebp_ptr(); a.reg = XB; } else { e(0x8B204000 | G(x->base) << 16 | XM << 5 | X17); a.reg = X17; } return a;
        }
    }
    ea_reg(x, X17); return a;
}
/* size/opc specific access: regoff, scaled, unscaled opcodes */
typedef struct { u32 ro, sc, us; int sz; } Acc;
static const Acc LD32 = { 0xB8604800, 0xB9400000, 0xB8400000, 4 }, ST32 = { 0xB8204800, 0xB9000000, 0xB8000000, 4 }, LD16 = { 0x78604800, 0x79400000, 0x78400000, 2 }, ST16 = { 0x78204800, 0x79000000, 0x78000000, 2 },
    LD8 = { 0x38604800, 0x39400000, 0x38400000, 1 }, ST8 = { 0x38204800, 0x39000000, 0x38000000, 1 }, LDS8 = { 0x38E04800, 0x39C00000, 0x38C00000, 1 }, LDS16 = { 0x78E04800, 0x79C00000, 0x78C00000, 2 },
    LDD = { 0xFC604800, 0xFD400000, 0xFC400000, 8 }, STD = { 0xFC204800, 0xFD000000, 0xFC000000, 8 }, LDSf = { 0xBC604800, 0xBD400000, 0xBC400000, 4 }, STSf = { 0xBC204800, 0xBD000000, 0xBC000000, 4 }, LDX = { 0xF8604800, 0xF9400000, 0xF8400000, 8 }, STX = { 0xF8204800, 0xF9000000, 0xF8000000, 8 };
static void acc(const Acc *c, Ea a, int t) {
    if (!a.mode) e(c->ro | a.reg << 16 | XM << 5 | t);
    else if (a.imm >= 0 && !(a.imm % c->sz) && a.imm / c->sz < 4096) e(c->sc | (u32)(a.imm / c->sz) << 10 | a.reg << 5 | t);
    else e(c->us | ((u32)a.imm & 0x1ff) << 12 | a.reg << 5 | t);
}
static const Acc *ldn(int sz) { return sz == 4 ? &LD32 : sz == 2 ? &LD16 : &LD8; }
static const Acc *stn(int sz) { return sz == 4 ? &ST32 : sz == 2 ? &ST16 : &ST8; }

static void set_dirty_reg(int r) { if (r == EBP) ebp_ok = 0; }
static int getr(int r, int sz, int tmp) { if (sz == 4) return G(r); if (sz == 2) { ubfx(tmp, G(r), 0, 16); return tmp; } if (r < 4) ubfx(tmp, G(r), 0, 8); else ubfx(tmp, G(r - 4), 8, 8); return tmp; }
static void putr(int r, int sz, int v) { if (sz == 4) mov(G(r), v); else if (sz == 2) bfi(G(r), v, 0, 16); else if (r < 4) bfi(G(r), v, 0, 8); else bfi(G(r - 4), v, 8, 8); set_dirty_reg(sz == 1 ? r & 3 : r); }

/* dst = a op b with optional flags. b is a register or immediate (bi=1). Result register returned in d (w reg). For sub-32-bit sizes operands are zero-extended. */
static void alu_emit(int op, int d, int a, int b, int bi, u32 imm, int sz, int live, int keep) {
    int nf = live & (FC | FZ), sh = sz == 4 ? 0 : sz == 2 ? 16 : 24;
    if (sz != 4 && bi) imm &= sz == 2 ? 0xffff : 0xff;
    if (op == 0 || op == 5 || op == 7) {
        int sub = op != 0;
        if (nf) {
            if (!sh) {
                int dd = op == 7 || !keep ? WZ : d;
                if (bi) { if (!addsub_imm(sub, 1, dd, a, imm)) { if ((s32)imm < 0 && imm != 0x80000000u && (u32)-(s32)imm < 4096 && 0) ; movi(W14, imm); rrr(sub ? SUBS : ADDS, dd, a, W14); } } else rrr(sub ? SUBS : ADDS, dd, a, b);
                if (live & FPf) { if (dd == WZ) { if (bi) { movi(W14, imm); rrr(sub ? SUB : ADD, W13, a, W14); } else rrr(sub ? SUB : ADD, W13, a, b); STC(W13, lf_res); } else STC(d, lf_res); }
            } else {
                lsli(W13, a, sh);
                if (bi) { movi(W14, imm << sh); rrr(sub ? SUBS : ADDS, W13, W13, W14); } else rrrs(sub ? SUBS : ADDS, W13, W13, b, 0, sh);
                if (keep && op != 7) lsri(d, W13, sh);
                if (live & FPf) { lsri(W13, W13, sh); STC(W13, lf_res); }
            }
            flags_set(sub ? 1 : 2);
        } else {
            if (op == 7 || !keep) { if (live & FPf) { if (bi) movi(W14, imm); rrr(sub ? SUB : ADD, W13, a, bi ? W14 : b); STC(W13, lf_res); movi(W13, 0); e(0x6A1F03FF); flags_set(2); } return; }
            if (bi) { if (!addsub_imm(sub, 0, d, a, imm)) addi(d, a, sub ? -(s32)imm : (s32)imm); } else rrr(sub ? SUB : ADD, d, a, b);
            if (live & FPf) { STC(d, lf_res); e(0x6A1F03FF); flags_set(2); }
        }
        return;
    }
    /* logic: and(4) or(1) xor(6) */
    u32 ro = op == 4 ? AND : op == 1 ? ORR : EOR, en; int dd = keep ? d : W13;
    if (bi && sz == 4 && imm == 0xffffffffu && op != 6) { if (op == 4) mov(dd, a); else movi(dd, 0xffffffffu); }
    else if (bi && imm == 0) { if (op == 4) movi(dd, 0); else mov(dd, a); }
    else if (bi && bitmask(imm, &en)) e(logop(op) | en | a << 5 | dd);
    else { if (bi) { movi(W14, imm); b = W14; } rrr(ro, dd, a, b); }
    if (nf) { if (!sh) rrr(ANDS, WZ, dd, dd); else { lsli(W12, dd, sh); rrr(ANDS, WZ, W12, W12); } flags_set(2); }
    if (live & FPf) { STC(dd, lf_res); if (!nf) { e(0x6A1F03FF); flags_set(2); } }
}

static int host_cond(int c) {           /* x86 condition -> ARM condition given current polarity; -1 when not expressible */
    int sub = fl_pol == 1;
    switch (c) { case 0: return VS; case 1: return VC; case 2: return sub ? CCc : CS; case 3: return sub ? CS : CCc; case 4: return EQ; case 5: return NE; case 6: return sub ? LS : -1; case 7: return sub ? HI : -1; case 8: return MI; case 9: return PL; case 12: return LT; case 13: return GE; case 14: return LE; case 15: return GT; }
    return -1;
}
/* returns ARM condition, making flags available; for awkward cases synthesises one */
static int cond_get(int c, int live_after) {
    if ((c >> 1) == 5) { flags_flush(); bl_to(L_getpf); nzcv_clobber(live_after); rrr(ANDS, WZ, W9, W9); fl_state = 0; return (c & 1) ? EQ : NE; }
    flags_need(); int h = host_cond(c); if (h >= 0) return h;
    /* add-polarity BE/A: flip the carry so that LS/HI work */
    flags_flush(); e(0xD53B4200 | W9); e(0x52000000 | 3 << 16 | 0 << 10 | W9 << 5 | W9); /* eor w9,w9,#1<<29 */
    e(0xD51B4200 | W9); fl_pol = 1; fl_dirty = 0; /* memory copy already valid */
    return host_cond(c);
}

static void emit_exit(u32 target, int from_eip) {     /* direct, linkable */
    movi(W2, (u32)top); u32 *sk = NULL; (void)from_eip;
    if (target <= (u32)from_eip) { LDC(W9, stop); sk = cbnz(W9); }
    u32 *patch = cc; e(0x14000001);                    /* b +1 until linked */
    if (sk) here(sk);
    movi(W0, target); movi(W1, (u32)(patch - cc_base) + 1); b_to(L_exit_link);
}
static void emit_indirect(void) {                      /* target in w0 */
    movi(W2, (u32)top);
    e(0x92403C00 | W0 << 5 | W9);                      /* and x9,x0,#0xffff */
    e(0xF9400000 | (O(jit_jc) / 8) << 10 | XC << 5 | W10);
    e(0x8B000000 | W9 << 16 | 4 << 10 | W10 << 5 | W9); /* add x9,x10,x9,lsl#4 */
    e(0xA9400000 | W13 << 10 | W9 << 5 | W11);         /* ldp x11,x13,[x9] */
    e(0x2A0003E0 | W0 << 16 | W12);                    /* mov w12,w0 */
    e(0xF2C00000 | (u32)(top + 1) << 5 | W12);         /* movk x12,#top+1,lsl#32 */
    e(0xEB00001F | W12 << 16 | W11 << 5);              /* cmp x11,x12 */
    u32 *miss = bc(NE); e(0xD61F0000 | W13 << 5); here(miss); b_to(L_exit_nolink);
}
static int from_jcc;
static void add_stub(u32 *from, u32 target, int live) { Stub *s = &stubs[nstub++]; s->from = from; s->target = target; s->top = top; s->pol = fl_pol; s->flush = live && fl_state && fl_dirty; s->isb = from_jcc; }

static void fallback(I *x) {
    ops_fallback++; fb_hist[x->two ? 256 + x->op2 : x->op == 0xD8 ? 512 : (x->op >= 0xD8 && x->op < 0xE0) ? 512 + (x->op - 0xD8) * 8 + x->reg + (x->mod == 3 ? 64 : 0) : x->op]++;
    if ((x->reads | x->live | (7 & ~x->writes)) && fl_state) flags_flush();
    movi(W0, x->eip); movi(W2, (u32)top); bl_to(L_interp); fl_state = 0; ebp_ok = 0;
}

#define ST(i) (8 + ((top + (i)) & 7))
static void fcom_emit(int n, int m, int zero) {        /* compare dn with dm, set fsw C3/C2/C0; clobbers NZCV */
    e((zero ? 0x1E602008u : 0x1E602000u | m << 16) | n << 5);
    cset(W9, MI); cset(W10, EQ); lsli(W9, W9, 8); rrrs(ORR, W9, W9, W10, 0, 14); movi(W10, 0x4500); e(0x1A800000 | W9 << 16 | VS << 12 | W10 << 5 | W9); /* csel w9 = vs ? w10 : w9 */
    LDCH(W10, fsw); movi(W11, 0x4500); e(0x0A200000 | W11 << 16 | W10 << 5 | W10); rrr(ORR, W10, W10, W9); STCH(W10, fsw);
}
static int farith_op(int r, int d, int a, int b) {     /* d = a op b, x86 /r numbering */
    switch (r) { case 0: rrr(0x1E602800, d, a, b); return 1; case 1: rrr(0x1E600800, d, a, b); return 1; case 4: rrr(0x1E603800, d, a, b); return 1; case 5: rrr(0x1E603800, d, b, a); return 1; case 6: rrr(0x1E601800, d, a, b); return 1; case 7: rrr(0x1E601800, d, b, a); return 1; }
    return 0;
}
static int x87(I *x) {
    int op = x->op, r = x->reg, i = x->rm;
    if (x->mod != 3) {
        Ea a;
        switch (op) {
        case 0xD8: case 0xDC: case 0xDA: case 0xDE:
            if (op == 0xD8) { a = ea_mem(x, 4); acc(&LDSf, a, 0); e(0x1E22C000); } else if (op == 0xDC) { a = ea_mem(x, 8); acc(&LDD, a, 0); }
            else if (op == 0xDA) { a = ea_mem(x, 4); acc(&LD32, a, W0); e(0x1E620000); } else { a = ea_mem(x, 2); acc(&LDS16, a, W0); e(0x1E620000); }
            if (r == 2 || r == 3) { nzcv_clobber(x->live); fcom_emit(ST(0), 0, 0); if (r == 3) top = (top + 1) & 7; return 1; }
            return farith_op(r, ST(0), ST(0), 0);
        case 0xD9:
            if (r == 0) { a = ea_mem(x, 4); acc(&LDSf, a, 0); top = (top - 1) & 7; e(0x1E22C000 | ST(0)); return 1; }
            if (r == 2 || r == 3) { a = ea_mem(x, 4); e(0x1E624000 | ST(0) << 5); acc(&STSf, a, 0); if (r == 3) top = (top + 1) & 7; return 1; }
            if (r == 5) { a = ea_mem(x, 2); acc(&LD16, a, W0); STCH(W0, fcw); return 1; }
            if (r == 7) { a = ea_mem(x, 2); LDCH(W0, fcw); acc(&ST16, a, W0); return 1; }
            return 0;
        case 0xDB:
            if (r == 0) { a = ea_mem(x, 4); acc(&LD32, a, W0); top = (top - 1) & 7; e(0x1E620000 | W0 << 5 | ST(0)); return 1; }
            if (r == 2 || r == 3) { e(0x1E604000 | ST(0) << 5); bl_to(L_round); nzcv_clobber(x->live); e(0x1E780000 | W0); e(0x31000400 | W0 << 5 | W1); e(0x1A800000 | W0 << 16 | VS << 12 | W1 << 5 | W0); /* overflow -> 80000000h */ a = ea_mem(x, 4); acc(&ST32, a, W0); if (r == 3) top = (top + 1) & 7; return 1; }
            return 0;
        case 0xDD:
            if (r == 0) { a = ea_mem(x, 8); top = (top - 1) & 7; acc(&LDD, a, ST(0)); return 1; }
            if (r == 2 || r == 3) { a = ea_mem(x, 8); acc(&STD, a, ST(0)); if (r == 3) top = (top + 1) & 7; return 1; }
            return 0;
        case 0xDF:
            if (r == 0) { a = ea_mem(x, 2); acc(&LDS16, a, W0); top = (top - 1) & 7; e(0x1E620000 | W0 << 5 | ST(0)); return 1; }
            if (r == 5 || r == 7) return 0;     /* 64-bit integer load/store: the interpreter keeps them exact */
            if (0) { e(0x1E604000 | ST(0) << 5); bl_to(L_round); nzcv_clobber(x->live); e(0x9E780000 | W0); e(0xB1000400 | W0 << 5 | W1); e(0x9A800000 | W0 << 16 | VS << 12 | W1 << 5 | W0); a = ea_mem(x, 8); acc(&STX, a, W0); top = (top + 1) & 7; return 1; }
            return 0;
        }
        return 0;
    }
    static const int map[8] = { 0, 1, 2, 3, 5, 4, 7, 6 };
    switch (op) {
    case 0xD8: if (r == 2 || r == 3) { nzcv_clobber(x->live); fcom_emit(ST(0), ST(i), 0); if (r == 3) top = (top + 1) & 7; return 1; } return farith_op(r, ST(0), ST(0), ST(i));
    case 0xDC: if (r == 2 || r == 3) return 0; return farith_op(map[r], ST(i), ST(i), ST(0));
    case 0xDE: if (r == 3 && i == 1) { nzcv_clobber(x->live); fcom_emit(ST(0), ST(1), 0); top = (top + 2) & 7; return 1; } if (r == 2 || r == 3) return 0; farith_op(map[r], ST(i), ST(i), ST(0)); top = (top + 1) & 7; return 1;
    case 0xD9:
        if (r == 0) { int s = ST(i); top = (top - 1) & 7; e(0x1E604000 | s << 5 | ST(0)); return 1; }
        if (r == 1) { if (i) return 0; if (i) { e(0x1E604000 | ST(0) << 5); e(0x1E604000 | ST(i) << 5 | ST(0)); e(0x1E604000 | 0 << 5 | ST(i)); } return 1; }
        switch (x->modrm) {
        case 0xD0: return 1; case 0xE0: e(0x1E614000 | ST(0) << 5 | ST(0)); return 1; case 0xE1: e(0x1E60C000 | ST(0) << 5 | ST(0)); return 1; case 0xFA: e(0x1E61C000 | ST(0) << 5 | ST(0)); return 1;
        case 0xE4: nzcv_clobber(x->live); fcom_emit(ST(0), 0, 1); return 1;
        case 0xE8: top = (top - 1) & 7; e(0x1E6E1000 | ST(0)); return 1; case 0xEE: top = (top - 1) & 7; e(0x9E6703E0 | ST(0)); return 1;
        case 0xFC: e(0x1E604000 | ST(0) << 5); bl_to(L_round); e(0x1E604000 | ST(0)); return 1;
        }
        return 0;
    case 0xDA: if (x->modrm == 0xE9) { nzcv_clobber(x->live); fcom_emit(ST(0), ST(1), 0); top = (top + 2) & 7; return 1; } return 0;
    case 0xDD: if (r == 0) return 1; if (r == 2 || r == 3) { e(0x1E604000 | ST(0) << 5 | ST(i)); if (r == 3) top = (top + 1) & 7; return 1; } if (r == 4 || r == 5) { nzcv_clobber(x->live); fcom_emit(ST(0), ST(i), 0); if (r == 5) top = (top + 1) & 7; return 1; } return 0;
    case 0xDF: if (x->modrm == 0xE0) { LDCH(W9, fsw); if (top) { movi(W10, (u32)top << 11); rrr(ORR, W9, W9, W10); } bfi(G(EAX), W9, 0, 16); return 1; } return 0;
    }
    return 0;
}
/* does this x87 instruction, when interpreted, change the stack top?  (then the block must end) */
static int x87_topchange(I *x) { int op = x->op, r = x->reg; if (x->mod != 3) { if (op == 0xDB) return 1; if (op == 0xDF) return 1; if (op == 0xDD) return r == 4 || r == 6 || r == 1; if (op == 0xD9) return r == 4; return 0; } if (op == 0xD9) return 1; return op == 0xDB ? x->modrm == 0xE3 : 1; }

#define MMr(r) (16 + (r))
static void v3(u32 op, int d, int n, int m) { e(op | m << 16 | n << 5 | d); }
static int mmx(I *x) {
    int op = x->op2, d = MMr(x->reg), s; Ea a;
    if (op == 0x77) return 1;
    if (op == 0x6E) { if (x->mod == 3) e(0x1E270000 | G(x->rm) << 5 | d); else { a = ea_mem(x, 4); acc(&LDSf, a, d); } return 1; }
    if (op == 0x7E) { if (x->mod == 3) { e(0x1E260000 | d << 5 | G(x->rm)); set_dirty_reg(x->rm); } else { a = ea_mem(x, 4); acc(&STSf, a, d); } return 1; }
    if (op == 0x7F) { if (x->mod == 3) e(0x1E604000 | d << 5 | MMr(x->rm)); else { a = ea_mem(x, 8); acc(&STD, a, d); } return 1; }
    if (op >= 0x71 && op <= 0x73) {
        int v = MMr(x->rm), es = op == 0x71 ? 16 : op == 0x72 ? 32 : 64, c = (int)x->imm, sub = x->reg; if (x->mod != 3) return 0;
        if (!c) return 1;
        if (sub == 6) { if (c >= es) { e(0x9E6703E0 | v); return 1; } e((es == 64 ? 0x5F005400u : 0x0F005400u) | (u32)(es + c) << 16 | v << 5 | v); return 1; }       /* shl */
        if (sub == 2) { if (c >= es) { e(0x9E6703E0 | v); return 1; } e((es == 64 ? 0x7F000400u : 0x2F000400u) | (u32)(2 * es - c) << 16 | v << 5 | v); return 1; }   /* ushr */
        if (sub == 4 && es != 64) { if (c >= es) c = es - 1 ? es : es; if (c > es) c = es; e(0x0F000400u | (u32)(2 * es - c) << 16 | v << 5 | v); return 1; }         /* sshr */
        return 0;
    }
    if (x->mod == 3) s = MMr(x->rm); else { s = 0; a = ea_mem(x, (op >= 0x60 && op <= 0x62) ? 4 : 8); acc((op >= 0x60 && op <= 0x62) ? &LDSf : &LDD, a, 0); }
    switch (op) {
    case 0x6F: e(0x1E604000 | s << 5 | d); return 1;
    case 0x60: v3(0x0E003800, d, d, s); return 1; case 0x61: v3(0x0E403800, d, d, s); return 1; case 0x62: v3(0x0E803800, d, d, s); return 1;
    case 0x68: v3(0x0E007800, d, d, s); return 1; case 0x69: v3(0x0E407800, d, d, s); return 1; case 0x6A: v3(0x0E807800, d, d, s); return 1;
    case 0x64: v3(0x0E203400, d, d, s); return 1; case 0x65: v3(0x0E603400, d, d, s); return 1; case 0x66: v3(0x0EA03400, d, d, s); return 1;
    case 0x74: v3(0x2E208C00, d, d, s); return 1; case 0x75: v3(0x2E608C00, d, d, s); return 1; case 0x76: v3(0x2EA08C00, d, d, s); return 1;
    case 0xD5: v3(0x0E609C00, d, d, s); return 1;
    case 0xD8: v3(0x2E202C00, d, d, s); return 1; case 0xD9: v3(0x2E602C00, d, d, s); return 1; case 0xDC: v3(0x2E200C00, d, d, s); return 1; case 0xDD: v3(0x2E600C00, d, d, s); return 1;
    case 0xE8: v3(0x0E202C00, d, d, s); return 1; case 0xE9: v3(0x0E602C00, d, d, s); return 1; case 0xEC: v3(0x0E200C00, d, d, s); return 1; case 0xED: v3(0x0E600C00, d, d, s); return 1;
    case 0xDB: v3(0x0E201C00, d, d, s); return 1; case 0xDF: v3(0x0E601C00, d, s, d); return 1; /* bic d = s & ~d */
    case 0xEB: v3(0x0EA01C00, d, d, s); return 1; case 0xEF: v3(0x2E201C00, d, d, s); return 1;
    case 0xF8: v3(0x2E208400, d, d, s); return 1; case 0xF9: v3(0x2E608400, d, d, s); return 1; case 0xFA: v3(0x2EA08400, d, d, s); return 1;
    case 0xFC: v3(0x0E208400, d, d, s); return 1; case 0xFD: v3(0x0E608400, d, d, s); return 1; case 0xFE: v3(0x0EA08400, d, d, s); return 1;
    case 0xE5: v3(0x0E60C000, 1, d, s); e(0x0F108400 | 1 << 5 | d); return 1;                       /* smull v1.4s ; shrn #16 */
    case 0xF5: v3(0x0E60C000, 1, d, s); v3(0x4EA0BC00, 1, 1, 1); e(0x1E604000 | 1 << 5 | d); return 1; /* smull ; addp v1.4s */
    case 0xD1: case 0xD2: case 0xD3: case 0xF1: case 0xF2: case 0xF3: case 0xE1: case 0xE2: {        /* shift by register; counts above 127 do not occur */
        int es = (op & 3); /* 1: w 2: d 3: q */ int left = op >= 0xF1, ar = op == 0xE1 || op == 0xE2;
        if (es == 3) e(0x1E604000 | s << 5 | 1); else e((es == 1 ? 0x0E020400u : 0x0E040400u) | s << 5 | 1);    /* dup v1 = low element */
        if (!left) e((es == 3 ? 0x7EE0B800u : es == 1 ? 0x2E60B800u : 0x2EA0B800u) | 1 << 5 | 1);               /* neg */
        v3((ar ? 0u : 0x20000000u) | (es == 3 ? 0x5EE04400u : es == 1 ? 0x0E604400u : 0x0EA04400u), d, d, 1); return 1; }
    }
    return 0;
}

static void push_reg(int w) { addi(G(ESP), G(ESP), -4); e(ST32.ro | G(ESP) << 16 | XM << 5 | w); }
static void pop_reg(int w) { e(LD32.ro | G(ESP) << 16 | XM << 5 | w); addi(G(ESP), G(ESP), 4); }

/* translate one instruction; returns 1 if native, 0 to use the interpreter */
static int one(I *x, int idx) {
    int op = x->op, sz, live = x->live; Ea a; u32 nip = x->eip + x->len;
    if (x->two) {
        op = x->op2; sz = x->opsz16 ? 2 : 4;
        if (op >= 0x80 && op < 0x90) goto jcc;
        if (op >= 0x40 && op < 0x50) { if (sz != 4) return 0; int s; if (x->mod == 3) s = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W0); s = W0; } int c = cond_get(op & 15, live); e(0x1A800000 | G(x->reg) << 16 | c << 12 | s << 5 | G(x->reg)); set_dirty_reg(x->reg); return 1; }
        if (op >= 0x90 && op < 0xA0) { int c = cond_get(op & 15, live); cset(W0, c); if (x->mod == 3) putr(x->rm, 1, W0); else { a = ea_mem(x, 1); acc(&ST8, a, W0); } return 1; }
        if (op >= 0xC8 && op < 0xD0) { e(0x5AC00800 | G(op & 7) << 5 | G(op & 7)); set_dirty_reg(op & 7); return 1; }
        switch (op) {
        case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
            int ss = op & 1 ? 2 : 1, sg = op >= 0xBE, d = sz == 4 ? G(x->reg) : W0;
            if (x->mod == 3) { int r = x->rm, src = ss == 2 ? G(r) : G(r & 3), lsb = ss == 1 && r >= 4 ? 8 : 0; if (sg) sbfx(d, src, lsb, ss * 8); else ubfx(d, src, lsb, ss * 8); }
            else { a = ea_mem(x, ss); acc(sg ? (ss == 2 ? &LDS16 : &LDS8) : (ss == 2 ? &LD16 : &LD8), a, d); }
            if (sz == 2) putr(x->reg, 2, W0); set_dirty_reg(x->reg); return 1; }
        case 0xAF: { if (live || sz != 4) return 0; int s; if (x->mod == 3) s = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W0); s = W0; } rrr(0x1B007C00, G(x->reg), G(x->reg), s); set_dirty_reg(x->reg); return 1; }
        case 0x1F: return 1;
        }
        if ((op >= 0x60 && op < 0x80) || op >= 0xD1) return mmx(x);
        return 0;
    }
    if (op < 0x40 && (op & 7) < 6) {
        int o = op >> 3, f = op & 7; sz = f & 1 ? (x->opsz16 ? 2 : 4) : 1;
        if (o == 2 || o == 3) { /* adc / sbb, 32 bit only */
            if (sz != 4 || (live & FPf)) return 0; int d, s, mem = 0; a.mode = 0; a.reg = 0; a.imm = 0;
            if (f == 5) { d = G(EAX); movi(W1, x->imm); s = W1; }
            else if (f == 1) { s = G(x->reg); if (x->mod == 3) d = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W0); d = W0; mem = 1; } }
            else { d = G(x->reg); if (x->mod == 3) s = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W1); s = W1; } }
            flags_need(); int want = o == 2 ? 2 : 1;
            if (fl_pol != want) { e(0xD53B4200 | W9); e(0x52000000 | 3 << 16 | W9 << 5 | W9); e(0xD51B4200 | W9); }
            if (o == 3 && d == s && !mem) { rrr(0x7A000000, d, d, s); } else rrr(o == 2 ? 0x3A000000u : 0x7A000000u, d, d, s);
            flags_set(want); if (mem) acc(&ST32, a, W0); else set_dirty_reg(f == 5 ? EAX : f == 1 ? x->rm : x->reg); return 1;
        }
        if (f >= 4) { if (f == 5 && sz == 4) { alu_emit(o, G(EAX), G(EAX), 0, 1, x->imm, 4, live, 1); return 1; } int r = getr(EAX, sz, W0); alu_emit(o, W0, r, 0, 1, x->imm, sz, live, 1); if (o != 7) putr(EAX, sz, W0); return 1; }
        if (f < 2) { /* rm op= reg */
            if (x->mod == 3) {
                if (o == 6 && x->rm == x->reg && sz == 4) { movi(G(x->rm), 0); if (live) { e(0x6A1F03FF); if (live & FPf) STC(WZ, lf_res); flags_set(2); } set_dirty_reg(x->rm); return 1; }
                if (sz == 4) { alu_emit(o, G(x->rm), G(x->rm), G(x->reg), 0, 0, 4, live, 1); if (o != 7) set_dirty_reg(x->rm); return 1; }
                int r = getr(x->rm, sz, W0), s = getr(x->reg, sz, W1); alu_emit(o, W0, r, s, 0, 0, sz, live, 1); if (o != 7) putr(x->rm, sz, W0); return 1;
            }
            a = ea_mem(x, sz); acc(ldn(sz), a, W0); int s = getr(x->reg, sz, W1); alu_emit(o, W0, W0, s, 0, 0, sz, live, 1); if (o != 7) acc(stn(sz), a, W0); return 1;
        }
        int s; if (x->mod == 3) { if (o == 6 && x->rm == x->reg && sz == 4) { movi(G(x->reg), 0); if (live) { e(0x6A1F03FF); if (live & FPf) STC(WZ, lf_res); flags_set(2); } set_dirty_reg(x->reg); return 1; } s = getr(x->rm, sz, W1); } else { a = ea_mem(x, sz); acc(ldn(sz), a, W1); s = W1; }
        if (sz == 4) { alu_emit(o, G(x->reg), G(x->reg), s, 0, 0, 4, live, 1); if (o != 7) set_dirty_reg(x->reg); return 1; }
        int r = getr(x->reg, sz, W0); alu_emit(o, W0, r, s, 0, 0, sz, live, 1); if (o != 7) putr(x->reg, sz, W0); return 1;
    }
    if (op >= 0x40 && op < 0x50) { /* inc/dec */
        if (x->opsz16 || (live & FC)) return 0; int r = G(op & 7); alu_emit(op < 0x48 ? 0 : 5, r, r, 0, 1, 1, 4, live, 1); set_dirty_reg(op & 7); return 1; }
    if (op >= 0x50 && op < 0x58) { if (x->opsz16) return 0; if ((op & 7) == ESP) { mov(W0, G(ESP)); push_reg(W0); } else push_reg(G(op & 7)); return 1; }
    if (op >= 0x58 && op < 0x60) { if (x->opsz16) return 0; if ((op & 7) == ESP) { e(LD32.ro | G(ESP) << 16 | XM << 5 | G(ESP)); } else pop_reg(G(op & 7)); set_dirty_reg(op & 7); return 1; }
    if (op >= 0x70 && op < 0x80) {
jcc:    ;
        int c = cond_get(op & 15, live); u32 *p = bc(c); int lt = scan_live(x->target) ; from_jcc = (int)x->eip; add_stub(p, x->target, lt); (void)idx; return 1;
    }
    if (op >= 0xB0 && op < 0xB8) { movi(W0, x->imm); putr(op & 7, 1, W0); return 1; }
    if (op >= 0xB8 && op < 0xC0) { if (x->opsz16) { movi(W0, x->imm); putr(op & 7, 2, W0); } else { movi(G(op & 7), x->imm); set_dirty_reg(op & 7); } return 1; }
    if (op >= 0x91 && op < 0x98) { if (x->opsz16) return 0; int r = op & 7; mov(W0, G(r)); mov(G(r), G(EAX)); mov(G(EAX), W0); set_dirty_reg(r); return 1; }
    if (op >= 0xD8 && op < 0xE0) return x87(x);
    sz = op & 1 ? (x->opsz16 ? 2 : 4) : 1;
    switch (op) {
    case 0x90: case 0x9B: return 1;
    case 0x68: case 0x6A: if (x->opsz16) return 0; movi(W0, x->imm); push_reg(W0); return 1;
    case 0x69: case 0x6B: { if (live || x->opsz16) return 0; int s; if (x->mod == 3) s = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W0); s = W0; } movi(W1, x->imm); rrr(0x1B007C00, G(x->reg), s, W1); set_dirty_reg(x->reg); return 1; }
    case 0x80: case 0x82: case 0x81: case 0x83: {
        sz = (op & 1) ? (x->opsz16 ? 2 : 4) : 1; int o = x->reg;
        if (o == 2 || o == 3) { if (sz != 4 || (live & FPf)) return 0; int d = x->mod == 3 ? G(x->rm) : W0; a.mode = 0; a.reg = 0; a.imm = 0; if (x->mod != 3) { a = ea_mem(x, 4); acc(&LD32, a, W0); } movi(W1, x->imm); flags_need(); int want = o == 2 ? 2 : 1; if (fl_pol != want) { e(0xD53B4200 | W9); e(0x52000000 | 3 << 16 | W9 << 5 | W9); e(0xD51B4200 | W9); } rrr(o == 2 ? 0x3A000000u : 0x7A000000u, d, d, W1); flags_set(want); if (x->mod != 3) acc(&ST32, a, W0); else set_dirty_reg(x->rm); return 1; }
        if (x->mod == 3) { if (sz == 4) { alu_emit(o, G(x->rm), G(x->rm), 0, 1, x->imm, 4, live, 1); if (o != 7) set_dirty_reg(x->rm); return 1; } int r = getr(x->rm, sz, W0); alu_emit(o, W0, r, 0, 1, x->imm, sz, live, 1); if (o != 7) putr(x->rm, sz, W0); return 1; }
        a = ea_mem(x, sz); acc(ldn(sz), a, W0); alu_emit(o, W0, W0, 0, 1, x->imm, sz, live, 1); if (o != 7) acc(stn(sz), a, W0); return 1; }
    case 0x84: case 0x85: {
        if (!live) return 1; int r, s; if (x->mod == 3) r = getr(x->rm, sz, W0); else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); r = W0; }
        s = getr(x->reg, sz, W1); if (x->mod == 3 && x->rm == x->reg && sz == 4) { rrr(ANDS, WZ, r, r); if (live & FPf) STC(r, lf_res); flags_set(2); return 1; }
        if (sz == 4 && !(live & FPf)) { rrr(ANDS, WZ, r, s); flags_set(2); return 1; } alu_emit(4, W13, r, s, 0, 0, sz, live, 0); return 1; }
    case 0x86: case 0x87: { if (x->mod == 3) { int r = getr(x->rm, sz, W0), s = getr(x->reg, sz, W1); if (sz == 4) { mov(W0, r); mov(W1, s); } putr(x->rm, sz, W1); putr(x->reg, sz, W0); return 1; } a = ea_mem(x, sz); acc(ldn(sz), a, W0); int s = getr(x->reg, sz, W1); acc(stn(sz), a, s); putr(x->reg, sz, W0); return 1; }
    case 0x88: case 0x89: { if (x->mod == 3) { int s = getr(x->reg, sz, W1); putr(x->rm, sz, s); return 1; } a = ea_mem(x, sz); int s = sz == 4 || sz == 2 ? G(x->reg) : x->reg < 4 ? G(x->reg) : getr(x->reg, 1, W1); acc(stn(sz), a, s); return 1; }
    case 0x8A: case 0x8B: { if (x->mod == 3) { int s = getr(x->rm, sz, W1); putr(x->reg, sz, s); return 1; } a = ea_mem(x, sz); if (sz == 4) { acc(&LD32, a, G(x->reg)); set_dirty_reg(x->reg); } else { acc(ldn(sz), a, W0); putr(x->reg, sz, W0); } return 1; }
    case 0x8D: { if (x->mod == 3) return 0; u8 sg = x->seg; x->seg = 0; if (x->opsz16) { ea_reg(x, W0); putr(x->reg, 2, W0); } else { ea_reg(x, G(x->reg)); } x->seg = sg; set_dirty_reg(x->reg); return 1; }
    case 0x8F: return 0;
    case 0x98: if (x->opsz16) return 0; sbfx(G(EAX), G(EAX), 0, 16); return 1;
    case 0x99: if (x->opsz16) return 0; asri(G(EDX), G(EAX), 31); return 1;
    case 0xA0: a = ea_mem(x, 1); acc(&LD8, a, W0); putr(EAX, 1, W0); return 1;
    case 0xA1: a = ea_mem(x, sz); if (sz == 4) acc(&LD32, a, G(EAX)); else { acc(&LD16, a, W0); putr(EAX, 2, W0); } return 1;
    case 0xA2: case 0xA3: a = ea_mem(x, sz); acc(stn(sz), a, G(EAX)); return 1;
    case 0xA8: case 0xA9: if (!live) return 1; { int r = getr(EAX, sz, W0); alu_emit(4, W13, r, 0, 1, x->imm, sz, live, 0); return 1; }
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: {
        int o = x->reg, c = (int)x->imm; if (!c) return 1;
        if (c == 1 && (o == 4 || o == 6) && live) { if (x->mod == 3) { if (sz == 4) { alu_emit(0, G(x->rm), G(x->rm), G(x->rm), 0, 0, 4, live, 1); set_dirty_reg(x->rm); } else { int r = getr(x->rm, sz, W0); alu_emit(0, W0, r, r, 0, 0, sz, live, 1); putr(x->rm, sz, W0); } } else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); alu_emit(0, W0, W0, W0, 0, 0, sz, live, 1); acc(stn(sz), a, W0); } return 1; }
        if (live & FC) return 0; if (o == 2 || o == 3) return 0;
        if (o < 2) { if (sz != 4) return 0; int d = x->mod == 3 ? G(x->rm) : W0; if (x->mod != 3) { a = ea_mem(x, 4); acc(&LD32, a, W0); } int r = o == 1 ? c : (32 - c) & 31; e(0x13800000 | d << 16 | r << 10 | d << 5 | d); if (x->mod != 3) acc(&ST32, a, W0); else set_dirty_reg(x->rm); return 1; }
        if (c >= sz * 8) return 0; int d; if (x->mod == 3) d = getr(x->rm, sz, W0); else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); d = W0; }
        if (o == 4 || o == 6) { lsli(d, d, c); if (sz != 4) ubfx(d, d, 0, sz * 8); } else if (o == 5) lsri(d, d, c); else { if (sz != 4) { sbfx(d, d, 0, sz * 8); asri(d, d, c); ubfx(d, d, 0, sz * 8); } else asri(d, d, c); }
        if (live) { if (sz == 4) rrr(ANDS, WZ, d, d); else { lsli(W13, d, sz == 2 ? 16 : 24); rrr(ANDS, WZ, W13, W13); } if (live & FPf) STC(d, lf_res); flags_set(2); }
        if (x->mod == 3) { if (sz != 4) putr(x->rm, sz, d); else set_dirty_reg(x->rm); } else acc(stn(sz), a, d); return 1; }
    case 0xD2: case 0xD3: {
        int o = x->reg; if (live || sz != 4 || o == 2 || o == 3) return 0; int d = x->mod == 3 ? G(x->rm) : W0; if (x->mod != 3) { a = ea_mem(x, 4); acc(&LD32, a, W0); }
        if (o == 0) { rrr(SUB, W1, WZ, G(ECX)); rrr(0x1AC02C00, d, d, W1); } else rrr(o == 1 ? 0x1AC02C00u : o == 5 ? 0x1AC02400u : o == 7 ? 0x1AC02800u : 0x1AC02000u, d, d, G(ECX));
        if (x->mod != 3) acc(&ST32, a, W0); else set_dirty_reg(x->rm); return 1; }
    case 0xC6: case 0xC7: if (x->mod == 3) { if (sz == 4) { movi(G(x->rm), x->imm); set_dirty_reg(x->rm); } else { movi(W0, x->imm); putr(x->rm, sz, W0); } return 1; } a = ea_mem(x, sz); if (!x->imm) acc(stn(sz), a, WZ); else { movi(W0, x->imm); acc(stn(sz), a, W0); } return 1;
    case 0xC9: mov(G(ESP), G(EBP)); pop_reg(G(EBP)); ebp_ok = 0; return 1;
    case 0xC2: case 0xC3: if (live) flags_flush(); pop_reg(W0); if (x->imm) addi(G(ESP), G(ESP), (s32)x->imm); emit_indirect(); return 1;
    case 0xE8: if (live) flags_flush(); movi(W0, nip); push_reg(W0); emit_exit(x->target, 0); return 1;
    case 0xE9: case 0xEB: if (scan_live(x->target)) flags_flush(); emit_exit(x->target, (int)x->eip); return 1;
    case 0xF6: case 0xF7: {
        int o = x->reg;
        if (o < 2) { if (!live) return 1; int r; if (x->mod == 3) r = getr(x->rm, sz, W0); else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); r = W0; } alu_emit(4, W13, r, 0, 1, x->imm, sz, live, 0); return 1; }
        if (o == 2) { if (x->mod == 3) { if (sz == 4) { rrr(0x2A2003E0, G(x->rm), 0, G(x->rm)); set_dirty_reg(x->rm); } else { int r = getr(x->rm, sz, W0); rrr(0x2A2003E0, W0, 0, r); putr(x->rm, sz, W0); } } else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); rrr(0x2A2003E0, W0, 0, W0); acc(stn(sz), a, W0); } return 1; }
        if (sz != 4) return 0;
        if (o == 3) { if (live & FPf) return 0; int d = x->mod == 3 ? G(x->rm) : W0; if (x->mod != 3) { a = ea_mem(x, 4); acc(&LD32, a, W0); } rrr(live ? SUBS : SUB, d, WZ, d); if (live) flags_set(1); if (x->mod != 3) acc(&ST32, a, W0); else set_dirty_reg(x->rm); return 1; }
        if (live) return 0; int s; if (x->mod == 3) s = G(x->rm); else { a = ea_mem(x, 4); acc(&LD32, a, W0); s = W0; }
        if (o == 4 || o == 5) { rrr(o == 4 ? 0x9BA07C00u : 0x9B207C00u, W1, G(EAX), s); mov(G(EAX), W1); e(0xD360FC00 | W1 << 5 | G(EDX)); return 1; } /* umull/smull; lsr x,#32 */
        /* div / idiv: 64/32 */
        mov(W1, s); e(0x2A0003E0 | G(EAX) << 16 | W2); e(0xB3607C00 | G(EDX) << 5 | W2); /* x2 = eax ; bfi x2, edx, #32, #32 */
        if (o == 7) { e(0x93407C00 | W1 << 5 | W1); rrr(0x9AC00C00, W3, W2, W1); } else rrr(0x9AC00800, W3, W2, W1);
        e(0x9B008000 | W1 << 16 | W2 << 10 | W3 << 5 | W4); mov(G(EAX), W3); mov(G(EDX), W4); return 1; }
    case 0xFE: { if (x->reg > 1 || (live & FC)) return 0; int o = x->reg ? 5 : 0; if (x->mod == 3) { int r = getr(x->rm, 1, W0); alu_emit(o, W0, r, 0, 1, 1, 1, live, 1); if (!(live & (FC | FZ))) ubfx(W0, W0, 0, 8); putr(x->rm, 1, W0); } else { a = ea_mem(x, 1); acc(&LD8, a, W0); alu_emit(o, W0, W0, 0, 1, 1, 1, live, 1); acc(&ST8, a, W0); } return 1; }
    case 0xFF:
        switch (x->reg) {
        case 0: case 1: { if (live & FC) return 0; int o = x->reg ? 5 : 0; if (x->mod == 3) { if (sz != 4) return 0; alu_emit(o, G(x->rm), G(x->rm), 0, 1, 1, 4, live, 1); set_dirty_reg(x->rm); } else { a = ea_mem(x, sz); acc(ldn(sz), a, W0); alu_emit(o, W0, W0, 0, 1, 1, sz, live, 1); acc(stn(sz), a, W0); } return 1; }
        case 2: if (x->mod == 3) mov(W0, G(x->rm)); else { a = ea_mem(x, 4); acc(&LD32, a, W0); } movi(W1, nip); push_reg(W1); emit_indirect(); return 1;
        case 4: if (live) flags_flush(); if (x->mod == 3) mov(W0, G(x->rm)); else { a = ea_mem(x, 4); acc(&LD32, a, W0); } emit_indirect(); return 1;
        case 6: if (x->opsz16) return 0; if (x->mod == 3) { mov(W0, G(x->rm)); } else { a = ea_mem(x, 4); acc(&LD32, a, W0); } push_reg(W0); return 1;
        }
        return 0;
    case 0xF1: { movi(W0, nip); STC(W0, eip); movi(W2, (u32)top); STC(W2, ftop); spill(); movi(W0, x->imm); movx(W9, (u64)(uintptr_t)hle_dispatch); e(0xD63F0000 | W9 << 5); reload(); LDC(W9, stop); u32 *s = cbnz(W9); LDC(W0, eip); emit_indirect(); here(s); b_to(L_exit_raw); return 1; }
    }
    return 0;
}

static Blk *find(u32 eip, u32 tp) { for (Blk *b = bt[(eip ^ tp) & 0xffff]; b; b = b->next) if (b->eip == eip && b->top == tp) return b; return NULL; }

#ifdef JIT_VERIFY
static void vt_clear(void);
#else
#define vt_clear() ((void)0)
#endif
void jit_flush(void) { if (!cc_base) return; vt_clear(); cc = cc_start; memset(bt, 0, sizeof bt); memset(jc, 0, 65536 * sizeof(JC)); nblk = 0; C.jit_link = 0; }

static Blk *translate(u32 eip, u32 tp) {
    if (cc_end - cc < 40000 || nblk >= capblk) { emu_log("jit: cache flush (%d blocks)", nblk); jit_flush(); }
    Blk *b = &bpool[nblk++]; b->eip = eip; b->top = tp; b->host = cc;
    /* collect a trace: straight code, through not-taken branches and forward jumps */
    nins = 0; nstub = 0; u32 p = eip; int jumps = 0; u32 endpc = 0; int tail = 0;
    while (nins < 120) {
        I *x = &ins[nins]; if (!decode(p, x)) { cpu_halt("jump to bad address %08x", p); nblk--; return NULL; }
        nins++; p = x->eip + x->len;
        if (x->kind == K_JMP && jumps < 4 && nins < 100) { int seen = 0; for (int i = 0; i < nins; i++) if (ins[i].eip == x->target) seen = 1; if (!seen && x->target > x->eip) { x->kind = K_NONE; x->end = 2; jumps++; p = x->target; continue; } }
        if (x->end) { tail = 1; break; }
        if (x->op >= 0xD8 && x->op < 0xE0 && !x->two) { /* ops we only interpret may change the x87 top: end the block there */ }
    }
    endpc = p;
    int live = tail ? 0 : scan_live(endpc);
    for (int i = nins - 1; i >= 0; i--) {
        I *x = &ins[i];
        if (x->kind == K_JCC) { int t = scan_live(x->target); x->live = (u8)live; live |= t; x->live |= t; live |= x->reads; continue; }
        if (x->end == 1) live = x->kind == K_JMP || x->kind == K_CALL ? scan_live(x->target) : x->kind == K_RET || x->kind == K_JIND ? FC | FZ : (x->kind == K_OTHER && x->op != 0xF1) ? 7 : 0;
        x->live = (u8)live; live = (live & ~x->writes) | x->reads;
    }
    top = (int)tp; fl_state = 0; fl_dirty = 0; fl_pol = 1; ebp_ok = 0; int closed = 0, ci = 0;
    for (int i = 0; i < nins && !closed; i++) {
        I *x = &ins[i]; ci = i + 1; if (x->end == 2) continue;
        u32 *save = cc; int sst = fl_state, spol = fl_pol, sd = fl_dirty, stop_ = top, seb = ebp_ok, sns = nstub;
        if (one(x, i)) { ops_native++; if (x->end) closed = 1; continue; }
        cc = save; fl_state = sst; fl_pol = spol; fl_dirty = sd; top = stop_; ebp_ok = seb; nstub = sns;
        fallback(x);
        int fp = !x->two && x->op >= 0xD8 && x->op < 0xE0 && x87_topchange(x);
        if (x->end || fp || (!x->two && x->op == 0xF1)) { b_to(L_exit_raw); closed = 1; }
    }
    ncomp = ci; if (!closed) { if (scan_live(endpc)) flags_flush(); emit_exit(endpc, 0); }
    for (int i = 0; i < nstub; i++) { Stub *s = &stubs[i]; here(s->from); top = s->top; if (s->flush) { fl_state = 1; fl_dirty = 1; fl_pol = s->pol; flags_flush(); } emit_exit(s->target, s->isb); }
    b->end = cc; b->next = bt[(eip ^ tp) & 0xffff]; bt[(eip ^ tp) & 0xffff] = b;
    jit_clear_cache((char *)b->host, (char *)cc);
    return b;
}

static sigjmp_buf fault_jmp; static volatile int in_jit; static struct sigaction old_segv, old_bus;
#ifdef __APPLE__
#define UC_PC(uc) ((uc)->uc_mcontext->__ss.__pc)
#define UC_REG(uc, n) ((uc)->uc_mcontext->__ss.__x[n])
#define UC_LR(uc) ((uc)->uc_mcontext->__ss.__lr)
#else
#define UC_PC(uc) ((uc)->uc_mcontext.pc)
#define UC_REG(uc, n) ((uc)->uc_mcontext.regs[n])
#define UC_LR(uc) ((uc)->uc_mcontext.regs[30])
#endif
static void on_segv(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_; u64 pc = UC_PC(uc), fa = (u64)si->si_addr;
    if (in_jit && fa >= (u64)M && fa < (u64)M + 0x100010000ull) {
        u32 *h = (u32 *)pc; for (int i = 0; i < 8; i++) C.r[i] = (u32)UC_REG(uc, 19 + i);
        if (h >= cc_base && h < cc_end) for (int i = 0; i < nblk; i++) if (h >= bpool[i].host && h < bpool[i].end) { C.eip = bpool[i].eip; break; }
        cpu_halt("memory fault at %08x in block", (u32)(fa - (u64)M)); siglongjmp(fault_jmp, 1);
    }
    struct sigaction *o = sig == SIGSEGV ? &old_segv : &old_bus; sigaction(sig, o, NULL);
}

#ifdef JIT_VERIFY
/* run every translated block twice - interpreter with a write journal, then the JIT - and compare */
int jr_on; static struct { u32 a, n, off; } jr[200000]; static u8 jrb[1 << 24]; static int jrn; static u32 jro;
void jr_note(u32 a, u32 n) { if (jrn >= 200000 || jro + n > sizeof jrb) { jr_on = 2; return; } jr[jrn].a = a; jr[jrn].n = n; jr[jrn].off = jro; memcpy(jrb + jro, M + a, n); jro += n; jrn++; }
typedef struct { u16 n, rep; u32 *pc; } VT; static VT *vt_; static int vbad; static u64 vcount;
static void verify_run(Blk *b) {
    VT *v = &vt_[b - bpool]; CPU c0 = C, c1; static u8 *nb; if (!nb) nb = malloc(1 << 24);
    if (M[b->eip] == 0xF1) { jit_enter(b->host); return; }
    jrn = 0; jro = 0; jr_on = 1; int k = 0;
    for (; k < v->n; k++) { interp_one(); if (cpu_halted || cpu_stop) break; if (k + 1 < v->n && C.eip != v->pc[k + 1]) { k++; break; } }
    int over = jr_on == 2; jr_on = 0; flags_sync(); c1 = C;
    if (cpu_halted || k < v->n && cpu_stop) return; if (over) return;                    /* journal too small: keep the interpreter result */
    u32 no = 0; for (int i = 0; i < jrn; i++) { memcpy(nb + no, M + jr[i].a, jr[i].n); no += jr[i].n; }
    for (int i = jrn - 1; i >= 0; i--) memcpy(M + jr[i].a, jrb + jr[i].off, jr[i].n);
    C = c0; jit_enter(b->host); flags_sync(); C.jit_link = 0; vcount++;
    I lx; decode(v->pc[k > 0 ? k - 1 : 0], &lx); int lv = lx.kind == K_RET || lx.kind == K_JIND ? FC | FZ : lx.kind == K_CIND || lx.kind == K_OTHER ? 0 : scan_live(C.eip), fm = (lv & FC ? F_CF : 0) | (lv & FZ ? F_ZF | F_SF | F_OF : 0) | (lv & FPf ? F_PF : 0), bad = 0; no = 0;
    if (memcmp(C.r, c1.r, 32) || C.eip != c1.eip || (C.ftop & 7) != (c1.ftop & 7) || memcmp(C.mm, c1.mm, 64) || ((C.flags ^ c1.flags) & fm) || C.fsw != c1.fsw || C.fcw != c1.fcw) bad = 1;
    for (int i = 0; i < 8; i++) if (memcmp(&C.st[i], &c1.st[i], 8) && !(isnan(C.st[i]) && isnan(c1.st[i]))) bad |= 2;
    for (int i = 0; i < jrn; i++) { if (memcmp(nb + no, M + jr[i].a, jr[i].n)) bad |= 4; no += jr[i].n; }
    if (bad && vbad < 40 && !v->rep) { v->rep = 1;
        vbad++; emu_log("VERIFY %d: block %s (%d of %d insns) -> jit %s interp %s", bad, mod_describe(b->eip), k, v->n, mod_describe(C.eip), mod_describe(c1.eip));
        for (int i = 0; i < 8; i++) if (C.r[i] != c1.r[i]) emu_log("   r%d start %08x interp %08x jit %08x", i, c0.r[i], c1.r[i], C.r[i]);
        for (int i = 0; i < 8; i++) if (memcmp(&C.st[i], &c1.st[i], 8)) emu_log("   st[%d] (top %d) start %g interp %.17g jit %.17g", i, c0.ftop, c0.st[i], c1.st[i], C.st[i]);
        for (int i = 0; i < 8; i++) if (C.mm[i] != c1.mm[i]) emu_log("   mm%d interp %llx jit %llx", i, (unsigned long long)c1.mm[i], (unsigned long long)C.mm[i]);
        if ((C.flags ^ c1.flags) & fm) emu_log("   flags interp %x jit %x live %x (start %x)", c1.flags, C.flags, fm, c0.flags); if (C.fsw != c1.fsw) emu_log("   fsw %x %x", c1.fsw, C.fsw);
        no = 0; for (int i = 0, q = 0; i < jrn && q < 4; i++) { if (memcmp(nb + no, M + jr[i].a, jr[i].n)) { u32 x = 0, y = 0; memcpy(&x, nb + no, jr[i].n > 4 ? 4 : jr[i].n); memcpy(&y, M + jr[i].a, jr[i].n > 4 ? 4 : jr[i].n); emu_log("   mem %08x/%u interp %08x jit %08x", jr[i].a, jr[i].n, x, y); q++; } no += jr[i].n; }
        char t[1500]; int n = 0; for (int i = 0; i < v->n && i < k + 1 && n < 1300; i++) { I x; decode(v->pc[i], &x); n += snprintf(t + n, sizeof t - n, "%x:", v->pc[i]); for (int q = 0; q < x.len; q++) n += snprintf(t + n, sizeof t - n, "%02x", M[v->pc[i] + q]); n += snprintf(t + n, sizeof t - n, " "); } emu_log("   code %s", t);
    }
    if (bad) { no = 0; for (int i = 0; i < jrn; i++) { memcpy(M + jr[i].a, nb + no, jr[i].n); no += jr[i].n; } c1.jit_link = 0; C = c1; }   /* continue with the reference result */
}
#endif
void jit_exec(void) {
    sigjmp_buf sv; memcpy(&sv, &fault_jmp, sizeof sv);
    if (sigsetjmp(fault_jmp, 1)) { memcpy(&fault_jmp, &sv, sizeof sv); in_jit--; return; }
    in_jit++;
    while (!cpu_stop && !cpu_halted) {
        u32 eip = C.eip, tp = C.ftop & 7; Blk *b = find(eip, tp); u32 link = C.jit_link;
        if (!b) { int n0 = nblk; b = translate(eip, tp); if (!b) break; if (nblk <= n0) link = 0; }
        C.jit_link = 0;
        if (link) { u32 *p = cc_base + link - 1; *p = 0x14000000 | ((u32)(b->host - p) & 0x3ffffff); jit_clear_cache((char *)p, (char *)(p + 1)); }
#ifdef JIT_VERIFY
        if (!vt_) vt_ = calloc(capblk, sizeof(VT)); if (!vt_[b - bpool].pc) { VT *v = &vt_[b - bpool]; v->n = 0; v->pc = malloc(nins * 4); for (int i = 0; i < ncomp; i++) v->pc[v->n++] = ins[i].eip; }
        verify_run(b); continue;
#endif
        JC *j = &jc[eip & 0xffff]; j->key = (u64)eip | (u64)(tp + 1) << 32; j->host = b->host;
        jit_enter(b->host);
    }
    in_jit--; memcpy(&fault_jmp, &sv, sizeof sv);
}

#ifdef JIT_VERIFY
static void vt_clear(void) { if (vt_) { for (int i = 0; i < nblk; i++) free(vt_[i].pc); memset(vt_, 0, capblk * sizeof(VT)); } }
#endif
static void build_stubs(void) {
    jit_enter = (void (*)(void *))cc;
    e(0xA9BA7BFD); /* stp x29,x30,[sp,#-96]! */ e(0xA90153F3); e(0xA9025BF5); e(0xA90363F7); e(0xA9046BF9); e(0xA90573FB);
    e(0x6DBC27E8); /* stp d8,d9,[sp,#-64]! */ e(0x6D012FEA); e(0x6D0237EC); e(0x6D033FEE);
    e(0xAA0003E0 | 0 << 16 | 11); /* mov x11,x0 */ movx(XM, (u64)(uintptr_t)M); movx(XC, (u64)(uintptr_t)&C); reload(); e(0xD61F0000 | 11 << 5);
    L_exit_link = cc; STC(W1, jit_link);
    L_exit_nolink = cc; STC(W0, eip); STC(W2, ftop);
    L_exit_raw = cc; spill();
    e(0x6D412FEA); e(0x6D4237EC); e(0x6D433FEE); e(0x6CC427E8); e(0xA94153F3); e(0xA9425BF5); e(0xA94363F7); e(0xA9446BF9); e(0xA94573FB); e(0xA8C67BFD); e(0xD65F03C0);
    /* call interpreter for the instruction at w0, w2 = top */
    L_interp = cc; e(0xF81F0FFE); /* str x30,[sp,#-16]! */ STC(W0, eip); STC(W2, ftop); spill(); movx(W9, (u64)(uintptr_t)interp_one); e(0xD63F0000 | W9 << 5); reload(); e(0xF84107FE); e(0xD65F03C0);
    /* memory flags -> NZCV (sub polarity) ; clobbers w9-w12 */
    L_loadflags = cc; LDC(W9, lf_type); u32 *canon = cbz(W9); LDC(W10, lf_nzcv); e(0x53000000 | 1 << 16 | 1 << 10 | W9 << 5 | W9); /* ubfx w9,w9,#1,#1 (add polarity) */
    rrrs(EOR, W10, W10, W9, 0, 29); e(0xD51B4200 | W10); e(0xD65F03C0);
    here(canon); LDC(W10, flags); ubfx(W11, W10, 7, 1); lsli(W9, W11, 31); ubfx(W11, W10, 6, 1); rrrs(ORR, W9, W9, W11, 0, 30); ubfx(W11, W10, 0, 1); movi(W12, 1); rrr(EOR, W11, W11, W12); rrrs(ORR, W9, W9, W11, 0, 29); ubfx(W11, W10, 11, 1); rrrs(ORR, W9, W9, W11, 0, 28); e(0xD51B4200 | W9); e(0xD65F03C0);
    /* parity flag -> w9 (no NZCV change) */
    L_getpf = cc; LDC(W9, lf_type); canon = cbz(W9); LDC(W9, lf_res); e(0x53000000 | 0 << 16 | 7 << 10 | W9 << 5 | W9); rrrs(EOR, W9, W9, W9, 1, 4); rrrs(EOR, W9, W9, W9, 1, 2); rrrs(EOR, W9, W9, W9, 1, 1); rrr(0x2A2003E0, W9, 0, W9); ubfx(W9, W9, 0, 1); e(0xD65F03C0);
    here(canon); LDC(W9, flags); ubfx(W9, W9, 2, 1); e(0xD65F03C0);
    /* round d0 according to the x87 control word; clobbers w9 */
    L_round = cc; LDCH(W9, fcw); ubfx(W9, W9, 10, 2); u32 *n = cbz(W9); e(0x51000400 | W9 << 5 | W9); u32 *f = cbz(W9); e(0x51000400 | W9 << 5 | W9); u32 *c = cbz(W9); e(0x1E65C000); e(0xD65F03C0); here(n); e(0x1E644000); e(0xD65F03C0); here(f); e(0x1E654000); e(0xD65F03C0); here(c); e(0x1E64C000); e(0xD65F03C0);
}
int jit_init(void) {
    if (!cc_base) {
        cc_base = mmap(NULL, CACHE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (cc_base == MAP_FAILED) { cc_base = NULL; emu_log("jit: no executable memory"); return 0; }
        cc_end = cc_base + CACHE_SIZE / 4; jc = calloc(65536, sizeof(JC)); capblk = 200000; bpool = malloc(capblk * sizeof(Blk));
        struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_segv; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER; sigaction(SIGSEGV, &sa, &old_segv); sigaction(SIGBUS, &sa, &old_bus);
        cc = cc_base; build_stubs(); cc_start = cc; jit_clear_cache((char *)cc_base, (char *)cc);
    }
    jit_flush(); C.jit_jc = jc; return 1;
}
#include <sys/time.h>
#include <ucontext.h>
static u64 prof[100000]; static volatile int nprof;
static void on_prof(int s, siginfo_t *i, void *u) { (void)s; (void)i; ucontext_t *uc = u; if (nprof < 100000) { u64 pc = UC_PC(uc); if ((u32 *)pc >= cc_base && (u32 *)pc < cc_end) prof[nprof++] = pc; else prof[nprof++] = UC_LR(uc) ^ (1ull << 63); } }
void jit_prof_start(void) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_prof; sa.sa_flags = SA_SIGINFO | SA_RESTART; sigaction(SIGPROF, &sa, NULL); struct itimerval it = { { 0, 1000 }, { 0, 1000 } }; setitimer(ITIMER_PROF, &it, NULL); nprof = 0; }
static int cmpb(const void *a, const void *b) { const u32 *x = a, *y = b; return x[1] < y[1] ? 1 : x[1] > y[1] ? -1 : 0; }
void jit_prof_report(void) {
    struct itimerval it = { { 0, 0 }, { 0, 0 } }; setitimer(ITIMER_PROF, &it, NULL);
    u32 (*h)[2] = calloc(nblk + 1, 8); int out = 0; for (int i = 0; i < nblk; i++) h[i][0] = (u32)i;
    for (int k = 0; k < nprof; k++) { if (prof[k] >> 63) { out++; continue; } int lo = 0, hi = nblk - 1; while (lo < hi) { int m = (lo + hi + 1) / 2; if ((u64)bpool[m].host <= prof[k]) lo = m; else hi = m - 1; } h[lo][1]++; }
    qsort(h, nblk, 8, cmpb); emu_log("profile: %d samples, %d in C code", nprof, out); for (int i = 0; i < 40 && h[i][1]; i++) emu_log("  %5.1f%%  %s", h[i][1] * 100.0 / nprof, mod_describe(bpool[h[i][0]].eip)); free(h); }
void jit_report(void) {
    emu_log("jit: %d blocks, %u KB, translated native %d fallback %d", nblk, (u32)((cc - cc_base) * 4 / 1024), ops_native, ops_fallback);
    for (int k = 0; k < 25; k++) { int best = -1; for (int i = 0; i < 1024; i++) if (fb_hist[i] && (best < 0 || fb_hist[i] > fb_hist[best])) best = i; if (best < 0) break; emu_log("  fallback %s%02x: %u sites", best >= 512 ? "x87 " : best >= 256 ? "0F " : "", best & 255, fb_hist[best]); fb_hist[best] = 0; }
}

/* ---------- self test: random instructions, JIT versus interpreter ---------- */
static u32 rs = 12345; static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int noof; static int rcond(void) { static const u8 c[] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 }; return noof ? c[rnd() % 10] : (int)(rnd() & 15); }
static int gen(u8 *o) {        /* one random instruction touching only registers or [ebx+disp] / [ebp+disp] / [ebx+esi*s+disp] */
    static const u8 alu_[] = { 0x00, 0x01, 0x02, 0x03 }; int n = 0, k = rnd() % 34; int w = rnd() & 1;
    #define MRM(rg) do { int r_ = (rg); int m_ = rnd() % 5; if (m_ == 0) { o[n++] = (u8)(0x40 | r_ << 3 | 3); o[n++] = (u8)(rnd() & 0x7c); } else if (m_ == 1) { o[n++] = (u8)(0x45 | r_ << 3); o[n++] = (u8)(rnd() & 0xfc); } else if (m_ == 2) { o[n++] = (u8)(0x80 | r_ << 3 | 3); u32 d_ = (rnd() & 0xfff) - 0x400; memcpy(o + n, &d_, 4); n += 4; } else { int q_ = rnd() & 7; if (q_ == 3 || q_ == 4 || q_ == 5) q_ = rnd() & 1 ? 0 : 1; o[n++] = (u8)(0xC0 | r_ << 3 | q_); } } while (0)
    int rg = (int)(rnd() % 8); if (rg == 3 || rg == 4 || rg == 5) rg = rnd() & 1 ? 2 : 6; int rg8 = (int)(rnd() % 8); if (rg8 == 3 || rg8 == 7) rg8 = 1;
    int r = w ? rg : rg8; int p16 = w && !(rnd() % 5);
    #define R8FIX() do { } while (0)
    switch (k) {
    case 0: case 1: case 2: case 3: case 4: case 5: if (p16) o[n++] = 0x66; o[n++] = (u8)((rnd() % 8) << 3 | (alu_[rnd() & 1 ? 2 : 0] & 2) | w); { int m0 = n; MRM(r); if (!w && (o[m0] >> 6) == 3) { int q = o[m0] & 7; if (q == 7 || q == 3) o[m0] &= ~7; } } break;
    case 6: case 7: if (p16) o[n++] = 0x66; o[n++] = w ? 0x83 : 0x80; { int m0 = n; MRM((int)(rnd() & 7)); if (!w && (o[m0] >> 6) == 3) { int q = o[m0] & 7; if (q == 7 || q == 3) o[m0] &= ~7; } } o[n++] = (u8)rnd(); break;
    case 8: o[n++] = 0x81; MRM((int)(rnd() & 7)); { u32 v = rnd(); memcpy(o + n, &v, 4); n += 4; } break;
    case 9: o[n++] = (u8)(0x40 | (rnd() & 8) | rg); break;
    case 10: o[n++] = 0x85; MRM(rg); break;
    case 11: o[n++] = 0x8B; MRM(rg); break; case 12: o[n++] = 0x89; MRM(rg); break;
    case 13: o[n++] = 0x8A; { int m0 = n; MRM(rg8); if ((o[m0] >> 6) == 3) { int q = o[m0] & 7; if (q == 7 || q == 3) o[m0] &= ~7; } } break;
    case 14: o[n++] = 0x0F; o[n++] = (u8)(0xB6 | (rnd() & 1) | (rnd() & 8)); MRM(rg); break;
    case 15: case 16: noof = 1; if (p16) o[n++] = 0x66; o[n++] = w ? 0xC1 : 0xC0; { static const u8 so[] = { 0, 1, 2, 3, 4, 5, 7 }; int m0 = n; MRM(so[rnd() % 7]); if (!w && (o[m0] >> 6) == 3) { int q = o[m0] & 7; if (q == 7 || q == 3) o[m0] &= ~7; } } o[n++] = (u8)(rnd() & (w ? 31 : 7)); break;
    case 17: noof = 1; o[n++] = 0xD3; { static const u8 so[] = { 0, 1, 4, 5, 7 }; MRM(so[rnd() % 5]); } break;
    case 18: o[n++] = 0x0F; o[n++] = 0xAF; MRM(rg); o[n++] = 0x85; o[n++] = 0xC0; break; case 19: o[n++] = 0x6B; MRM(rg); o[n++] = (u8)rnd(); o[n++] = 0x85; o[n++] = 0xC9; break;
    case 20: o[n++] = 0xF7; { static const u8 so[] = { 0, 2, 3, 4, 5 }; int q = so[rnd() % 5]; MRM(q); if (!q) { u32 v = rnd(); memcpy(o + n, &v, 4); n += 4; } if (q > 3) { o[n++] = 0x85; o[n++] = 0xD2; } } break;
    case 21: o[n++] = 0xF6; { static const u8 so[] = { 0, 2, 3 }; int q = so[rnd() % 3]; int m0 = n; MRM(q); if ((o[m0] >> 6) == 3) { int z = o[m0] & 7; if (z == 7 || z == 3) o[m0] &= ~7; } if (!q) o[n++] = (u8)rnd(); } break;
    case 22: o[n++] = 0x0F; o[n++] = (u8)(0x90 | rcond()); { int m0 = n; MRM(0); if ((o[m0] >> 6) == 3) { int z = o[m0] & 7; if (z == 7 || z == 3) o[m0] &= ~7; } } break;
    case 23: o[n++] = 0x0F; o[n++] = (u8)(0x40 | rcond()); MRM(rg); break;
    case 24: o[n++] = 0x8D; if (rnd() & 1) { static const u8 ix[] = { 0, 1, 2, 6, 7 }; o[n++] = (u8)(0x04 | rg << 3); o[n++] = (u8)((rnd() & 3) << 6 | ix[rnd() % 5] << 3 | (rnd() & 1 ? 5 : 5)); u32 v = rnd(); memcpy(o + n, &v, 4); n += 4; } else if (rnd() & 1) { static const u8 ix[] = { 0, 1, 2, 6, 7 }; o[n++] = (u8)(0x84 | rg << 3); o[n++] = (u8)((rnd() & 3) << 6 | ix[rnd() % 5] << 3 | (rnd() & 7)); u32 v = rnd(); memcpy(o + n, &v, 4); n += 4; } else { int m0 = n; do { n = m0; MRM(rg); } while ((o[m0] >> 6) == 3); } break;
    case 25: o[n++] = 0x99; break; case 26: o[n++] = (u8)(0x50 | rg); o[n++] = (u8)(0x58 | (rg == 6 ? 2 : 6)); break;
    case 27: case 28: case 29: { static const u8 mo[] = { 0x60,0x61,0x62,0x68,0x69,0x6A,0x64,0x65,0x66,0x74,0x75,0x76,0xD5,0xE5,0xF5,0xD8,0xD9,0xDC,0xDD,0xE8,0xE9,0xEC,0xED,0xDB,0xDF,0xEB,0xEF,0xF8,0xF9,0xFA,0xFC,0xFD,0xFE,0x6F,0x7F,0x6E,0x7E }; o[n++] = 0x0F; o[n++] = mo[rnd() % sizeof mo]; MRM((int)(rnd() & 7)); break; }
    case 30: { int es = (int)(rnd() % 3); static const u8 so[] = { 2, 4, 6 }; int q = so[rnd() % 3]; if (es == 2 && q == 4) q = 2; o[n++] = 0x0F; o[n++] = (u8)(0x71 + es); o[n++] = (u8)(0xC0 | q << 3 | (rnd() & 7)); o[n++] = (u8)(rnd() % (es == 0 ? 18 : es == 1 ? 34 : 66)); break; }
    case 31: { /* balanced x87 sequence on doubles at ebx+x */ static const u8 ops[] = { 0xC0, 0xC8, 0xE0, 0xE8, 0xF0, 0xF8 }; o[n++] = 0xDB; o[n++] = 0x43; o[n++] = (u8)(rnd() & 0x7c); o[n++] = 0xDB; o[n++] = 0x43; o[n++] = (u8)(rnd() & 0x7c); o[n++] = rnd() & 1 ? 0xD8 : 0xDC; o[n++] = (u8)(ops[rnd() % 6] | 1); if (rnd() & 1) { o[n++] = 0xD9; o[n++] = 0xC9; } o[n++] = 0xDE; o[n++] = ops[rnd() % 6] | 1; o[n++] = 0xDD; o[n++] = 0x5B; o[n++] = (u8)(rnd() & 0x78); break; }
    case 32: { o[n++] = 0xDB; o[n++] = 0x43; o[n++] = (u8)(rnd() & 0x7c); o[n++] = 0xDA; o[n++] = 0x5B; o[n++] = (u8)(rnd() & 0x7c); o[n++] = 0xDF; o[n++] = 0xE0; o[n++] = 0xF6; o[n++] = 0xC4; o[n++] = (u8)(1 << (rnd() % 7)); break; }
    case 33: { u8 f = (u8)(rnd() & 0x7c); o[n++] = 0xDB; o[n++] = 0x43; o[n++] = f; o[n++] = 0xD8; o[n++] = 0x4B; o[n++] = (u8)(rnd() & 0x7c); o[n++] = 0xD9; o[n++] = 0x5B; o[n++] = (u8)(rnd() & 0x7c); break; }
    }
    return n;
}
int jit_selftest(int rounds) {
    u32 code = HEAP_LO + 0x100000, data = code + 0x10000; static u8 d0[0x4000], d1[0x4000]; int bad = 0; CPU s0, s1, s2;
    for (int t = 0; t < rounds && bad < 12; t++) {
        u8 *o = M + code; int n = 0, cnt = 2 + rnd() % 10, offs[16]; for (int i = 0; i < cnt; i++) { offs[i] = n; n += gen(o + n); }
        /* finish with setcc of every condition so all flags are checked, then stop */
        offs[cnt] = n; int cc1 = rcond(); noof = 0; o[n++] = 0x0F; o[n++] = (u8)(0x90 | cc1); o[n++] = 0xC0; o[n++] = 0xF1; o[n++] = 0; o[n++] = 0; o[n++] = 0xC3;
        u32 w; memcpy(&w, M + hle_magic_ret, 4); memcpy(o + n - 4, &w, 3);
        for (int i = 0; i < 0x4000; i += 4) { u32 v = rnd() % 5 ? rnd() : rnd() & 0xff; memcpy(d0 + i, &v, 4); }
        memset(&s0, 0, sizeof s0); s0.flags = 0x202 | (rnd() & 0x8d5); s0.fcw = 0x27f; for (int i = 0; i < 8; i++) { s0.r[i] = rnd() & 3 ? rnd() : (rnd() & 0xff) - 8; s0.st[i] = 0; s0.mm[i] = (u64)rnd() << 32 | rnd(); }
        s0.r[EBX] = data + 0x1000; s0.r[EBP] = data + 0x1400; s0.r[ESP] = data + 0x3800; s0.eip = code; s0.fs_base = C.fs_base; s0.jit_jc = jc;
        extern int hle_depth; int hd = hle_depth;
        memcpy(M + data, d0, 0x4000); C = s0; int uj = cpu_use_jit; cpu_use_jit = 0; cpu_exec(); flags_sync(); s1 = C; memcpy(d1, M + data, 0x4000);
        if (cpu_halted) { emu_log("selftest: interp halted %s", cpu_halt_msg); cpu_halted = 0; cpu_use_jit = uj; continue; }
        extern void hle_clear_magic(void); hle_clear_magic();
        memcpy(M + data, d0, 0x4000); C = s0; jit_flush(); cpu_use_jit = 1; cpu_exec(); flags_sync(); s2 = C; cpu_use_jit = uj; hle_clear_magic(); hle_depth = hd;
        int diff = cpu_halted || memcmp(s1.r, s2.r, 32) || memcmp(s1.mm, s2.mm, 64) || memcmp(d1, M + data, 0x4000) || s1.fsw != s2.fsw || s1.ftop != s2.ftop;
        if (diff) {
            bad++; char b[600]; int k = 0; for (int i = 0; i <= cnt; i++) { for (int q = offs[i]; q < (i < cnt ? offs[i + 1] : n); q++) k += snprintf(b + k, sizeof b - k, "%02x", o[q]); k += snprintf(b + k, sizeof b - k, " "); if (k > 500) break; }
            emu_log("selftest MISMATCH #%d: %s halted=%d", t, b, cpu_halted); cpu_halted = 0;
            for (int i = 0; i < 8; i++) if (s1.r[i] != s2.r[i]) emu_log("   r%d interp %08x jit %08x (start %08x)", i, s1.r[i], s2.r[i], s0.r[i]);
            for (int i = 0; i < 8; i++) if (s1.mm[i] != s2.mm[i]) emu_log("   mm%d interp %016llx jit %016llx (start %016llx)", i, (unsigned long long)s1.mm[i], (unsigned long long)s2.mm[i], (unsigned long long)s0.mm[i]);
            for (int i = 0, c = 0; i < 0x4000 && c < 3; i += 4) if (memcmp(d1 + i, M + data + i, 4)) { u32 a, j; memcpy(&a, d1 + i, 4); memcpy(&j, M + data + i, 4); emu_log("   mem+%x interp %08x jit %08x", i, a, j); c++; }
            if (s1.fsw != s2.fsw || s1.ftop != s2.ftop) emu_log("   fsw %04x/%04x top %d/%d", s1.fsw, s2.fsw, s1.ftop, s2.ftop);
        }
    }
    jit_flush(); emu_log("selftest: %d rounds, %d mismatches", rounds, bad); return bad;
}
#else
int jit_init(void) { return 0; }
void jit_flush(void) { }
#ifdef JIT_VERIFY
/* run every translated block twice - interpreter with a write journal, then the JIT - and compare */
int jr_on; static struct { u32 a, n, off; } jr[200000]; static u8 jrb[1 << 24]; static int jrn; static u32 jro;
void jr_note(u32 a, u32 n) { if (jrn >= 200000 || jro + n > sizeof jrb) { jr_on = 2; return; } jr[jrn].a = a; jr[jrn].n = n; jr[jrn].off = jro; memcpy(jrb + jro, M + a, n); jro += n; jrn++; }
typedef struct { u16 n, rep; u32 *pc; } VT; static VT *vt_; static int vbad; static u64 vcount;
static void verify_run(Blk *b) {
    VT *v = &vt_[b - bpool]; CPU c0 = C, c1; static u8 *nb; if (!nb) nb = malloc(1 << 24);
    if (M[b->eip] == 0xF1) { jit_enter(b->host); return; }
    jrn = 0; jro = 0; jr_on = 1; int k = 0;
    for (; k < v->n; k++) { interp_one(); if (cpu_halted || cpu_stop) break; if (k + 1 < v->n && C.eip != v->pc[k + 1]) { k++; break; } }
    int over = jr_on == 2; jr_on = 0; flags_sync(); c1 = C;
    if (cpu_halted || k < v->n && cpu_stop) return; if (over) return;                    /* journal too small: keep the interpreter result */
    u32 no = 0; for (int i = 0; i < jrn; i++) { memcpy(nb + no, M + jr[i].a, jr[i].n); no += jr[i].n; }
    for (int i = jrn - 1; i >= 0; i--) memcpy(M + jr[i].a, jrb + jr[i].off, jr[i].n);
    C = c0; jit_enter(b->host); flags_sync(); C.jit_link = 0; vcount++;
    I lx; decode(v->pc[k > 0 ? k - 1 : 0], &lx); int lv = lx.kind == K_RET || lx.kind == K_JIND ? FC | FZ : lx.kind == K_CIND || lx.kind == K_OTHER ? 0 : scan_live(C.eip), fm = (lv & FC ? F_CF : 0) | (lv & FZ ? F_ZF | F_SF | F_OF : 0) | (lv & FPf ? F_PF : 0), bad = 0; no = 0;
    if (memcmp(C.r, c1.r, 32) || C.eip != c1.eip || (C.ftop & 7) != (c1.ftop & 7) || memcmp(C.mm, c1.mm, 64) || ((C.flags ^ c1.flags) & fm) || C.fsw != c1.fsw || C.fcw != c1.fcw) bad = 1;
    for (int i = 0; i < 8; i++) if (memcmp(&C.st[i], &c1.st[i], 8) && !(isnan(C.st[i]) && isnan(c1.st[i]))) bad |= 2;
    for (int i = 0; i < jrn; i++) { if (memcmp(nb + no, M + jr[i].a, jr[i].n)) bad |= 4; no += jr[i].n; }
    if (bad && vbad < 40 && !v->rep) { v->rep = 1;
        vbad++; emu_log("VERIFY %d: block %s (%d of %d insns) -> jit %s interp %s", bad, mod_describe(b->eip), k, v->n, mod_describe(C.eip), mod_describe(c1.eip));
        for (int i = 0; i < 8; i++) if (C.r[i] != c1.r[i]) emu_log("   r%d start %08x interp %08x jit %08x", i, c0.r[i], c1.r[i], C.r[i]);
        for (int i = 0; i < 8; i++) if (memcmp(&C.st[i], &c1.st[i], 8)) emu_log("   st[%d] (top %d) start %g interp %.17g jit %.17g", i, c0.ftop, c0.st[i], c1.st[i], C.st[i]);
        for (int i = 0; i < 8; i++) if (C.mm[i] != c1.mm[i]) emu_log("   mm%d interp %llx jit %llx", i, (unsigned long long)c1.mm[i], (unsigned long long)C.mm[i]);
        if ((C.flags ^ c1.flags) & fm) emu_log("   flags interp %x jit %x live %x (start %x)", c1.flags, C.flags, fm, c0.flags); if (C.fsw != c1.fsw) emu_log("   fsw %x %x", c1.fsw, C.fsw);
        no = 0; for (int i = 0, q = 0; i < jrn && q < 4; i++) { if (memcmp(nb + no, M + jr[i].a, jr[i].n)) { u32 x = 0, y = 0; memcpy(&x, nb + no, jr[i].n > 4 ? 4 : jr[i].n); memcpy(&y, M + jr[i].a, jr[i].n > 4 ? 4 : jr[i].n); emu_log("   mem %08x/%u interp %08x jit %08x", jr[i].a, jr[i].n, x, y); q++; } no += jr[i].n; }
        char t[1500]; int n = 0; for (int i = 0; i < v->n && i < k + 1 && n < 1300; i++) { I x; decode(v->pc[i], &x); n += snprintf(t + n, sizeof t - n, "%x:", v->pc[i]); for (int q = 0; q < x.len; q++) n += snprintf(t + n, sizeof t - n, "%02x", M[v->pc[i] + q]); n += snprintf(t + n, sizeof t - n, " "); } emu_log("   code %s", t);
    }
    if (bad) { no = 0; for (int i = 0; i < jrn; i++) { memcpy(M + jr[i].a, nb + no, jr[i].n); no += jr[i].n; } c1.jit_link = 0; C = c1; }   /* continue with the reference result */
}
#endif
void jit_exec(void) { }
void jit_report(void) { }
int jit_selftest(int n) { (void)n; return 0; }
void jit_prof_start(void) { }
void jit_prof_report(void) { }
#endif
