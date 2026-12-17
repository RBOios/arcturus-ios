/* x86 instruction decoder shared by the ARM64 JIT and the interpreter IR cache.
   Decodes one instruction at a guest eip into I: opcode, modrm parts, base/index/
   scale/disp, immediates, branch target, and flag read/write summary for the JIT.
   Lengths match cpu.c step() consumption for every opcode step() implements;
   anything else decodes as K_OTHER with len 1 and the interpreter falls back. */
#pragma once
#include "emu.h"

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
