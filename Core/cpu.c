/* x86 interpreter (reference engine; the ARM64 JIT falls back to it for rare instructions) */
#include "emu.h"
#include "x86dec.h"
#include <math.h>
#include <stdlib.h>
#include <stdarg.h>

CPU C;
int cpu_halted;
char cpu_halt_msg[256];
u32 cpu_last_eip;
u64 cpu_icount;
int cpu_use_jit;

static u8 parity_tab[256];
static u32 trace_ring[256]; static u32 trace_pos;

void cpu_halt(const char *fmt, ...) {
    if (cpu_halted) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(cpu_halt_msg, sizeof cpu_halt_msg, fmt, ap);
    va_end(ap);
    cpu_halted = 1; cpu_stop = 1;
    emu_log("CPU HALT: %s (eip=%08x last=%08x %s)", cpu_halt_msg, C.eip, cpu_last_eip, mod_describe(C.eip));
    if (strcmp(cpu_halt_msg, "shutdown") && strcmp(cpu_halt_msg, "game exited")) {
        char buf[2048]; int n = 0;
        for (int i = 0; i < 256; i++) {
            u32 e = trace_ring[(trace_pos + i) & 255];
            if (!e) continue;
            if (i && trace_ring[(trace_pos + i - 1) & 255] + 16 > e && trace_ring[(trace_pos + i - 1) & 255] < e) continue;
            n += snprintf(buf + n, sizeof buf - n, "%08x ", e);
            if (n > 1900) break;
        }
        emu_log("recent eips: %s", buf);
        emu_log("regs eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x", C.r[0], C.r[1], C.r[2], C.r[3], C.r[4], C.r[5], C.r[6], C.r[7]);
        /* frame-pointer backtrace */
        n = 0; u32 bp = C.r[EBP]; buf[0] = 0;
        for (int i = 0; i < 24 && bp > 0x1000 && bp < MEM_SIZE - 8; i++) { u32 ra = rd32(bp + 4); n += snprintf(buf + n, sizeof buf - n, "%s ", mod_describe(ra)); u32 nb = rd32(bp); if (nb <= bp || n > 1900) break; bp = nb; }
        emu_log("backtrace: %s", buf);
        n = 0;
        for (int i = 0; i < 24; i++) n += snprintf(buf + n, sizeof buf - n, "%08x ", gok(C.r[ESP] + 4 * i, 4) ? rd32(C.r[ESP] + 4 * i) : 0);
        emu_log("stack: %s", buf);
    }
}

void mem_fault(u32 addr, int write) {
    if (!cpu_halted) cpu_halt("memory fault %s %08x at %08x", write ? "write" : "read", addr, C.eip);
}

void cpu_init(void) {
    ir_flush();
    for (int i = 0; i < 256; i++) { int p = 0; for (int b = 0; b < 8; b++) p ^= (i >> b) & 1; parity_tab[i] = p ? 0 : F_PF; }
    memset(&C, 0, sizeof C);
    C.flags = 0x202;
    C.fcw = 0x27f;
}

/* JIT leaves flags as raw ARM NZCV + result byte; turn them into x86 EFLAGS */
void flags_sync(void) {
    if (!C.lf_type) return;
    u32 nz = C.lf_nzcv, f = C.flags & ~(F_CF | F_OF | F_SF | F_ZF | F_PF | F_AF);
    if (nz & 0x80000000u) f |= F_SF;
    if (nz & 0x40000000u) f |= F_ZF;
    if (nz & 0x10000000u) f |= F_OF;
    int c = (nz >> 29) & 1;
    if (C.lf_type == 1) c = !c;
    if (c) f |= F_CF;
    f |= parity_tab[C.lf_res & 0xff];
    C.flags = f; C.lf_type = 0;
}
/* ---------------- decode state ---------------- */
static u32 seg_base;   /* FS override */
static int opsz16;     /* 0x66 prefix */
static int rep;        /* 0, 0xF2, 0xF3 */
static u32 ea;
static u8 modrm, mod_, reg_, rm_;

#define R C.r
static inline u8 f8(void) { return rd8(C.eip++); }
static inline u16 f16(void) { u16 v = rd16(C.eip); C.eip += 2; return v; }
static inline u32 f32(void) { u32 v = rd32(C.eip); C.eip += 4; return v; }

static inline __attribute__((always_inline)) void decode_modrm(void) {
    modrm = f8(); mod_ = modrm >> 6; reg_ = (modrm >> 3) & 7; rm_ = modrm & 7;
    if (mod_ == 3) return;
    u32 a;
    if (rm_ == 4) {
        u8 sib = f8(); u8 sc = sib >> 6, ix = (sib >> 3) & 7, bs = sib & 7;
        a = (ix == 4) ? 0 : (R[ix] << sc);
        if (bs == 5 && mod_ == 0) a += f32(); else a += R[bs];
    } else if (rm_ == 5 && mod_ == 0) {
        a = f32();
    } else a = R[rm_];
    if (mod_ == 1) a += (u32)(s32)(s8)f8();
    else if (mod_ == 2) a += f32();
    ea = a + seg_base;
}

static inline u8 getr8(int r) { return r < 4 ? (u8)R[r] : (u8)(R[r - 4] >> 8); }
static inline void setr8(int r, u8 v) { if (r < 4) R[r] = (R[r] & ~0xffu) | v; else R[r - 4] = (R[r - 4] & ~0xff00u) | ((u32)v << 8); }
static inline u16 getr16(int r) { return (u16)R[r]; }
static inline void setr16(int r, u16 v) { R[r] = (R[r] & 0xffff0000u) | v; }

static inline u8 rm8(void) { return mod_ == 3 ? getr8(rm_) : rd8(ea); }
static inline u16 rm16(void) { return mod_ == 3 ? getr16(rm_) : rd16(ea); }
static inline u32 rm32(void) { return mod_ == 3 ? R[rm_] : rd32(ea); }
static u32 ir_wlo, ir_whi; static int ir_dirty;   /* IR block self-modify watch */
static inline void wrm8(u8 v) { if (mod_ == 3) setr8(rm_, v); else { wr8(ea, v); if (ea >= ir_wlo && ea < ir_whi) ir_dirty = 1; } }
static inline void wrm16(u16 v) { if (mod_ == 3) setr16(rm_, v); else { wr16(ea, v); if (ea >= ir_wlo && ea < ir_whi) ir_dirty = 1; } }
static inline void wrm32(u32 v) { if (mod_ == 3) R[rm_] = v; else { wr32(ea, v); if (ea >= ir_wlo && ea < ir_whi) ir_dirty = 1; } }
/* operand-size generic (16/32) */
static inline u32 rmv(void) { return opsz16 ? rm16() : rm32(); }
static inline void wrmv(u32 v) { if (opsz16) wrm16((u16)v); else wrm32(v); }
static inline u32 getrv(int r) { return opsz16 ? (R[r] & 0xffff) : R[r]; }
static inline void setrv(int r, u32 v) { if (opsz16) setr16(r, (u16)v); else R[r] = v; }
static inline u32 fimmv(void) { return opsz16 ? f16() : f32(); }
#define VBITS (opsz16 ? 16 : 32)

/* ---------------- flags ---------------- */
static inline __attribute__((always_inline)) u32 maskb(int bits) { return bits == 32 ? 0xffffffffu : ((1u << bits) - 1); }
static inline __attribute__((always_inline)) u32 signb(int bits) { return 1u << (bits - 1); }
static inline __attribute__((always_inline)) void szp(u32 r, int bits) {
    C.flags &= ~(F_SF | F_ZF | F_PF);
    r &= maskb(bits);
    if (!r) C.flags |= F_ZF;
    if (r & signb(bits)) C.flags |= F_SF;
    C.flags |= parity_tab[r & 0xff];
}

static inline __attribute__((always_inline)) u32 alu(int op, u32 a, u32 b, int bits) {
    u32 m = maskb(bits), s = signb(bits), r = 0;
    a &= m; b &= m;
    u32 cin = C.flags & F_CF;
    u32 f = C.flags & ~(F_CF | F_OF | F_AF);
    switch (op) {
    case 0: { u64 t = (u64)a + b; r = (u32)t & m; if (t > m) f |= F_CF; if ((a ^ r) & (b ^ r) & s) f |= F_OF; if ((a ^ b ^ r) & 0x10) f |= F_AF; break; }
    case 1: r = a | b; break;
    case 2: { u64 t = (u64)a + b + cin; r = (u32)t & m; if (t > m) f |= F_CF; if ((a ^ r) & (b ^ r) & s) f |= F_OF; if ((a ^ b ^ r) & 0x10) f |= F_AF; break; }
    case 3: { u64 t = (u64)a - b - cin; r = (u32)t & m; if ((u64)a < (u64)b + cin) f |= F_CF; if ((a ^ b) & (a ^ r) & s) f |= F_OF; if ((a ^ b ^ r) & 0x10) f |= F_AF; break; }
    case 4: r = a & b; break;
    case 5: case 7: r = (a - b) & m; if (a < b) f |= F_CF; if ((a ^ b) & (a ^ r) & s) f |= F_OF; if ((a ^ b ^ r) & 0x10) f |= F_AF; break;
    case 6: r = a ^ b; break;
    }
    C.flags = f;
    szp(r, bits);
    return r;
}

static inline __attribute__((always_inline)) u32 inc_dec(u32 a, int dec, int bits) {
    u32 m = maskb(bits), s = signb(bits);
    a &= m;
    u32 r = (dec ? a - 1 : a + 1) & m;
    u32 f = C.flags & ~(F_OF | F_AF);
    if (dec) { if (a == s) f |= F_OF; if ((a & 0xf) == 0) f |= F_AF; }
    else { if (r == s) f |= F_OF; if ((r & 0xf) == 0) f |= F_AF; }
    C.flags = f; szp(r, bits);
    return r;
}

static inline __attribute__((always_inline)) u32 shift(int op, u32 a, u32 cnt, int bits) {
    u32 m = maskb(bits), s = signb(bits);
    a &= m;
    cnt &= 31;
    if (!cnt) return a;
    u32 r = a, cf;
    switch (op) {
    case 0: { /* ROL */
        u32 c = cnt % bits;
        r = c ? ((a << c) | (a >> (bits - c))) & m : a;
        cf = r & 1;
        C.flags = (C.flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | ((((r & s) != 0) ^ cf) ? F_OF : 0);
        return r; }
    case 1: { /* ROR */
        u32 c = cnt % bits;
        r = c ? ((a >> c) | (a << (bits - c))) & m : a;
        cf = (r & s) != 0;
        u32 of = ((r & s) != 0) ^ ((r & (s >> 1)) != 0);
        C.flags = (C.flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r; }
    case 2: { /* RCL */
        u32 c = cnt % (bits + 1);
        cf = C.flags & F_CF ? 1 : 0;
        for (u32 i = 0; i < c; i++) { u32 nc = (r & s) != 0; r = ((r << 1) | cf) & m; cf = nc; }
        C.flags = (C.flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | ((((r & s) != 0) ^ cf) ? F_OF : 0);
        return r; }
    case 3: { /* RCR */
        u32 c = cnt % (bits + 1);
        cf = C.flags & F_CF ? 1 : 0;
        u32 of = ((r & s) != 0) ^ cf;
        for (u32 i = 0; i < c; i++) { u32 nc = r & 1; r = (r >> 1) | (cf ? s : 0); cf = nc; }
        C.flags = (C.flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r; }
    case 4: case 6: /* SHL */
        cf = cnt <= bits ? ((a >> (bits - cnt)) & 1) : 0;
        r = cnt < 32 ? (a << cnt) & m : 0;
        C.flags = (C.flags & ~(F_CF | F_OF | F_AF)) | (cf ? F_CF : 0) | ((((r & s) != 0) ^ cf) ? F_OF : 0);
        szp(r, bits); return r;
    case 5: /* SHR */
        cf = cnt <= bits ? ((a >> (cnt - 1)) & 1) : 0;
        r = cnt < 32 ? a >> cnt : 0;
        C.flags = (C.flags & ~(F_CF | F_OF | F_AF)) | (cf ? F_CF : 0) | ((a & s) ? F_OF : 0);
        szp(r, bits); return r;
    case 7: { /* SAR */
        s32 sa = (bits == 32) ? (s32)a : (bits == 16 ? (s32)(s16)a : (s32)(s8)a);
        u32 c = cnt > (u32)bits ? (u32)bits : cnt;
        if (c >= 32) c = 31;
        cf = (u32)(sa >> (c - 1)) & 1;
        r = (u32)(sa >> c) & m;
        C.flags = (C.flags & ~(F_CF | F_OF | F_AF)) | (cf ? F_CF : 0);
        szp(r, bits); return r; }
    }
    return r;
}

static inline __attribute__((always_inline)) int cond(int c) {
    u32 f = C.flags; int r;
    switch (c >> 1) {
    case 0: r = (f & F_OF) != 0; break;
    case 1: r = (f & F_CF) != 0; break;
    case 2: r = (f & F_ZF) != 0; break;
    case 3: r = (f & (F_CF | F_ZF)) != 0; break;
    case 4: r = (f & F_SF) != 0; break;
    case 5: r = (f & F_PF) != 0; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    default: r = (f & F_ZF) || (((f & F_SF) != 0) != ((f & F_OF) != 0)); break;
    }
    return (c & 1) ? !r : r;
}

/* ---------------- string ops ---------------- */
static void string_op(u8 op) {
    int sz = (op & 1) ? (opsz16 ? 2 : 4) : 1;
    int bits = sz * 8;
    s32 d = (C.flags & F_DF) ? -sz : sz;
    u32 src_base = seg_base;  /* DS overridable; ES fixed */
    if (rep && d > 0 && R[ECX]) {
        u32 n = R[ECX]; u64 bytes = (u64)n * sz;
        if (op == 0xA4 || op == 0xA5) {
            u32 s = src_base + R[ESI], t = R[EDI];
            if (gok(s, (u32)bytes) && gok(t, (u32)bytes) && bytes < MEM_SIZE) { JR(t, (u32)bytes);
                if (t - s >= bytes || t == s) memmove(M + t, M + s, (size_t)bytes);
                else for (u32 i = 0; i < n; i++) { u32 v; memcpy(&v, M + s + i * sz, sz); memcpy(M + t + i * sz, &v, sz); }
                R[ESI] += (u32)bytes; R[EDI] += (u32)bytes; R[ECX] = 0; return;
            }
        } else if (op == 0xAA || op == 0xAB) {
            u32 t = R[EDI];
            if (bytes < MEM_SIZE && gok(t, (u32)bytes)) {
                u32 v = R[EAX]; u8 b0 = (u8)v; JR(t, (u32)bytes);
                if (sz == 1 || (sz == 4 && v == b0 * 0x01010101u) || (sz == 2 && (u16)v == b0 * 0x0101u)) memset(M + t, b0, (size_t)bytes);
                else if (sz == 4) for (u32 i = 0; i < n; i++) memcpy(M + t + 4 * i, &v, 4);
                else for (u32 i = 0; i < n; i++) memcpy(M + t + 2 * i, &v, 2);
                R[EDI] += (u32)bytes; R[ECX] = 0; return;
            }
        }
    }
    for (;;) {
        if (rep && R[ECX] == 0) break;
        switch (op) {
        case 0xA4: case 0xA5: /* MOVS */
            if (sz == 1) wr8(R[EDI], rd8(src_base + R[ESI]));
            else if (sz == 2) wr16(R[EDI], rd16(src_base + R[ESI]));
            else wr32(R[EDI], rd32(src_base + R[ESI]));
            R[ESI] += d; R[EDI] += d; break;
        case 0xA6: case 0xA7: { /* CMPS */
            u32 a = sz == 1 ? rd8(src_base + R[ESI]) : sz == 2 ? rd16(src_base + R[ESI]) : rd32(src_base + R[ESI]);
            u32 b = sz == 1 ? rd8(R[EDI]) : sz == 2 ? rd16(R[EDI]) : rd32(R[EDI]);
            alu(7, a, b, bits); R[ESI] += d; R[EDI] += d; break; }
        case 0xAA: case 0xAB: /* STOS */
            if (sz == 1) wr8(R[EDI], (u8)R[EAX]); else if (sz == 2) wr16(R[EDI], (u16)R[EAX]); else wr32(R[EDI], R[EAX]);
            R[EDI] += d; break;
        case 0xAC: case 0xAD: /* LODS */
            if (sz == 1) setr8(0, rd8(src_base + R[ESI])); else if (sz == 2) setr16(0, rd16(src_base + R[ESI])); else R[EAX] = rd32(src_base + R[ESI]);
            R[ESI] += d; break;
        case 0xAE: case 0xAF: { /* SCAS */
            u32 b = sz == 1 ? rd8(R[EDI]) : sz == 2 ? rd16(R[EDI]) : rd32(R[EDI]);
            alu(7, R[EAX], b, bits); R[EDI] += d; break; }
        }
        if (!rep) break;
        R[ECX]--;
        if (op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) {
            int zf = (C.flags & F_ZF) != 0;
            if (rep == 0xF3 && !zf) break;
            if (rep == 0xF2 && zf) break;
        }
        if (cpu_halted) break;
    }
}

/* ---------------- x87 ---------------- */
#define ST(i) C.st[(C.ftop + (i)) & 7]
/* fild/fistp of a 64-bit integer is exact on a real x87 (64-bit mantissa); programs copy 8 bytes at a time that way.
   A double loses the low bits, so the integer a register was loaded from is kept beside it while the value is unchanged. */
static s64 st_int[8]; static u8 st_exact;
static inline __attribute__((always_inline)) void fpush(double v) { C.ftop = (C.ftop - 1) & 7; C.st[C.ftop] = v; st_exact &= ~(1u << C.ftop); }
static inline __attribute__((always_inline)) double fpop(void) { double v = C.st[C.ftop]; C.ftop = (C.ftop + 1) & 7; return v; }
static inline __attribute__((always_inline)) void fcom_set(double a, double b) {
    C.fsw &= ~0x4500;
    if (isnan(a) || isnan(b)) C.fsw |= 0x4500;
    else if (a < b) C.fsw |= 0x0100;
    else if (a == b) C.fsw |= 0x4000;
}
static u16 fsw_get(void) { return (C.fsw & ~0x3800) | ((C.ftop & 7) << 11); }
static double fround(double v) {
    switch ((C.fcw >> 10) & 3) {
    case 0: return nearbyint(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}
static inline __attribute__((always_inline)) float rdf32(u32 a) { u32 v = rd32(a); float f; memcpy(&f, &v, 4); return f; }
static inline __attribute__((always_inline)) double rdf64(u32 a) { u64 v = (u64)rd32(a) | ((u64)rd32(a + 4) << 32); double d; memcpy(&d, &v, 8); return d; }
static inline __attribute__((always_inline)) void wrf32(u32 a, float f) { u32 v; memcpy(&v, &f, 4); wr32(a, v); }
static inline __attribute__((always_inline)) void wrf64(u32 a, double d) { u64 v; memcpy(&v, &d, 8); wr32(a, (u32)v); wr32(a + 4, (u32)(v >> 32)); }
static double rdf80(u32 a) {
    u64 mant = (u64)rd32(a) | ((u64)rd32(a + 4) << 32); u16 se = rd16(a + 8);
    int sign = se >> 15; int e = se & 0x7fff;
    if (!e && !mant) return sign ? -0.0 : 0.0;
    double v = ldexp((double)mant, e - 16383 - 63);
    return sign ? -v : v;
}
static void wrf80(u32 a, double d) {
    u16 se = 0; u64 mant = 0;
    if (isnan(d) || isinf(d)) { se = 0x7fff | (signbit(d) ? 0x8000 : 0); mant = isnan(d) ? 0xC000000000000000ull : 0x8000000000000000ull; }
    else if (d != 0) {
        int sign = d < 0; if (sign) d = -d;
        int e; double fr = frexp(d, &e); /* d = fr * 2^e, fr in [0.5,1) */
        mant = (u64)ldexp(fr, 64);
        se = (u16)((e - 1 + 16383) | (sign ? 0x8000 : 0));
    }
    wr32(a, (u32)mant); wr32(a + 4, (u32)(mant >> 32)); wr16(a + 8, se);
}

static inline __attribute__((always_inline)) void farith(int op, double *dst, double src) {
    switch (op) {
    case 0: *dst += src; break;
    case 1: *dst *= src; break;
    case 4: *dst -= src; break;
    case 5: *dst = src - *dst; break;
    case 6: *dst /= src; break;
    case 7: *dst = src / *dst; break;
    }
}


/* Fast path for the x87 forms that dominate the profile (fld/fstp m32,
   fmul/fadd/fcomp m32, fiadd/fimul/fild, faddp/fmulp, fnstsw): inlined into
   step() so they pay no call or farith switch.  Semantics are identical to
   x87_slow() -- same double arithmetic, same fcom flags, same st_exact
   handling via fpush().  Returns 0 with modrm decoded for the slow path. */
static inline __attribute__((always_inline)) int x87_fast(u8 op) {
    decode_modrm();
    int r = reg_;
    if (mod_ != 3) {
        switch (op) {
        case 0xD9:
            if (r == 0) { fpush(rdf32(ea)); return 1; }
            if (r == 2) { wrf32(ea, (float)ST(0)); return 1; }
            if (r == 3) { wrf32(ea, (float)fpop()); return 1; }
            return 0;
        case 0xD8: {
            double v = rdf32(ea);
            switch (r) {
            case 0: ST(0) += v; return 1;
            case 1: ST(0) *= v; return 1;
            case 2: fcom_set(ST(0), v); return 1;
            case 3: fcom_set(ST(0), v); fpop(); return 1;
            case 4: ST(0) -= v; return 1;
            case 5: ST(0) = v - ST(0); return 1;
            case 6: ST(0) /= v; return 1;
            default: ST(0) = v / ST(0); return 1;
            }
        }
        case 0xDA: {
            double v = (s32)rd32(ea);
            switch (r) {
            case 0: ST(0) += v; return 1;
            case 1: ST(0) *= v; return 1;
            case 2: fcom_set(ST(0), v); return 1;
            case 3: fcom_set(ST(0), v); fpop(); return 1;
            case 4: ST(0) -= v; return 1;
            case 5: ST(0) = v - ST(0); return 1;
            case 6: ST(0) /= v; return 1;
            default: ST(0) = v / ST(0); return 1;
            }
        }
        case 0xDB:
            if (r == 0) { fpush((s32)rd32(ea)); return 1; }
            return 0;
        case 0xDD:
            if (r == 0) { fpush(rdf64(ea)); return 1; }
            if (r == 2) { wrf64(ea, ST(0)); return 1; }
            if (r == 3) { wrf64(ea, fpop()); return 1; }
            return 0;
        case 0xDF:
            if (r == 0) { fpush((s16)rd16(ea)); return 1; }
            return 0;
        default:
            return 0;
        }
    }
    int i = rm_;
    switch (op) {
    case 0xDE: /* ST(i) op= ST(0), then pop; /2,/3 are fcomp forms (slow) */
        switch (r) {
        case 0: ST(i) += ST(0); fpop(); return 1;
        case 1: ST(i) *= ST(0); fpop(); return 1;
        case 4: ST(i) = ST(0) - ST(i); fpop(); return 1;
        case 5: ST(i) -= ST(0); fpop(); return 1;
        case 6: ST(i) = ST(0) / ST(i); fpop(); return 1;
        case 7: ST(i) /= ST(0); fpop(); return 1;
        default: return 0;
        }
    case 0xDF:
        if (modrm == 0xE0) { setr16(EAX, fsw_get()); return 1; }   /* fnstsw ax */
        return 0;
    case 0xD9:
        if (r == 0) { double v = ST(i); fpush(v); return 1; }      /* fld st(i) */
        return 0;
    case 0xDD:
        if (r == 2) { ST(i) = ST(0); return 1; }                   /* fst st(i) */
        if (r == 3) { ST(i) = ST(0); fpop(); return 1; }           /* fstp st(i) */
        if (r == 4) { fcom_set(ST(0), ST(i)); return 1; }          /* fucom */
        if (r == 5) { fcom_set(ST(0), ST(i)); fpop(); return 1; }  /* fucomp */
        return 0;
    default:
        return 0;
    }
}

/* Slow path: modrm already decoded by x87_fast(). */
static void x87_slow(u8 op) {
    int r = reg_;
    if (mod_ != 3) {
        switch (op) {
        case 0xD8: { double v = rdf32(ea); if (r == 2 || r == 3) { fcom_set(ST(0), v); if (r == 3) fpop(); } else farith(r, &ST(0), v); return; }
        case 0xDC: { double v = rdf64(ea); if (r == 2 || r == 3) { fcom_set(ST(0), v); if (r == 3) fpop(); } else farith(r, &ST(0), v); return; }
        case 0xDA: { double v = (s32)rd32(ea); if (r == 2 || r == 3) { fcom_set(ST(0), v); if (r == 3) fpop(); } else farith(r, &ST(0), v); return; }
        case 0xDE: { double v = (s16)rd16(ea); if (r == 2 || r == 3) { fcom_set(ST(0), v); if (r == 3) fpop(); } else farith(r, &ST(0), v); return; }
        case 0xD9:
            switch (r) {
            case 0: fpush(rdf32(ea)); return;
            case 2: wrf32(ea, (float)ST(0)); return;
            case 3: wrf32(ea, (float)fpop()); return;
            case 4: { C.fcw = rd16(ea); u16 w = rd16(ea + 4); C.fsw = w & ~0x3800; C.ftop = (w >> 11) & 7; return; }
            case 5: C.fcw = rd16(ea); return;
            case 6: for (int i = 0; i < 28; i += 4) wr32(ea + i, 0); wr16(ea, C.fcw); wr16(ea + 4, fsw_get()); return;
            case 7: wr16(ea, C.fcw); return;
            }
            break;
        case 0xDB:
            switch (r) {
            case 0: fpush((s32)rd32(ea)); return;
            case 2: case 3: { double v = fround(ST(0)); s32 iv = (v >= 2147483648.0 || v < -2147483648.0 || isnan(v)) ? (s32)0x80000000 : (s32)v; wr32(ea, (u32)iv); if (r == 3) fpop(); return; }
            case 1: { double v = trunc(ST(0)); wr32(ea, (u32)(s32)v); fpop(); return; }
            case 5: fpush(rdf80(ea)); return;
            case 7: wrf80(ea, fpop()); return;
            }
            break;
        case 0xDD:
            switch (r) {
            case 0: fpush(rdf64(ea)); return;
            case 2: wrf64(ea, ST(0)); return;
            case 3: wrf64(ea, fpop()); return;
            case 4: { C.fcw = rd16(ea); u16 w = rd16(ea + 4); C.fsw = w & ~0x3800; C.ftop = (w >> 11) & 7; for (int k = 0; k < 8; k++) ST(k) = rdf80(ea + 28 + 10 * k); return; }
            case 6: { for (int k = 0; k < 28; k += 4) wr32(ea + k, 0); wr16(ea, C.fcw); wr16(ea + 4, fsw_get()); for (int k = 0; k < 8; k++) wrf80(ea + 28 + 10 * k, ST(k)); C.fcw = 0x37f; C.fsw = 0; C.ftop = 0; return; }
            case 7: wr16(ea, fsw_get()); return;
            }
            break;
        case 0xDF:
            switch (r) {
            case 0: fpush((s16)rd16(ea)); return;
            case 2: case 3: { double v = fround(ST(0)); wr16(ea, (u16)(s16)v); if (r == 3) fpop(); return; }
            case 5: { u64 v = (u64)rd32(ea) | ((u64)rd32(ea + 4) << 32); fpush((double)(s64)v); st_int[C.ftop] = (s64)v; st_exact |= 1u << C.ftop; return; }
            case 7: { int s = C.ftop; double v0 = fpop(), d = (double)st_int[s]; if ((st_exact >> s & 1) && !memcmp(&d, &v0, 8)) { u64 q = (u64)st_int[s]; wr32(ea, (u32)q); wr32(ea + 4, (u32)(q >> 32)); return; }
                      double v = fround(v0); s64 iv = (v >= 9223372036854775808.0 || v < -9223372036854775808.0 || isnan(v)) ? (s64)0x8000000000000000ull : (s64)v; wr32(ea, (u32)iv); wr32(ea + 4, (u32)((u64)iv >> 32)); return; }
            }
            break;
        }
        cpu_halt("x87 mem op %02x /%d", op, r);
        return;
    }
    /* register forms */
    int i = rm_;
    switch (op) {
    case 0xD8:
        if (r == 2 || r == 3) { fcom_set(ST(0), ST(i)); if (r == 3) fpop(); }
        else farith(r, &ST(0), ST(i));
        return;
    case 0xDC: /* ST(i) op= ST(0), with reversed sub/div encodings */
        if (r == 2 || r == 3) { fcom_set(ST(0), ST(i)); if (r == 3) fpop(); return; }
        { static const int map[8] = { 0, 1, 2, 3, 5, 4, 7, 6 }; farith(map[r], &ST(i), ST(0)); }
        return;
    case 0xDE:
        if (r == 3 && i == 1) { fcom_set(ST(0), ST(1)); fpop(); fpop(); return; }
        { static const int map[8] = { 0, 1, 2, 3, 5, 4, 7, 6 }; farith(map[r], &ST(i), ST(0)); fpop(); }
        return;
    case 0xD9:
        if (r == 0) { double v = ST(i); fpush(v); return; }
        if (r == 1) { double t = ST(0); ST(0) = ST(i); ST(i) = t; int a = C.ftop, b = (C.ftop + i) & 7; s64 q = st_int[a]; st_int[a] = st_int[b]; st_int[b] = q; u8 ea_ = st_exact >> a & 1, eb = st_exact >> b & 1; st_exact = (u8)((st_exact & ~(1u << a | 1u << b)) | eb << a | ea_ << b); return; }
        if (modrm == 0xD0) return; /* fnop */
        switch (modrm) {
        case 0xE0: ST(0) = -ST(0); return;
        case 0xE1: ST(0) = fabs(ST(0)); return;
        case 0xE4: fcom_set(ST(0), 0.0); return;
        case 0xE5: { double v = ST(0); C.fsw &= ~0x4700; if (signbit(v)) C.fsw |= 0x200; C.fsw |= v == 0 ? 0x4000 : isnan(v) ? 0x100 : isinf(v) ? 0x500 : 0x400; return; } /* fxam */
        case 0xE8: fpush(1.0); return;
        case 0xE9: fpush(log2(10.0)); return;
        case 0xEA: fpush(log2(exp(1.0))); return;
        case 0xEB: fpush(3.14159265358979323846); return;
        case 0xEC: fpush(log10(2.0)); return;
        case 0xED: fpush(log(2.0)); return;
        case 0xEE: fpush(0.0); return;
        case 0xF0: ST(0) = exp2(ST(0)) - 1.0; return;
        case 0xF1: { double x = fpop(); ST(0) = ST(0) * log2(x); return; }
        case 0xF2: ST(0) = tan(ST(0)); fpush(1.0); C.fsw &= ~0x400; return;
        case 0xF3: { double x = fpop(); ST(0) = atan2(ST(0), x); return; }
        case 0xF8: case 0xF5: { double a = ST(0), b = ST(1); double r2 = modrm == 0xF8 ? fmod(a, b) : remainder(a, b); int q = b != 0 ? (int)fmod(fabs((a - r2) / b), 8.0) : 0; ST(0) = r2; C.fsw &= ~0x4700; if (q & 4) C.fsw |= 0x100; if (q & 2) C.fsw |= 0x4000; if (q & 1) C.fsw |= 0x200; return; }
        case 0xFA: ST(0) = sqrt(ST(0)); return;
        case 0xFB: { double v = ST(0); ST(0) = sin(v); fpush(cos(v)); C.fsw &= ~0x400; return; }
        case 0xFC: ST(0) = fround(ST(0)); return;
        case 0xFD: ST(0) = ldexp(ST(0), (int)trunc(ST(1))); return;
        case 0xFE: ST(0) = sin(ST(0)); C.fsw &= ~0x400; return;
        case 0xFF: ST(0) = cos(ST(0)); C.fsw &= ~0x400; return;
        }
        break;
    case 0xDA:
        if (modrm == 0xE9) { fcom_set(ST(0), ST(1)); fpop(); fpop(); return; }
        break;
    case 0xDB:
        if (modrm == 0xE2) { C.fsw &= 0x7f00; return; }       /* fnclex */
        if (modrm == 0xE3) { C.fcw = 0x37f; C.fsw = 0; C.ftop = 0; return; }
        if (r == 5 || r == 6) { /* fucomi / fcomi */
            double a = ST(0), b = ST(i);
            C.flags &= ~(F_ZF | F_PF | F_CF | F_OF | F_SF | F_AF);
            if (isnan(a) || isnan(b)) C.flags |= F_ZF | F_PF | F_CF;
            else if (a < b) C.flags |= F_CF; else if (a == b) C.flags |= F_ZF;
            return;
        }
        break;
    case 0xDD:
        if (r == 0) return; /* ffree */
        if (r == 2) { ST(i) = ST(0); return; }
        if (r == 3) { ST(i) = ST(0); fpop(); return; }
        if (r == 4 || r == 5) { fcom_set(ST(0), ST(i)); if (r == 5) fpop(); return; }
        break;
    case 0xDF:
        if (modrm == 0xE0) { setr16(EAX, fsw_get()); return; }
        if (r == 5 || r == 6) {
            double a = ST(0), b = ST(i);
            C.flags &= ~(F_ZF | F_PF | F_CF | F_OF | F_SF | F_AF);
            if (isnan(a) || isnan(b)) C.flags |= F_ZF | F_PF | F_CF;
            else if (a < b) C.flags |= F_CF; else if (a == b) C.flags |= F_ZF;
            fpop(); return;
        }
        break;
    }
    cpu_halt("x87 reg op %02x %02x", op, modrm);
}

/* ---------------- MMX ---------------- */
typedef union { u64 q; u32 d[2]; s32 sd[2]; u16 w[4]; s16 sw[4]; u8 b[8]; s8 sb[8]; } MMV;
static inline u8 satub(int v) { return v < 0 ? 0 : v > 255 ? 255 : (u8)v; }
static inline s8 satsb(int v) { return v < -128 ? -128 : v > 127 ? 127 : (s8)v; }
static inline u16 satuw(int v) { return v < 0 ? 0 : v > 65535 ? 65535 : (u16)v; }
static inline s16 satsw(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (s16)v; }
static void mmx(u8 op) {
    if (op == 0x77) { C.ftop = 0; return; } /* emms */
    decode_modrm();
    MMV d, s; d.q = C.mm[reg_];
    if (op == 0x6E) { C.mm[reg_] = rm32(); return; }
    if (op == 0x7E) { wrm32((u32)C.mm[reg_]); return; }
    if (op == 0x7F) { if (mod_ == 3) C.mm[rm_] = d.q; else { wr32(ea, d.d[0]); wr32(ea + 4, d.d[1]); } return; }
    if (op >= 0x71 && op <= 0x73) { /* shift group, imm */
        MMV v; v.q = C.mm[rm_]; u32 c = f8(); int sub = reg_;
        if (op == 0x71) for (int i = 0; i < 4; i++) { if (sub == 2) v.w[i] = c > 15 ? 0 : v.w[i] >> c; else if (sub == 4) v.sw[i] = v.sw[i] >> (c > 15 ? 15 : c); else v.w[i] = c > 15 ? 0 : (u16)(v.w[i] << c); }
        else if (op == 0x72) for (int i = 0; i < 2; i++) { if (sub == 2) v.d[i] = c > 31 ? 0 : v.d[i] >> c; else if (sub == 4) v.sd[i] = v.sd[i] >> (c > 31 ? 31 : c); else v.d[i] = c > 31 ? 0 : v.d[i] << c; }
        else { if (sub == 2) v.q = c > 63 ? 0 : v.q >> c; else v.q = c > 63 ? 0 : v.q << c; }
        C.mm[rm_] = v.q; return;
    }
    if (mod_ == 3) s.q = C.mm[rm_];
    else if (op >= 0x60 && op <= 0x62) { s.d[0] = rd32(ea); s.d[1] = 0; }
    else { s.d[0] = rd32(ea); s.d[1] = rd32(ea + 4); }
    MMV r; r.q = 0; int i; u64 c = s.q;
    switch (op) {
    case 0x6F: r.q = s.q; break;
    case 0x60: for (i = 0; i < 4; i++) { r.b[2 * i] = d.b[i]; r.b[2 * i + 1] = s.b[i]; } break;
    case 0x61: for (i = 0; i < 2; i++) { r.w[2 * i] = d.w[i]; r.w[2 * i + 1] = s.w[i]; } break;
    case 0x62: r.d[0] = d.d[0]; r.d[1] = s.d[0]; break;
    case 0x68: for (i = 0; i < 4; i++) { r.b[2 * i] = d.b[4 + i]; r.b[2 * i + 1] = s.b[4 + i]; } break;
    case 0x69: for (i = 0; i < 2; i++) { r.w[2 * i] = d.w[2 + i]; r.w[2 * i + 1] = s.w[2 + i]; } break;
    case 0x6A: r.d[0] = d.d[1]; r.d[1] = s.d[1]; break;
    case 0x63: for (i = 0; i < 4; i++) { r.sb[i] = satsb(d.sw[i]); r.sb[4 + i] = satsb(s.sw[i]); } break;
    case 0x67: for (i = 0; i < 4; i++) { r.b[i] = satub(d.sw[i]); r.b[4 + i] = satub(s.sw[i]); } break;
    case 0x6B: for (i = 0; i < 2; i++) { r.sw[i] = satsw(d.sd[i]); r.sw[2 + i] = satsw(s.sd[i]); } break;
    case 0x64: for (i = 0; i < 8; i++) r.b[i] = d.sb[i] > s.sb[i] ? 255 : 0; break;
    case 0x65: for (i = 0; i < 4; i++) r.w[i] = d.sw[i] > s.sw[i] ? 0xffff : 0; break;
    case 0x66: for (i = 0; i < 2; i++) r.d[i] = d.sd[i] > s.sd[i] ? 0xffffffffu : 0; break;
    case 0x74: for (i = 0; i < 8; i++) r.b[i] = d.b[i] == s.b[i] ? 255 : 0; break;
    case 0x75: for (i = 0; i < 4; i++) r.w[i] = d.w[i] == s.w[i] ? 0xffff : 0; break;
    case 0x76: for (i = 0; i < 2; i++) r.d[i] = d.d[i] == s.d[i] ? 0xffffffffu : 0; break;
    case 0xD1: for (i = 0; i < 4; i++) r.w[i] = c > 15 ? 0 : d.w[i] >> c; break;
    case 0xD2: for (i = 0; i < 2; i++) r.d[i] = c > 31 ? 0 : d.d[i] >> c; break;
    case 0xD3: r.q = c > 63 ? 0 : d.q >> c; break;
    case 0xE1: for (i = 0; i < 4; i++) r.sw[i] = d.sw[i] >> (c > 15 ? 15 : c); break;
    case 0xE2: for (i = 0; i < 2; i++) r.sd[i] = d.sd[i] >> (c > 31 ? 31 : c); break;
    case 0xF1: for (i = 0; i < 4; i++) r.w[i] = c > 15 ? 0 : (u16)(d.w[i] << c); break;
    case 0xF2: for (i = 0; i < 2; i++) r.d[i] = c > 31 ? 0 : d.d[i] << c; break;
    case 0xF3: r.q = c > 63 ? 0 : d.q << c; break;
    case 0xD5: for (i = 0; i < 4; i++) r.w[i] = (u16)(d.sw[i] * s.sw[i]); break;
    case 0xE5: for (i = 0; i < 4; i++) r.w[i] = (u16)((d.sw[i] * s.sw[i]) >> 16); break;
    case 0xF5: for (i = 0; i < 2; i++) r.d[i] = (u32)(d.sw[2 * i] * s.sw[2 * i]) + (u32)(d.sw[2 * i + 1] * s.sw[2 * i + 1]); break;
    case 0xD8: for (i = 0; i < 8; i++) r.b[i] = satub(d.b[i] - s.b[i]); break;
    case 0xD9: for (i = 0; i < 4; i++) r.w[i] = satuw(d.w[i] - s.w[i]); break;
    case 0xDC: for (i = 0; i < 8; i++) r.b[i] = satub(d.b[i] + s.b[i]); break;
    case 0xDD: for (i = 0; i < 4; i++) r.w[i] = satuw(d.w[i] + s.w[i]); break;
    case 0xE8: for (i = 0; i < 8; i++) r.sb[i] = satsb(d.sb[i] - s.sb[i]); break;
    case 0xE9: for (i = 0; i < 4; i++) r.sw[i] = satsw(d.sw[i] - s.sw[i]); break;
    case 0xEC: for (i = 0; i < 8; i++) r.sb[i] = satsb(d.sb[i] + s.sb[i]); break;
    case 0xED: for (i = 0; i < 4; i++) r.sw[i] = satsw(d.sw[i] + s.sw[i]); break;
    case 0xDB: r.q = d.q & s.q; break;
    case 0xDF: r.q = ~d.q & s.q; break;
    case 0xEB: r.q = d.q | s.q; break;
    case 0xEF: r.q = d.q ^ s.q; break;
    case 0xF8: for (i = 0; i < 8; i++) r.b[i] = d.b[i] - s.b[i]; break;
    case 0xF9: for (i = 0; i < 4; i++) r.w[i] = d.w[i] - s.w[i]; break;
    case 0xFA: for (i = 0; i < 2; i++) r.d[i] = d.d[i] - s.d[i]; break;
    case 0xFC: for (i = 0; i < 8; i++) r.b[i] = d.b[i] + s.b[i]; break;
    case 0xFD: for (i = 0; i < 4; i++) r.w[i] = d.w[i] + s.w[i]; break;
    case 0xFE: for (i = 0; i < 2; i++) r.d[i] = d.d[i] + s.d[i]; break;
    default: cpu_halt("unimplemented MMX 0F %02x", op); return;
    }
    C.mm[reg_] = r.q;
}

/* ---------------- 0F xx ---------------- */
static void op0f(void) {
    u8 op = f8();
    if (op >= 0x80 && op <= 0x8F) { s32 d = (s32)f32(); if (cond(op & 15)) C.eip += d; return; }
    if (op >= 0x90 && op <= 0x9F) { decode_modrm(); wrm8(cond(op & 15) ? 1 : 0); return; }
    if (op >= 0x40 && op <= 0x4F) { decode_modrm(); u32 v = rmv(); if (cond(op & 15)) setrv(reg_, v); return; }
    if (op >= 0xC8 && op <= 0xCF) { u32 v = R[op & 7]; R[op & 7] = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24); return; }
    switch (op) {
    case 0xB6: decode_modrm(); setrv(reg_, rm8()); return;
    case 0xB7: decode_modrm(); setrv(reg_, rm16()); return;
    case 0xBE: decode_modrm(); setrv(reg_, (u32)(s32)(s8)rm8()); return;
    case 0xBF: decode_modrm(); setrv(reg_, (u32)(s32)(s16)rm16()); return;
    case 0xAF: { decode_modrm();
        if (opsz16) { s32 r = (s32)(s16)rm16() * (s32)(s16)getr16(reg_); setr16(reg_, (u16)r); int ov = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
        else { s64 r = (s64)(s32)rm32() * (s64)(s32)R[reg_]; R[reg_] = (u32)r; int ov = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
        return; }
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: { /* BT/BTS/BTR/BTC r */
        decode_modrm();
        int bits = VBITS; u32 bit = getrv(reg_);
        u32 v;
        if (mod_ == 3) { v = rmv(); bit &= bits - 1; }
        else { s32 off = (s32)(opsz16 ? (s16)bit : (s32)bit); ea += (u32)((off >> (bits == 16 ? 4 : 5)) * (bits / 8)); bit &= bits - 1; v = opsz16 ? rd16(ea) : rd32(ea); }
        int cf = (v >> bit) & 1;
        C.flags = (C.flags & ~F_CF) | (cf ? F_CF : 0);
        if (op == 0xAB) v |= 1u << bit; else if (op == 0xB3) v &= ~(1u << bit); else if (op == 0xBB) v ^= 1u << bit; else return;
        wrmv(v); return; }
    case 0xBA: { /* BT group imm */
        decode_modrm(); u8 b = f8();
        int bits = VBITS; u32 bit = b & (bits - 1); u32 v = rmv();
        int cf = (v >> bit) & 1;
        C.flags = (C.flags & ~F_CF) | (cf ? F_CF : 0);
        switch (reg_) { case 4: return; case 5: v |= 1u << bit; break; case 6: v &= ~(1u << bit); break; case 7: v ^= 1u << bit; break; default: cpu_halt("0F BA /%d", reg_); return; }
        wrmv(v); return; }
    case 0xBC: case 0xBD: { decode_modrm(); u32 v = rmv();
        if (!v) { C.flags |= F_ZF; return; }
        C.flags &= ~F_ZF;
        int i;
        if (op == 0xBC) { for (i = 0; !(v & (1u << i)); i++); } else { for (i = VBITS - 1; !(v & (1u << i)); i--); }
        setrv(reg_, (u32)i); return; }
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: { /* SHLD/SHRD */
        decode_modrm();
        u32 cnt = (op & 1) ? (R[ECX] & 31) : (f8() & 31);
        if (!cnt) return;
        int bits = VBITS;
        u32 d = rmv(), s = getrv(reg_), r; int cf;
        if (bits == 32) {
            if (op < 0xA8) { cf = (d >> (32 - cnt)) & 1; r = (d << cnt) | (s >> (32 - cnt)); }
            else { cf = (d >> (cnt - 1)) & 1; r = (d >> cnt) | (s << (32 - cnt)); }
        } else {
            u32 x = (d << 16) | s; /* approximate 16-bit */
            if (op < 0xA8) { cf = (d >> (16 - cnt)) & 1; r = (x << cnt) >> 16; }
            else { x = (s << 16) | d; cf = (d >> (cnt - 1)) & 1; r = x >> cnt; }
            r &= 0xffff;
        }
        C.flags = (C.flags & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | ((((r ^ d) >> (bits - 1)) & 1) ? F_OF : 0);
        szp(r, bits); wrmv(r); return; }
    case 0xC0: { decode_modrm(); u8 a = rm8(), b = getr8(reg_); u8 r = (u8)alu(0, a, b, 8); setr8(reg_, a); wrm8(r); return; }
    case 0xC1: { decode_modrm(); u32 a = rmv(), b = getrv(reg_); u32 r = alu(0, a, b, VBITS); setrv(reg_, a); wrmv(r); return; }
    case 0xB0: { decode_modrm(); u8 d = rm8(); alu(7, (u8)R[EAX], d, 8); if (C.flags & F_ZF) wrm8(getr8(reg_)); else setr8(0, d); return; }
    case 0xB1: { decode_modrm(); u32 d = rmv(); alu(7, getrv(EAX), d, VBITS); if (C.flags & F_ZF) wrmv(getrv(reg_)); else setrv(EAX, d); return; }
    case 0xA2: /* CPUID */
        if (R[EAX] == 0) { R[EAX] = 1; R[EBX] = 0x756e6547; R[EDX] = 0x49656e69; R[ECX] = 0x6c65746e; }
        else { R[EAX] = 0x543; R[EBX] = 0; R[ECX] = 0; R[EDX] = 0x808001; }
        return;
    case 0x31: { u64 t = cpu_icount; R[EAX] = (u32)t; R[EDX] = (u32)(t >> 32); return; }
    case 0x0B: cpu_halt("UD2"); return;
    case 0x1F: decode_modrm(); return; /* nop r/m */
    }
    if ((op >= 0x60 && op <= 0x7F) || op >= 0xD1) { mmx(op); return; }
    cpu_halt("unimplemented 0F %02x", op);
}

/* ---------------- one instruction / main loop ---------------- */
static inline __attribute__((always_inline)) void step(void) {
            cpu_last_eip = C.eip;
            seg_base = 0; opsz16 = 0; rep = 0;
            u8 op;
        prefix:
            op = f8();
            switch (op) {
            case 0x66: opsz16 = 1; goto prefix;
            case 0x64: seg_base = C.fs_base; goto prefix;
            case 0x65: case 0x26: case 0x2E: case 0x36: case 0x3E: goto prefix;
            case 0xF0: goto prefix;
            case 0xF2: case 0xF3: rep = op; goto prefix;
            case 0x67: cpu_halt("addr-size prefix"); break;

            /* ALU group 00-3F */
            case 0x00: case 0x08: case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: case 0x38: {
                decode_modrm(); u8 r = (u8)alu(op >> 3, rm8(), getr8(reg_), 8); if ((op >> 3) != 7) wrm8(r); break; }
            case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39: {
                decode_modrm(); u32 r = alu(op >> 3, rmv(), getrv(reg_), VBITS); if ((op >> 3) != 7) wrmv(r); break; }
            case 0x02: case 0x0A: case 0x12: case 0x1A: case 0x22: case 0x2A: case 0x32: case 0x3A: {
                decode_modrm(); u8 r = (u8)alu(op >> 3, getr8(reg_), rm8(), 8); if ((op >> 3) != 7) setr8(reg_, r); break; }
            case 0x03: case 0x0B: case 0x13: case 0x1B: case 0x23: case 0x2B: case 0x33: case 0x3B: {
                decode_modrm(); u32 r = alu(op >> 3, getrv(reg_), rmv(), VBITS); if ((op >> 3) != 7) setrv(reg_, r); break; }
            case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C: {
                u8 r = (u8)alu(op >> 3, (u8)R[EAX], f8(), 8); if ((op >> 3) != 7) setr8(0, r); break; }
            case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D: {
                u32 r = alu(op >> 3, getrv(EAX), fimmv(), VBITS); if ((op >> 3) != 7) setrv(EAX, r); break; }
            case 0x06: case 0x0E: case 0x16: case 0x1E: push32(0x23); break;
            case 0x07: case 0x17: case 0x1F: pop32(); break;
            case 0x0F: op0f(); break;
            case 0x27: case 0x2F: case 0x37: case 0x3F: cpu_halt("BCD op %02x", op); break;

            case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
                setrv(op & 7, inc_dec(getrv(op & 7), 0, VBITS)); break;
            case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
                setrv(op & 7, inc_dec(getrv(op & 7), 1, VBITS)); break;
            case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
                if (opsz16) { R[ESP] -= 2; wr16(R[ESP], (u16)R[op & 7]); } else push32(R[op & 7]); break;
            case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
                if (opsz16) { u16 v = rd16(R[ESP]); R[ESP] += 2; setr16(op & 7, v); } else { u32 v = pop32(); R[op & 7] = v; } break;
            case 0x60: { u32 sp = R[ESP]; for (int i = 0; i < 8; i++) push32(i == ESP ? sp : R[i]); break; }
            case 0x61: { for (int i = 7; i >= 0; i--) { u32 v = pop32(); if (i != ESP) R[i] = v; } break; }
            case 0x68: if (opsz16) { R[ESP] -= 2; wr16(R[ESP], f16()); } else push32(f32()); break;
            case 0x6A: { u32 v = (u32)(s32)(s8)f8(); if (opsz16) { R[ESP] -= 2; wr16(R[ESP], (u16)v); } else push32(v); break; }
            case 0x69: case 0x6B: {
                decode_modrm();
                s32 imm = op == 0x6B ? (s8)f8() : (opsz16 ? (s16)f16() : (s32)f32());
                if (opsz16) { s32 r = (s32)(s16)rm16() * imm; setr16(reg_, (u16)r); int ov = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
                else { s64 r = (s64)(s32)rm32() * imm; R[reg_] = (u32)r; int ov = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
                break; }
            case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
            case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
                s8 d = (s8)f8(); if (cond(op & 15)) C.eip += d; break; }
            case 0x80: case 0x82: { decode_modrm(); u8 r = (u8)alu(reg_, rm8(), f8(), 8); if (reg_ != 7) wrm8(r); break; }
            case 0x81: { decode_modrm(); u32 imm = fimmv(); u32 r = alu(reg_, rmv(), imm, VBITS); if (reg_ != 7) wrmv(r); break; }
            case 0x83: { decode_modrm(); u32 imm = (u32)(s32)(s8)f8(); u32 r = alu(reg_, rmv(), imm, VBITS); if (reg_ != 7) wrmv(r); break; }
            case 0x84: decode_modrm(); alu(4, rm8(), getr8(reg_), 8); break;
            case 0x85: decode_modrm(); alu(4, rmv(), getrv(reg_), VBITS); break;
            case 0x86: { decode_modrm(); u8 a = rm8(); wrm8(getr8(reg_)); setr8(reg_, a); break; }
            case 0x87: { decode_modrm(); u32 a = rmv(); wrmv(getrv(reg_)); setrv(reg_, a); break; }
            case 0x88: decode_modrm(); wrm8(getr8(reg_)); break;
            case 0x89: decode_modrm(); wrmv(getrv(reg_)); break;
            case 0x8A: decode_modrm(); setr8(reg_, rm8()); break;
            case 0x8B: decode_modrm(); setrv(reg_, rmv()); break;
            case 0x8C: decode_modrm(); wrm16(reg_ == 4 ? 0x3b : 0x23); break;  /* mov r/m, sreg */
            case 0x8D: decode_modrm(); setrv(reg_, ea - seg_base); break;
            case 0x8E: decode_modrm(); break;   /* mov sreg, r/m : ignore */
            case 0x8F: { u32 v = opsz16 ? rd16(R[ESP]) : rd32(R[ESP]); R[ESP] += opsz16 ? 2 : 4; decode_modrm(); wrmv(v); break; }
            case 0x90: break;
            case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
                u32 a = getrv(EAX); setrv(EAX, getrv(op & 7)); setrv(op & 7, a); break; }
            case 0x98: if (opsz16) setr16(EAX, (u16)(s16)(s8)R[EAX]); else R[EAX] = (u32)(s32)(s16)R[EAX]; break;
            case 0x99: if (opsz16) setr16(EDX, (R[EAX] & 0x8000) ? 0xffff : 0); else R[EDX] = (R[EAX] & 0x80000000u) ? 0xffffffffu : 0; break;
            case 0x9B: break; /* fwait */
            case 0x9C: push32((C.flags & 0x200fd5) | 0x202); break;
            case 0x9D: C.flags = (pop32() & 0x200fd5) | 0x202; break;
            case 0x9E: C.flags = (C.flags & ~0xd5u) | ((R[EAX] >> 8) & 0xd5); break;
            case 0x9F: setr8(4, (u8)((C.flags & 0xd5) | 2)); break;
            case 0xA0: setr8(0, rd8(seg_base + f32())); break;
            case 0xA1: { u32 a = seg_base + f32(); setrv(EAX, opsz16 ? rd16(a) : rd32(a)); break; }
            case 0xA2: wr8(seg_base + f32(), (u8)R[EAX]); break;
            case 0xA3: { u32 a = seg_base + f32(); if (opsz16) wr16(a, (u16)R[EAX]); else wr32(a, R[EAX]); break; }
            case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
                string_op(op); break;
            case 0xA8: alu(4, (u8)R[EAX], f8(), 8); break;
            case 0xA9: alu(4, getrv(EAX), fimmv(), VBITS); break;
            case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: setr8(op & 7, f8()); break;
            case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: setrv(op & 7, fimmv()); break;
            case 0xC0: { decode_modrm(); u8 c = f8(); wrm8((u8)shift(reg_, rm8(), c, 8)); break; }
            case 0xC1: { decode_modrm(); u8 c = f8(); wrmv(shift(reg_, rmv(), c, VBITS)); break; }
            case 0xC2: { u16 n = f16(); C.eip = pop32(); R[ESP] += n; break; }
            case 0xC3: C.eip = pop32(); break;
            case 0xC6: decode_modrm(); wrm8(f8()); break;
            case 0xC7: decode_modrm(); wrmv(fimmv()); break;
            case 0xC8: { u16 sz = f16(); u8 lvl = f8(); push32(R[EBP]); u32 fp = R[ESP];
                for (int i = 1; i < lvl; i++) { R[EBP] -= 4; push32(rd32(R[EBP])); }
                if (lvl) push32(fp);
                R[EBP] = fp; R[ESP] -= sz; break; }
            case 0xC9: R[ESP] = R[EBP]; R[EBP] = pop32(); break;
            case 0xCC: cpu_halt("INT3"); break;
            case 0xCD: { u8 n = f8(); cpu_halt("INT %02x", n); break; }
            case 0xD0: decode_modrm(); wrm8((u8)shift(reg_, rm8(), 1, 8)); break;
            case 0xD1: decode_modrm(); wrmv(shift(reg_, rmv(), 1, VBITS)); break;
            case 0xD2: decode_modrm(); wrm8((u8)shift(reg_, rm8(), R[ECX] & 0xff, 8)); break;
            case 0xD3: decode_modrm(); wrmv(shift(reg_, rmv(), R[ECX] & 0xff, VBITS)); break;
            case 0xD7: setr8(0, rd8(seg_base + R[EBX] + (R[EAX] & 0xff))); break;
            case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: if (!x87_fast(op)) x87_slow(op); break;
            case 0xE0: case 0xE1: case 0xE2: { s8 d = (s8)f8(); R[ECX]--; int z = (C.flags & F_ZF) != 0;
                int take = R[ECX] != 0 && (op == 0xE2 || (op == 0xE1 && z) || (op == 0xE0 && !z));
                if (take) C.eip += d; break; }
            case 0xE3: { s8 d = (s8)f8(); if (!R[ECX]) C.eip += d; break; }
            case 0xE8: { s32 d = (s32)f32(); push32(C.eip); C.eip += d; break; }
            case 0xE9: { s32 d = (s32)f32(); C.eip += d; break; }
            case 0xEB: { s8 d = (s8)f8(); C.eip += d; break; }
            case 0xF1: { u16 id = f16(); hle_dispatch(id); break; }
            case 0xF4: cpu_halt("HLT"); break;
            case 0xF5: C.flags ^= F_CF; break;
            case 0xF6: { decode_modrm(); u8 v = rm8();
                switch (reg_) {
                case 0: case 1: alu(4, v, f8(), 8); break;
                case 2: wrm8(~v); break;
                case 3: { u8 r = (u8)alu(5, 0, v, 8); wrm8(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; break; }
                case 4: { u16 r = (u16)((u8)R[EAX] * v); setr16(EAX, r); int h = (r >> 8) != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                case 5: { s16 r = (s16)((s8)R[EAX] * (s8)v); setr16(EAX, (u16)r); int h = r != (s8)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                case 6: { if (!v) { cpu_halt("div by zero"); break; } u16 a = (u16)R[EAX]; u16 q = a / v; if (q > 0xff) { cpu_halt("div overflow"); break; } setr8(0, (u8)q); setr8(4, (u8)(a % v)); break; }
                case 7: { if (!v) { cpu_halt("idiv by zero"); break; } s16 a = (s16)R[EAX]; s16 q = a / (s8)v; setr8(0, (u8)q); setr8(4, (u8)(a % (s8)v)); break; }
                }
                break; }
            case 0xF7: { decode_modrm();
                if (opsz16) {
                    u16 v = rm16();
                    switch (reg_) {
                    case 0: case 1: alu(4, v, f16(), 16); break;
                    case 2: wrm16(~v); break;
                    case 3: { u16 r = (u16)alu(5, 0, v, 16); wrm16(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; break; }
                    case 4: { u32 r = (u32)(u16)R[EAX] * v; setr16(EAX, (u16)r); setr16(EDX, (u16)(r >> 16)); int h = (r >> 16) != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                    case 5: { s32 r = (s32)(s16)R[EAX] * (s16)v; setr16(EAX, (u16)r); setr16(EDX, (u16)(r >> 16)); int h = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                    case 6: { if (!v) { cpu_halt("div0"); break; } u32 a = ((R[EDX] & 0xffff) << 16) | (R[EAX] & 0xffff); setr16(EAX, (u16)(a / v)); setr16(EDX, (u16)(a % v)); break; }
                    case 7: { if (!v) { cpu_halt("idiv0"); break; } s32 a = (s32)(((R[EDX] & 0xffff) << 16) | (R[EAX] & 0xffff)); setr16(EAX, (u16)(a / (s16)v)); setr16(EDX, (u16)(a % (s16)v)); break; }
                    }
                } else {
                    u32 v = rm32();
                    switch (reg_) {
                    case 0: case 1: alu(4, v, f32(), 32); break;
                    case 2: wrm32(~v); break;
                    case 3: { u32 r = alu(5, 0, v, 32); wrm32(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; break; }
                    case 4: { u64 r = (u64)R[EAX] * v; R[EAX] = (u32)r; R[EDX] = (u32)(r >> 32); int h = R[EDX] != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                    case 5: { s64 r = (s64)(s32)R[EAX] * (s32)v; R[EAX] = (u32)r; R[EDX] = (u32)((u64)r >> 32); int h = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); break; }
                    case 6: { if (!v) { cpu_halt("div0 32"); break; } u64 a = ((u64)R[EDX] << 32) | R[EAX]; u64 q = a / v; if (q > 0xffffffffu) { cpu_halt("div ovf"); break; } R[EAX] = (u32)q; R[EDX] = (u32)(a % v); break; }
                    case 7: { if (!v) { cpu_halt("idiv0 32"); break; } s64 a = (s64)(((u64)R[EDX] << 32) | R[EAX]); s64 q = a / (s32)v; R[EAX] = (u32)q; R[EDX] = (u32)(a % (s32)v); break; }
                    }
                }
                break; }
            case 0xF8: C.flags &= ~F_CF; break;
            case 0xF9: C.flags |= F_CF; break;
            case 0xFA: case 0xFB: break;
            case 0xFC: C.flags &= ~F_DF; break;
            case 0xFD: C.flags |= F_DF; break;
            case 0xFE: { decode_modrm();
                if (reg_ == 0) wrm8((u8)inc_dec(rm8(), 0, 8));
                else if (reg_ == 1) wrm8((u8)inc_dec(rm8(), 1, 8));
                else cpu_halt("FE /%d", reg_);
                break; }
            case 0xFF: { decode_modrm();
                switch (reg_) {
                case 0: wrmv(inc_dec(rmv(), 0, VBITS)); break;
                case 1: wrmv(inc_dec(rmv(), 1, VBITS)); break;
                case 2: { u32 t = rm32(); push32(C.eip); C.eip = t; break; }
                case 4: C.eip = rm32(); break;
                case 6: push32(rmv()); break;
                default: cpu_halt("FF /%d", reg_);
                }
                break; }
            default:
                cpu_halt("unimplemented opcode %02x", op);
            }
}

void cpu_backtrace(const char *why) {
    char b[2048]; int n = 0; b[0] = 0; u32 bp = C.r[EBP];
    for (int i = 0; i < 24 && bp > 0x1000 && bp < MEM_SIZE - 8; i++) { n += snprintf(b + n, sizeof b - n, "%s ", mod_describe(rd32(bp + 4))); u32 nb = rd32(bp); if (nb <= bp || n > 1900) break; bp = nb; }
    emu_log("%s: %s", why, b);
}
/* ---------------- IR cache interpreter ----------------
   Decoded basic blocks (x86dec.h, shared with the JIT) cached by entry eip.
   Common instructions execute directly from the decoded form; anything else
   falls back to step() for that one instruction.  A block's raw bytes are
   snapshotted and memcmp-validated on every entry, so self-modifying code,
   E9 hook patches (ddraw/hotfix), state loads and restarts can never run
   stale decodings: a mismatch rebuilds the block.  Stores into the block
   being executed (wrm8/16/32 watch) end the block early. */
#define IR_BUCKETS 16384
#define IR_MAXBLK 32768
#define IR_MAXINS 64
typedef struct IrBlk { u32 eip; u16 n, len; u8 *bytes; u64 tail_mask; I *ins; struct IrBlk *next; } IrBlk;
static IrBlk *ir_tab[IR_BUCKETS];
static int ir_nblk;
static struct IrBlk *ir_last;

void ir_flush(void) {
    for (int i = 0; i < IR_BUCKETS; i++) {
        IrBlk *b = ir_tab[i];
        while (b) { IrBlk *nx = b->next; free(b->bytes); free(b->ins); free(b); b = nx; }
        ir_tab[i] = NULL;
    }
    ir_nblk = 0;
    ir_last = NULL;
}

static int ir_build(IrBlk *b, u32 eip) {
    I tmp[IR_MAXINS]; int n = 0; u32 p = eip;
    while (n < IR_MAXINS) {
        if (p < 0x10000 || p > MEM_SIZE - 32) break;
        if (!decode(p, &tmp[n]) || !tmp[n].len) break;
        I *x = &tmp[n]; n++; p += x->len;
        if (x->kind != K_NONE || x->end) break;
        if (x->op >= 0xA4 && x->op <= 0xAF && (x->op & 0xF8) != 0xA8) break; /* string ops: rep runs long */
        if (p - eip > 512) break;
    }
    if (!n) return 0;
    free(b->bytes); free(b->ins);
    b->eip = eip; b->n = (u16)n; b->len = (u16)(p - eip);
    b->bytes = calloc(1, (b->len + 7) & ~7u); memcpy(b->bytes, M + eip, b->len);
    b->tail_mask = (b->len & 7) ? (~0ull >> (64 - 8 * (b->len & 7))) : ~0ull;
    b->ins = malloc(sizeof(I) * n); memcpy(b->ins, tmp, sizeof(I) * n);
    return 1;
}

static inline int ir_match(IrBlk *b) {
    /* inlined u64-chunk compare; libc memcmp call overhead ate the gains */
    const u64 *want = (const u64 *)b->bytes, *got = (const u64 *)(M + b->eip);
    int chunks = (b->len + 7) >> 3;
    for (int i = 0; i < chunks - 1; i++) if (want[i] != got[i]) return 0;
    return ((want[chunks - 1] ^ got[chunks - 1]) & b->tail_mask) == 0;
}
static IrBlk *ir_lookup(u32 eip) {
    if (eip < 0x10000 || eip > MEM_SIZE - 32) return NULL;
    if (ir_last && ir_last->eip == eip && ir_match(ir_last)) return ir_last;
    IrBlk **pp = &ir_tab[(eip ^ (eip >> 12)) & (IR_BUCKETS - 1)];
    for (IrBlk *b = *pp; b; b = b->next) {
        if (b->eip != eip) continue;
        if (ir_match(b)) { ir_last = b; return b; }
        if (!ir_build(b, eip)) { ir_last = NULL; return NULL; }
        ir_last = b; return b;   /* code changed under us: re-decoded */
    }
    if (ir_nblk >= IR_MAXBLK) ir_flush();
    IrBlk *b = calloc(1, sizeof *b);
    if (!ir_build(b, eip)) { free(b); return NULL; }
    b->next = *pp; *pp = b; ir_nblk++;
    ir_last = b;
    return b;
}

/* execute one decoded instruction; 1 = done (C.eip set), 0 = use step() */
static inline __attribute__((always_inline)) int ir_exec_one(I *x) {
    u8 op = x->op;
    seg_base = x->seg ? C.fs_base : 0; opsz16 = x->opsz16; rep = x->rep;
    mod_ = x->mod; reg_ = x->reg; rm_ = x->rm;
    ea = (u32)x->disp + seg_base;
    if (x->base >= 0) ea += R[x->base];
    if (x->index >= 0) ea += R[x->index] << x->scale;
    cpu_last_eip = x->eip;
    C.eip = x->eip + x->len;
    if (x->two) {
        u8 o2 = x->op2;
        if (o2 >= 0x80 && o2 <= 0x8F) { if (cond(o2 & 15)) C.eip = x->target; return 1; }
        if (o2 >= 0x90 && o2 <= 0x9F) { wrm8(cond(o2 & 15) ? 1 : 0); return 1; }
        if (o2 >= 0x40 && o2 <= 0x4F) { u32 v = rmv(); if (cond(o2 & 15)) setrv(reg_, v); return 1; }
        if (o2 >= 0xC8 && o2 <= 0xCF) { u32 v = R[o2 & 7]; R[o2 & 7] = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24); return 1; }
        switch (o2) {
        case 0xB6: setrv(reg_, rm8()); return 1;
        case 0xB7: setrv(reg_, rm16()); return 1;
        case 0xBE: setrv(reg_, (u32)(s32)(s8)rm8()); return 1;
        case 0xBF: setrv(reg_, (u32)(s32)(s16)rm16()); return 1;
        case 0xAF:
            if (opsz16) { s32 r = (s32)(s16)rm16() * (s32)(s16)getr16(reg_); setr16(reg_, (u16)r); int ov = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
            else { s64 r = (s64)(s32)rm32() * (s64)(s32)R[reg_]; R[reg_] = (u32)r; int ov = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
            return 1;
        case 0xBC: case 0xBD: { u32 v = rmv();
            if (!v) { C.flags |= F_ZF; return 1; }
            C.flags &= ~F_ZF;
            setrv(reg_, (u32)(o2 == 0xBC ? __builtin_ctz(v) : 31 - __builtin_clz(v)));
            return 1; }
        case 0xC0: { u8 a = rm8(), b = getr8(reg_); u8 r = (u8)alu(0, a, b, 8); setr8(reg_, a); wrm8(r); return 1; }
        case 0xC1: { u32 a = rmv(), b = getrv(reg_); u32 r = alu(0, a, b, VBITS); setrv(reg_, a); wrmv(r); return 1; }
        case 0xB0: { u8 d = rm8(); alu(7, (u8)R[EAX], d, 8); if (C.flags & F_ZF) wrm8(getr8(reg_)); else setr8(0, d); return 1; }
        case 0xB1: { u32 d = rmv(); alu(7, getrv(EAX), d, VBITS); if (C.flags & F_ZF) wrmv(getrv(reg_)); else setrv(EAX, d); return 1; }
        case 0xA2:
            if (R[EAX] == 0) { R[EAX] = 1; R[EBX] = 0x756e6547; R[EDX] = 0x49656e69; R[ECX] = 0x6c65746e; }
            else { R[EAX] = 0x543; R[EBX] = 0; R[ECX] = 0; R[EDX] = 0x808001; }
            return 1;
        case 0x31: { u64 t = cpu_icount; R[EAX] = (u32)t; R[EDX] = (u32)(t >> 32); return 1; }
        case 0x1F: return 1;
        default: return 0;
        }
    }
    if (op < 0x40 && (op & 7) < 6) {
        int aop = op >> 3;
        switch (op & 7) {
        case 0: { u8 r = (u8)alu(aop, rm8(), getr8(reg_), 8); if (aop != 7) wrm8(r); return 1; }
        case 1: { u32 r = alu(aop, rmv(), getrv(reg_), VBITS); if (aop != 7) wrmv(r); return 1; }
        case 2: { u8 r = (u8)alu(aop, getr8(reg_), rm8(), 8); if (aop != 7) setr8(reg_, r); return 1; }
        case 3: { u32 r = alu(aop, getrv(reg_), rmv(), VBITS); if (aop != 7) setrv(reg_, r); return 1; }
        case 4: { u8 r = (u8)alu(aop, (u8)R[EAX], (u8)x->imm, 8); if (aop != 7) setr8(0, r); return 1; }
        default: { u32 r = alu(aop, getrv(EAX), x->imm, VBITS); if (aop != 7) setrv(EAX, r); return 1; }
        }
    }
    switch (op) {
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        setrv(op & 7, inc_dec(getrv(op & 7), 0, VBITS)); return 1;
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        setrv(op & 7, inc_dec(getrv(op & 7), 1, VBITS)); return 1;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        if (opsz16) { R[ESP] -= 2; wr16(R[ESP], (u16)R[op & 7]); } else push32(R[op & 7]); return 1;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (opsz16) { u16 v = rd16(R[ESP]); R[ESP] += 2; setr16(op & 7, v); } else R[op & 7] = pop32(); return 1;
    case 0x60: { u32 sp = R[ESP]; for (int i = 0; i < 8; i++) push32(i == ESP ? sp : R[i]); return 1; }
    case 0x61: { for (int i = 7; i >= 0; i--) { u32 v = pop32(); if (i != ESP) R[i] = v; } return 1; }
    case 0x68: if (opsz16) { R[ESP] -= 2; wr16(R[ESP], (u16)x->imm); } else push32(x->imm); return 1;
    case 0x6A: if (opsz16) { R[ESP] -= 2; wr16(R[ESP], (u16)x->imm); } else push32(x->imm); return 1;
    case 0x69: case 0x6B:
        if (opsz16) { s32 r = (s32)(s16)rm16() * (s32)x->imm; setr16(reg_, (u16)r); int ov = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
        else { s64 r = (s64)(s32)rm32() * (s32)x->imm; R[reg_] = (u32)r; int ov = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (ov ? F_CF | F_OF : 0); }
        return 1;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
        if (cond(op & 15)) C.eip = x->target; return 1;
    case 0x80: case 0x82: { u8 r = (u8)alu(reg_, rm8(), (u8)x->imm, 8); if (reg_ != 7) wrm8(r); return 1; }
    case 0x81: case 0x83: { u32 r = alu(reg_, rmv(), x->imm, VBITS); if (reg_ != 7) wrmv(r); return 1; }
    case 0x84: alu(4, rm8(), getr8(reg_), 8); return 1;
    case 0x85: alu(4, rmv(), getrv(reg_), VBITS); return 1;
    case 0x86: { u8 a = rm8(); wrm8(getr8(reg_)); setr8(reg_, a); return 1; }
    case 0x87: { u32 a = rmv(); wrmv(getrv(reg_)); setrv(reg_, a); return 1; }
    case 0x88: wrm8(getr8(reg_)); return 1;
    case 0x89: wrmv(getrv(reg_)); return 1;
    case 0x8A: setr8(reg_, rm8()); return 1;
    case 0x8B: setrv(reg_, rmv()); return 1;
    case 0x8C: wrm16(reg_ == 4 ? 0x3b : 0x23); return 1;
    case 0x8D: setrv(reg_, ea - seg_base); return 1;
    case 0x8E: return 1;
    case 0x90: return 1;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
        u32 a = getrv(EAX); setrv(EAX, getrv(op & 7)); setrv(op & 7, a); return 1; }
    case 0x98: if (opsz16) setr16(EAX, (u16)(s16)(s8)R[EAX]); else R[EAX] = (u32)(s32)(s16)R[EAX]; return 1;
    case 0x99: if (opsz16) setr16(EDX, (R[EAX] & 0x8000) ? 0xffff : 0); else R[EDX] = (R[EAX] & 0x80000000u) ? 0xffffffffu : 0; return 1;
    case 0x9B: return 1;
    case 0x9C: push32((C.flags & 0x200fd5) | 0x202); return 1;
    case 0x9D: C.flags = (pop32() & 0x200fd5) | 0x202; return 1;
    case 0x9E: C.flags = (C.flags & ~0xd5u) | ((R[EAX] >> 8) & 0xd5); return 1;
    case 0x9F: setr8(4, (u8)((C.flags & 0xd5) | 2)); return 1;
    case 0xA0: setr8(0, rd8(ea)); return 1;
    case 0xA1: setrv(EAX, opsz16 ? rd16(ea) : rd32(ea)); return 1;
    case 0xA2: wr8(ea, (u8)R[EAX]); if (ea >= ir_wlo && ea < ir_whi) ir_dirty = 1; return 1;
    case 0xA3: if (opsz16) wr16(ea, (u16)R[EAX]); else wr32(ea, R[EAX]); if (ea >= ir_wlo && ea < ir_whi) ir_dirty = 1; return 1;
    case 0xA8: alu(4, (u8)R[EAX], (u8)x->imm, 8); return 1;
    case 0xA9: alu(4, getrv(EAX), x->imm, VBITS); return 1;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        setr8(op & 7, (u8)x->imm); return 1;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        setrv(op & 7, x->imm); return 1;
    case 0xC0: wrm8((u8)shift(reg_, rm8(), x->imm, 8)); return 1;
    case 0xC1: wrmv(shift(reg_, rmv(), x->imm, VBITS)); return 1;
    case 0xC2: C.eip = pop32(); R[ESP] += x->imm; return 1;
    case 0xC3: C.eip = pop32(); return 1;
    case 0xC6: wrm8((u8)x->imm); return 1;
    case 0xC7: wrmv(x->imm); return 1;
    case 0xC9: R[ESP] = R[EBP]; R[EBP] = pop32(); return 1;
    case 0xD0: wrm8((u8)shift(reg_, rm8(), 1, 8)); return 1;
    case 0xD1: wrmv(shift(reg_, rmv(), 1, VBITS)); return 1;
    case 0xD2: wrm8((u8)shift(reg_, rm8(), R[ECX] & 0xff, 8)); return 1;
    case 0xD3: wrmv(shift(reg_, rmv(), R[ECX] & 0xff, VBITS)); return 1;
    case 0xD7: setr8(0, rd8(seg_base + R[EBX] + (R[EAX] & 0xff))); return 1;
    case 0xE0: case 0xE1: case 0xE2: { R[ECX]--; int z = (C.flags & F_ZF) != 0;
        if (R[ECX] != 0 && (op == 0xE2 || (op == 0xE1 && z) || (op == 0xE0 && !z))) C.eip = x->eip + x->len + (s32)x->imm;
        return 1; }
    case 0xE3: if (!R[ECX]) C.eip = x->target; return 1;
    case 0xE8: push32(C.eip); C.eip = x->target; return 1;
    case 0xE9: case 0xEB: C.eip = x->target; return 1;
    case 0xF5: C.flags ^= F_CF; return 1;
    case 0xF6: { u8 v = rm8();
        switch (reg_) {
        case 0: case 1: alu(4, v, (u8)x->imm, 8); return 1;
        case 2: wrm8(~v); return 1;
        case 3: { u8 r = (u8)alu(5, 0, v, 8); wrm8(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; return 1; }
        case 4: { u16 r = (u16)((u8)R[EAX] * v); setr16(EAX, r); int h = (r >> 8) != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
        case 5: { s16 r = (s16)((s8)R[EAX] * (s8)v); setr16(EAX, (u16)r); int h = r != (s8)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
        case 6: { if (!v) { cpu_halt("div by zero"); return 1; } u16 a = (u16)R[EAX]; u16 q = a / v; if (q > 0xff) { cpu_halt("div overflow"); return 1; } setr8(0, (u8)q); setr8(4, (u8)(a % v)); return 1; }
        case 7: { if (!v) { cpu_halt("idiv by zero"); return 1; } s16 a = (s16)R[EAX]; s16 q = a / (s8)v; setr8(0, (u8)q); setr8(4, (u8)(a % (s8)v)); return 1; }
        }
        return 0; }
    case 0xF7:
        if (opsz16) { u16 v = rm16();
            switch (reg_) {
            case 0: case 1: alu(4, v, (u16)x->imm, 16); return 1;
            case 2: wrm16(~v); return 1;
            case 3: { u16 r = (u16)alu(5, 0, v, 16); wrm16(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; return 1; }
            case 4: { u32 r = (u32)(u16)R[EAX] * v; setr16(EAX, (u16)r); setr16(EDX, (u16)(r >> 16)); int h = (r >> 16) != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
            case 5: { s32 r = (s32)(s16)R[EAX] * (s16)v; setr16(EAX, (u16)r); setr16(EDX, (u16)(r >> 16)); int h = r != (s16)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
            case 6: { if (!v) { cpu_halt("div0"); return 1; } u32 a = ((R[EDX] & 0xffff) << 16) | (R[EAX] & 0xffff); setr16(EAX, (u16)(a / v)); setr16(EDX, (u16)(a % v)); return 1; }
            case 7: { if (!v) { cpu_halt("idiv0"); return 1; } s32 a = (s32)(((R[EDX] & 0xffff) << 16) | (R[EAX] & 0xffff)); setr16(EAX, (u16)(a / (s16)v)); setr16(EDX, (u16)(a % (s16)v)); return 1; }
            }
        } else { u32 v = rm32();
            switch (reg_) {
            case 0: case 1: alu(4, v, x->imm, 32); return 1;
            case 2: wrm32(~v); return 1;
            case 3: { u32 r = alu(5, 0, v, 32); wrm32(r); if (v) C.flags |= F_CF; else C.flags &= ~F_CF; return 1; }
            case 4: { u64 r = (u64)R[EAX] * v; R[EAX] = (u32)r; R[EDX] = (u32)(r >> 32); int h = R[EDX] != 0; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
            case 5: { s64 r = (s64)(s32)R[EAX] * (s32)v; R[EAX] = (u32)r; R[EDX] = (u32)((u64)r >> 32); int h = r != (s32)r; C.flags = (C.flags & ~(F_CF | F_OF)) | (h ? F_CF | F_OF : 0); return 1; }
            case 6: { if (!v) { cpu_halt("div0 32"); return 1; } u64 a = ((u64)R[EDX] << 32) | R[EAX]; u64 q = a / v; if (q > 0xffffffffu) { cpu_halt("div ovf"); return 1; } R[EAX] = (u32)q; R[EDX] = (u32)(a % v); return 1; }
            case 7: { if (!v) { cpu_halt("idiv0 32"); return 1; } s64 a = (s64)(((u64)R[EDX] << 32) | R[EAX]); s64 q = a / (s32)v; R[EAX] = (u32)q; R[EDX] = (u32)(a % (s32)v); return 1; }
            }
        }
        return 0;
    case 0xF8: C.flags &= ~F_CF; return 1;
    case 0xF9: C.flags |= F_CF; return 1;
    case 0xFA: case 0xFB: return 1;
    case 0xFC: C.flags &= ~F_DF; return 1;
    case 0xFD: C.flags |= F_DF; return 1;
    case 0xFE:
        if (reg_ == 0) { wrm8((u8)inc_dec(rm8(), 0, 8)); return 1; }
        if (reg_ == 1) { wrm8((u8)inc_dec(rm8(), 1, 8)); return 1; }
        return 0;
    case 0xFF:
        switch (reg_) {
        case 0: wrmv(inc_dec(rmv(), 0, VBITS)); return 1;
        case 1: wrmv(inc_dec(rmv(), 1, VBITS)); return 1;
        case 2: { u32 t = rm32(); push32(C.eip); C.eip = t; return 1; }
        case 4: C.eip = rm32(); return 1;
        case 6: push32(rmv()); return 1;
        default: return 0;
        }
    default: return 0;
    }
}

static int ir_exec(IrBlk *b) {
    u32 save_lo = ir_wlo, save_hi = ir_whi; int save_dirty = ir_dirty;
    ir_wlo = b->eip; ir_whi = b->eip + b->len; ir_dirty = 0;
    int done = 0;
    for (int i = 0; i < b->n; i++) {
        I *x = &b->ins[i];
        if (!ir_exec_one(x)) {
            C.eip = x->eip;
            step();
            done++;
            if (C.eip != x->eip + x->len || cpu_stop || ir_dirty) break;
            continue;
        }
        done++;
        if (ir_dirty || cpu_halted) break;
    }
    ir_wlo = save_lo; ir_whi = save_hi; ir_dirty = save_dirty;
    return done;
}

void interp_one(void) { flags_sync(); step(); }

static void interp_exec(void) {
    flags_sync();
#ifdef ZW_WATCH
    static u32 wa, wv; static u32 le; extern int det_n; if (!wa) { wa = getenv("ZW_WATCHA") ? (u32)strtoul(getenv("ZW_WATCHA"), 0, 16) : 4; }
    while (!cpu_stop) for (int n = 0; n < 2048 && !cpu_stop; n++) { le = C.eip; step(); u32 v; memcpy(&v, M + wa, 4); if (v != wv) { if ((v ^ wv) & ~0u) emu_log("W f%d %08x->%08x at %08x ret %08x", det_n, wv, v, le, rd32(C.r[EBP] + 4)); wv = v; } }
#endif
    static int use_ir = -1;
    /* IR cache measured slower than the optimized step() loop on the
       host (see perf report); keep it opt-in for on-device A/B. */
    if (use_ir < 0) use_ir = getenv("ARC_IR") != NULL;
    while (!cpu_stop) {
        /* icount is batched per block/chunk (RDTSC reads it; a chunk of
           staleness is timing-only).  The trace ring keeps block/chunk-entry
           eips, which is what halt diagnostics use. */
        if (use_ir) {
            for (int n = 0; n < 2048 && !cpu_stop; ) {
                trace_ring[trace_pos++ & 255] = C.eip;
                IrBlk *b = ir_lookup(C.eip);
                if (b) { int d = ir_exec(b); cpu_icount += (u64)d; n += d; }
                else { step(); cpu_icount++; n++; }
            }
        } else {
            trace_ring[trace_pos++ & 255] = C.eip;
            int n = 0;
            for (; n < 2048 && !cpu_stop; n++) step();
            cpu_icount += (u64)n;
        }
    }
}
extern void jit_exec(void);
void cpu_exec(void) {
    cpu_stop = 0;
    if (cpu_halted) return;
#if defined(__aarch64__)
    if (cpu_use_jit) { jit_exec(); return; }
#endif
    interp_exec();
}