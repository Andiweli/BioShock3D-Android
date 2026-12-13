/*
 * ARMv5TE interpreter (ARM + Thumb). Guest address == host address.
 */
#include "cpu.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

int cpu_trace = 0;
uint32_t cpu_unaligned_count = 0;

static uint32_t g_trap_lo = 0, g_trap_hi = 0;
static CpuTrapFn g_trap_fn = 0;

void cpu_set_trap(uint32_t lo, uint32_t hi, CpuTrapFn fn)
{
    g_trap_lo = lo; g_trap_hi = hi; g_trap_fn = fn;
}

void cpu_init(Cpu *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
}

/* Accesses to the lowest 64 KB (NULL pointer + offset) hit a dummy page:
 * the original handsets had no memory protection and the game relies on it. */
static uint8_t g_lowpage[0x10000 + 16];
uint32_t cpu_lowpage_hits;
static inline uint8_t *PTR(uint32_t a)
{
    if (a < 0x10000u) { cpu_lowpage_hits++; return g_lowpage + a; }
    return (uint8_t *)(uintptr_t)a;
}

static inline uint32_t ror32(uint32_t v, uint32_t r)
{
    r &= 31;
    return r ? (v >> r) | (v << (32 - r)) : v;
}

#ifdef CPU_HISTORY
uint32_t cpu_watch_lo, cpu_watch_hi, cpu_cur_pc, cpu_bp, cpu_bp_r0, cpu_bp2, cpu_bp3;
void cpu_bp3_hit(Cpu *c);
void cpu_bp2_hit(uint32_t lr, uint32_t r1);
void cpu_watch_hit(uint32_t a);
#define WATCH(a) do { if ((a) - cpu_watch_lo < cpu_watch_hi - cpu_watch_lo) cpu_watch_hit(a); } while (0)
#else
#define WATCH(a)
#endif
static inline uint32_t ld32(uint32_t a)
{
    WATCH(a);
    uint32_t v;
    if (a & 3) {
        /* ARMv5 semantics: aligned load, rotated */
        cpu_unaligned_count++;
        memcpy(&v, PTR(a & ~3u), 4);
        return ror32(v, (a & 3) * 8);
    }
    memcpy(&v, PTR(a), 4);
    return v;
}
static inline uint32_t ld32a(uint32_t a) { WATCH(a); uint32_t v; memcpy(&v, PTR(a & ~3u), 4); return v; }
static inline void st32(uint32_t a, uint32_t v) { memcpy(PTR(a & ~3u), &v, 4); }
static inline uint32_t ld16(uint32_t a) { uint16_t v; memcpy(&v, PTR(a & ~1u), 2); return v; }
static inline void st16(uint32_t a, uint32_t v) { uint16_t h = (uint16_t)v; memcpy(PTR(a & ~1u), &h, 2); }
static inline uint32_t ld8(uint32_t a) { return *PTR(a); }
static inline void st8(uint32_t a, uint32_t v) { *PTR(a) = (uint8_t)v; }

static inline int cond_ok(Cpu *c, uint32_t cond)
{
    switch (cond) {
    case 0: return c->z;
    case 1: return !c->z;
    case 2: return c->c;
    case 3: return !c->c;
    case 4: return c->n;
    case 5: return !c->n;
    case 6: return c->v;
    case 7: return !c->v;
    case 8: return c->c && !c->z;
    case 9: return !c->c || c->z;
    case 10: return c->n == c->v;
    case 11: return c->n != c->v;
    case 12: return !c->z && c->n == c->v;
    case 13: return c->z || c->n != c->v;
    case 14: return 1;
    default: return 0;
    }
}

static inline uint32_t get_cpsr(Cpu *c)
{
    return (c->n << 31) | (c->z << 30) | (c->c << 29) | (c->v << 28) | (c->q << 27) | (c->t << 5) | 0x10;
}
static inline void set_flags_from(Cpu *c, uint32_t v, uint32_t mask)
{
    if (mask & 8) {
        c->n = v >> 31 & 1; c->z = v >> 30 & 1; c->c = v >> 29 & 1; c->v = v >> 28 & 1; c->q = v >> 27 & 1;
    }
}

static inline void nz(Cpu *c, uint32_t r) { c->n = r >> 31; c->z = (r == 0); }

static inline uint32_t add_flags(Cpu *c, uint32_t a, uint32_t b, uint32_t cin)
{
    uint64_t r = (uint64_t)a + b + cin;
    uint32_t res = (uint32_t)r;
    c->c = (uint32_t)(r >> 32) & 1;
    c->v = ((~(a ^ b)) & (a ^ res)) >> 31;
    nz(c, res);
    return res;
}
static inline uint32_t sub_flags(Cpu *c, uint32_t a, uint32_t b, uint32_t cin)
{
    /* a - b - !cin  == a + ~b + cin */
    return add_flags(c, a, ~b, cin);
}

static inline int32_t sat32(int64_t v, uint32_t *q)
{
    if (v > 0x7fffffffLL) { *q = 1; return 0x7fffffff; }
    if (v < -0x80000000LL) { *q = 1; return (int32_t)0x80000000; }
    return (int32_t)v;
}

static inline void branch_to(Cpu *c, uint32_t addr, int interwork)
{
    if (interwork) {
        c->t = addr & 1;
        c->r[15] = addr & ~1u;
    } else {
        c->r[15] = c->t ? (addr & ~1u) : (addr & ~3u);
    }
}

static void undefined(Cpu *c, uint32_t pc, uint32_t ins)
{
    fprintf(stderr, "[cpu] undefined instruction %08x at %08x (thumb=%d)\n", ins, pc, c->t);
    c->stop = 2;
}

/* ---------------- ARM ---------------- */

static inline uint32_t shifter_imm(Cpu *c, uint32_t ins, uint32_t *carry)
{
    uint32_t imm = ins & 0xff, rot = ((ins >> 8) & 15) * 2;
    uint32_t v = ror32(imm, rot);
    *carry = rot ? (v >> 31) : c->c;
    return v;
}

static inline uint32_t shifter_reg(Cpu *c, uint32_t ins, uint32_t *carry, uint32_t pc)
{
    uint32_t rm = ins & 15, st = (ins >> 5) & 3;
    uint32_t v;
    if (ins & 0x10) {
        uint32_t s = c->r[(ins >> 8) & 15] & 0xff;
        v = (rm == 15) ? pc + 12 : c->r[rm];
        switch (st) {
        case 0:
            if (s == 0) { *carry = c->c; return v; }
            if (s < 32) { *carry = (v >> (32 - s)) & 1; return v << s; }
            if (s == 32) { *carry = v & 1; return 0; }
            *carry = 0; return 0;
        case 1:
            if (s == 0) { *carry = c->c; return v; }
            if (s < 32) { *carry = (v >> (s - 1)) & 1; return v >> s; }
            if (s == 32) { *carry = v >> 31; return 0; }
            *carry = 0; return 0;
        case 2:
            if (s == 0) { *carry = c->c; return v; }
            if (s < 32) { *carry = (v >> (s - 1)) & 1; return (uint32_t)((int32_t)v >> s); }
            *carry = v >> 31; return (uint32_t)((int32_t)v >> 31);
        default:
            if (s == 0) { *carry = c->c; return v; }
            if ((s & 31) == 0) { *carry = v >> 31; return v; }
            *carry = (v >> ((s & 31) - 1)) & 1; return ror32(v, s & 31);
        }
    } else {
        uint32_t amt = (ins >> 7) & 31;
        v = (rm == 15) ? pc + 8 : c->r[rm];
        switch (st) {
        case 0:
            if (amt == 0) { *carry = c->c; return v; }
            *carry = (v >> (32 - amt)) & 1; return v << amt;
        case 1:
            if (amt == 0) { *carry = v >> 31; return 0; }
            *carry = (v >> (amt - 1)) & 1; return v >> amt;
        case 2:
            if (amt == 0) { *carry = v >> 31; return (uint32_t)((int32_t)v >> 31); }
            *carry = (v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt);
        default:
            if (amt == 0) { *carry = v & 1; return (c->c << 31) | (v >> 1); }
            *carry = (v >> (amt - 1)) & 1; return ror32(v, amt);
        }
    }
}

/* address offset for LDR/STR register form (no register-specified shift) */
static inline uint32_t ls_reg_offset(Cpu *c, uint32_t ins, uint32_t pc)
{
    uint32_t dummy;
    return shifter_reg(c, ins & ~0x10u, &dummy, pc);
}

static inline uint32_t rget(Cpu *c, uint32_t n, uint32_t pc) { return n == 15 ? pc + 8 : c->r[n]; }

static void arm_step(Cpu *c, uint32_t pc)
{
    uint32_t ins = ld32a(pc);
    uint32_t cond = ins >> 28;
    c->r[15] = pc + 4; /* default next */

    if (cond == 0xf) {
        /* unconditional space: BLX imm, PLD */
        if ((ins & 0x0e000000) == 0x0a000000) {
            int32_t off = (int32_t)(ins << 8) >> 6;
            off += ((ins >> 24) & 1) << 1;
            c->r[14] = pc + 4;
            c->t = 1;
            c->r[15] = (pc + 8 + off) & ~1u;
            return;
        }
        if ((ins & 0x0d70f000) == 0x0550f000) return; /* PLD */
        undefined(c, pc, ins);
        return;
    }
    if (!cond_ok(c, cond)) return;

    uint32_t op1 = (ins >> 25) & 7;
    switch (op1) {
    case 0:
    case 1: {
        /* data processing, misc, multiplies, extra load/store */
        if (op1 == 0 && (ins & 0x90) == 0x90) {
            if ((ins & 0x60) == 0) {
                /* multiply / swap */
                if ((ins & 0x0fc000f0) == 0x00000090) {
                    uint32_t rd = (ins >> 16) & 15, rn = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
                    uint32_t res = c->r[rm] * c->r[rs];
                    if (ins & (1 << 21)) res += c->r[rn];
                    c->r[rd] = res;
                    if (ins & (1 << 20)) nz(c, res);
                    if (rd == 15) undefined(c, pc, ins);
                    return;
                }
                if ((ins & 0x0f8000f0) == 0x00800090) {
                    uint32_t rdhi = (ins >> 16) & 15, rdlo = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
                    uint64_t res;
                    int sgn = (ins >> 22) & 1, acc = (ins >> 21) & 1;
                    if (sgn) res = (uint64_t)((int64_t)(int32_t)c->r[rm] * (int64_t)(int32_t)c->r[rs]);
                    else res = (uint64_t)c->r[rm] * (uint64_t)c->r[rs];
                    if (acc) res += ((uint64_t)c->r[rdhi] << 32) | c->r[rdlo];
                    c->r[rdlo] = (uint32_t)res;
                    c->r[rdhi] = (uint32_t)(res >> 32);
                    if (ins & (1 << 20)) { c->n = (uint32_t)(res >> 63); c->z = (res == 0); }
                    return;
                }
                if ((ins & 0x0fb00ff0) == 0x01000090) {
                    uint32_t rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, rm = ins & 15;
                    uint32_t a = c->r[rn];
                    if (ins & (1 << 22)) {
                        uint32_t t = ld8(a); st8(a, c->r[rm]); c->r[rd] = t;
                    } else {
                        uint32_t t = ld32(a); st32(a, c->r[rm]); c->r[rd] = t;
                    }
                    return;
                }
                undefined(c, pc, ins);
                return;
            } else {
                /* extra load/store: LDRH STRH LDRSB LDRSH LDRD STRD */
                uint32_t P = (ins >> 24) & 1, U = (ins >> 23) & 1, I = (ins >> 22) & 1, W = (ins >> 21) & 1, L = (ins >> 20) & 1;
                uint32_t rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, sh = (ins >> 5) & 3;
                uint32_t off = I ? (((ins >> 4) & 0xf0) | (ins & 15)) : c->r[ins & 15];
                uint32_t base = rget(c, rn, pc);
                uint32_t addr = P ? (U ? base + off : base - off) : base;
                uint32_t wb = U ? base + off : base - off;
                if (L) {
                    uint32_t v;
                    if (sh == 1) v = ld16(addr);
                    else if (sh == 2) v = (uint32_t)(int32_t)(int8_t)ld8(addr);
                    else v = (uint32_t)(int32_t)(int16_t)ld16(addr);
                    if (!P || W) c->r[rn] = wb;
                    if (rd == 15) branch_to(c, v, 0); else c->r[rd] = v;
                } else {
                    if (sh == 1) {
                        st16(addr, rd == 15 ? pc + 12 : c->r[rd]);
                        if (!P || W) c->r[rn] = wb;
                    } else if (sh == 2) { /* LDRD */
                        uint32_t v0 = ld32(addr), v1 = ld32(addr + 4);
                        if (!P || W) c->r[rn] = wb;
                        c->r[rd] = v0; c->r[rd + 1] = v1;
                    } else { /* STRD */
                        st32(addr, c->r[rd]); st32(addr + 4, c->r[rd + 1]);
                        if (!P || W) c->r[rn] = wb;
                    }
                }
                return;
            }
        }
        uint32_t opc = (ins >> 21) & 15, S = (ins >> 20) & 1;
        if (op1 == 0 && (opc >> 2) == 2 && !S) {
            /* misc instructions */
            if ((ins & 0x0ffffff0) == 0x012fff10) { branch_to(c, c->r[ins & 15], 1); return; }
            if ((ins & 0x0ffffff0) == 0x012fff30) { uint32_t t = c->r[ins & 15]; c->r[14] = pc + 4; branch_to(c, t, 1); return; }
            if ((ins & 0x0fff0ff0) == 0x016f0f10) {
                uint32_t v = c->r[ins & 15], n = 0;
                if (!v) n = 32; else while (!(v & 0x80000000u)) { v <<= 1; n++; }
                c->r[(ins >> 12) & 15] = n;
                return;
            }
            if ((ins & 0x0fbf0fff) == 0x010f0000) { c->r[(ins >> 12) & 15] = get_cpsr(c); return; }
            if ((ins & 0x0fb0fff0) == 0x0120f000) { if (!(ins & (1 << 22))) set_flags_from(c, c->r[ins & 15], (ins >> 16) & 15); return; }
            if ((ins & 0x0f9000f0) == 0x01000050) {
                /* QADD QSUB QDADD QDSUB */
                uint32_t rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, rm = ins & 15, op = (ins >> 21) & 3;
                int64_t a = (int32_t)c->r[rm], b = (int32_t)c->r[rn];
                if (op & 2) b = sat32(b * 2, &c->q);
                c->r[rd] = (uint32_t)sat32((op & 1) ? a - b : a + b, &c->q);
                return;
            }
            if ((ins & 0x0f900090) == 0x01000080) {
                /* signed 16-bit multiplies */
                uint32_t rd = (ins >> 16) & 15, rn = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
                uint32_t op = (ins >> 21) & 3, x = (ins >> 5) & 1, y = (ins >> 6) & 1;
                int32_t a = x ? (int32_t)c->r[rm] >> 16 : (int16_t)c->r[rm];
                int32_t b = y ? (int32_t)c->r[rs] >> 16 : (int16_t)c->r[rs];
                if (op == 0) {
                    int64_t r = (int64_t)a * b + (int32_t)c->r[rn];
                    if (r != (int32_t)r) c->q = 1;
                    c->r[rd] = (uint32_t)r;
                } else if (op == 1) {
                    int64_t r = ((int64_t)(int32_t)c->r[rm] * b) >> 16;
                    if (!x) { r += (int32_t)c->r[rn]; if (r != (int32_t)r) c->q = 1; }
                    c->r[rd] = (uint32_t)r;
                } else if (op == 2) {
                    int64_t acc = (int64_t)(((uint64_t)c->r[rd] << 32) | c->r[rn]);
                    acc += (int64_t)a * b;
                    c->r[rn] = (uint32_t)acc; c->r[rd] = (uint32_t)((uint64_t)acc >> 32);
                } else {
                    c->r[rd] = (uint32_t)(a * b);
                }
                return;
            }
            if ((ins & 0x0ff000f0) == 0x01200070) return; /* BKPT */
            undefined(c, pc, ins);
            return;
        }
        if (op1 == 1 && (opc >> 2) == 2 && !S) {
            if ((ins & 0x0fb0f000) == 0x0320f000) {
                uint32_t carry;
                if (!(ins & (1 << 22))) set_flags_from(c, shifter_imm(c, ins, &carry), (ins >> 16) & 15);
                return;
            }
            undefined(c, pc, ins);
            return;
        }
        uint32_t carry, op2;
        if (op1 == 1) op2 = shifter_imm(c, ins, &carry);
        else op2 = shifter_reg(c, ins, &carry, pc);
        uint32_t rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
        uint32_t a = (rn == 15) ? ((op1 == 0 && (ins & 0x10)) ? pc + 12 : pc + 8) : c->r[rn];
        uint32_t res = 0;
        int write = 1;
        switch (opc) {
        case 0: res = a & op2; if (S) { nz(c, res); c->c = carry; } break;
        case 1: res = a ^ op2; if (S) { nz(c, res); c->c = carry; } break;
        case 2: if (S) res = sub_flags(c, a, op2, 1); else res = a - op2; break;
        case 3: if (S) res = sub_flags(c, op2, a, 1); else res = op2 - a; break;
        case 4: if (S) res = add_flags(c, a, op2, 0); else res = a + op2; break;
        case 5: if (S) res = add_flags(c, a, op2, c->c); else res = a + op2 + c->c; break;
        case 6: if (S) res = sub_flags(c, a, op2, c->c); else res = a - op2 - !c->c; break;
        case 7: if (S) res = sub_flags(c, op2, a, c->c); else res = op2 - a - !c->c; break;
        case 8: res = a & op2; nz(c, res); c->c = carry; write = 0; break;
        case 9: res = a ^ op2; nz(c, res); c->c = carry; write = 0; break;
        case 10: sub_flags(c, a, op2, 1); write = 0; break;
        case 11: add_flags(c, a, op2, 0); write = 0; break;
        case 12: res = a | op2; if (S) { nz(c, res); c->c = carry; } break;
        case 13: res = op2; if (S) { nz(c, res); c->c = carry; } break;
        case 14: res = a & ~op2; if (S) { nz(c, res); c->c = carry; } break;
        case 15: res = ~op2; if (S) { nz(c, res); c->c = carry; } break;
        }
        if (write) {
            if (rd == 15) branch_to(c, res, 0);
            else c->r[rd] = res;
        }
        return;
    }
    case 2:
    case 3: {
        if (op1 == 3 && (ins & 0x10)) { undefined(c, pc, ins); return; }
        uint32_t P = (ins >> 24) & 1, U = (ins >> 23) & 1, B = (ins >> 22) & 1, W = (ins >> 21) & 1, L = (ins >> 20) & 1;
        uint32_t rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
        uint32_t off = (op1 == 2) ? (ins & 0xfff) : ls_reg_offset(c, ins, pc);
        uint32_t base = rget(c, rn, pc);
        uint32_t addr = P ? (U ? base + off : base - off) : base;
        uint32_t wb = U ? base + off : base - off;
        if (L) {
            uint32_t v = B ? ld8(addr) : ld32(addr);
            if (!P || W) c->r[rn] = wb;
            if (rd == 15) branch_to(c, v, 1); else c->r[rd] = v;
        } else {
            uint32_t v = (rd == 15) ? pc + 12 : c->r[rd];
            if (B) st8(addr, v); else st32(addr, v);
            if (!P || W) c->r[rn] = wb;
        }
        return;
    }
    case 4: {
        uint32_t P = (ins >> 24) & 1, U = (ins >> 23) & 1, W = (ins >> 21) & 1, L = (ins >> 20) & 1;
        uint32_t rn = (ins >> 16) & 15, list = ins & 0xffff;
        uint32_t cnt = __builtin_popcount(list);
        uint32_t base = c->r[rn];
        uint32_t start;
        if (U) start = P ? base + 4 : base;
        else start = P ? base - cnt * 4 : base - cnt * 4 + 4;
        uint32_t newbase = U ? base + cnt * 4 : base - cnt * 4;
        uint32_t a = start;
        if (L) {
            uint32_t newpc = 0; int haspc = 0;
            if (W) c->r[rn] = newbase;
            for (int i = 0; i < 16; i++) {
                if (list & (1u << i)) {
                    uint32_t v = ld32a(a); a += 4;
                    if (i == 15) { newpc = v; haspc = 1; }
                    else c->r[i] = v;
                }
            }
            if (haspc) branch_to(c, newpc, 1);
        } else {
            for (int i = 0; i < 16; i++) {
                if (list & (1u << i)) {
                    uint32_t v = (i == 15) ? pc + 12 : c->r[i];
                    st32(a, v); a += 4;
                }
            }
            if (W) c->r[rn] = newbase;
        }
        return;
    }
    case 5: {
        int32_t off = (int32_t)(ins << 8) >> 6;
        if (ins & (1 << 24)) c->r[14] = pc + 4;
        c->r[15] = pc + 8 + off;
        return;
    }
    case 7:
        if ((ins & 0x0f000000) == 0x0f000000) {
            fprintf(stderr, "[cpu] SWI %06x at %08x\n", ins & 0xffffff, pc);
            c->stop = 3;
            return;
        }
        /* fallthrough */
    default:
        undefined(c, pc, ins);
        return;
    }
}

/* ---------------- Thumb ---------------- */

static void thumb_step(Cpu *c, uint32_t pc)
{
    uint32_t h = ld16(pc);
    c->r[15] = pc + 2;
    uint32_t top = h >> 11;
    switch (top) {
    case 0: case 1: case 2: {
        uint32_t rd = h & 7, rm = (h >> 3) & 7, amt = (h >> 6) & 31;
        uint32_t v = c->r[rm], res;
        if (top == 0) {
            if (amt == 0) res = v;
            else { c->c = (v >> (32 - amt)) & 1; res = v << amt; }
        } else if (top == 1) {
            if (amt == 0) { c->c = v >> 31; res = 0; }
            else { c->c = (v >> (amt - 1)) & 1; res = v >> amt; }
        } else {
            if (amt == 0) { c->c = v >> 31; res = (uint32_t)((int32_t)v >> 31); }
            else { c->c = (v >> (amt - 1)) & 1; res = (uint32_t)((int32_t)v >> amt); }
        }
        c->r[rd] = res; nz(c, res);
        return;
    }
    case 3: {
        uint32_t rd = h & 7, rn = (h >> 3) & 7, x = (h >> 6) & 7;
        uint32_t b = (h & (1 << 10)) ? x : c->r[x];
        if (h & (1 << 9)) c->r[rd] = sub_flags(c, c->r[rn], b, 1);
        else c->r[rd] = add_flags(c, c->r[rn], b, 0);
        return;
    }
    case 4: c->r[(h >> 8) & 7] = h & 0xff; nz(c, h & 0xff); return;
    case 5: sub_flags(c, c->r[(h >> 8) & 7], h & 0xff, 1); return;
    case 6: { uint32_t rd = (h >> 8) & 7; c->r[rd] = add_flags(c, c->r[rd], h & 0xff, 0); return; }
    case 7: { uint32_t rd = (h >> 8) & 7; c->r[rd] = sub_flags(c, c->r[rd], h & 0xff, 1); return; }
    case 8: {
        if (!(h & 0x400)) {
            uint32_t op = (h >> 6) & 15, rd = h & 7, rm = (h >> 3) & 7;
            uint32_t a = c->r[rd], b = c->r[rm], res;
            switch (op) {
            case 0: res = a & b; nz(c, res); c->r[rd] = res; break;
            case 1: res = a ^ b; nz(c, res); c->r[rd] = res; break;
            case 2: { uint32_t s = b & 0xff;
                if (s == 0) res = a; else if (s < 32) { c->c = (a >> (32 - s)) & 1; res = a << s; }
                else if (s == 32) { c->c = a & 1; res = 0; } else { c->c = 0; res = 0; }
                nz(c, res); c->r[rd] = res; break; }
            case 3: { uint32_t s = b & 0xff;
                if (s == 0) res = a; else if (s < 32) { c->c = (a >> (s - 1)) & 1; res = a >> s; }
                else if (s == 32) { c->c = a >> 31; res = 0; } else { c->c = 0; res = 0; }
                nz(c, res); c->r[rd] = res; break; }
            case 4: { uint32_t s = b & 0xff;
                if (s == 0) res = a; else if (s < 32) { c->c = (a >> (s - 1)) & 1; res = (uint32_t)((int32_t)a >> s); }
                else { c->c = a >> 31; res = (uint32_t)((int32_t)a >> 31); }
                nz(c, res); c->r[rd] = res; break; }
            case 5: c->r[rd] = add_flags(c, a, b, c->c); break;
            case 6: c->r[rd] = sub_flags(c, a, b, c->c); break;
            case 7: { uint32_t s = b & 0xff;
                if (s == 0) res = a; else if ((s & 31) == 0) { c->c = a >> 31; res = a; }
                else { c->c = (a >> ((s & 31) - 1)) & 1; res = ror32(a, s & 31); }
                nz(c, res); c->r[rd] = res; break; }
            case 8: nz(c, a & b); break;
            case 9: c->r[rd] = sub_flags(c, 0, b, 1); break;
            case 10: sub_flags(c, a, b, 1); break;
            case 11: add_flags(c, a, b, 0); break;
            case 12: res = a | b; nz(c, res); c->r[rd] = res; break;
            case 13: res = a * b; nz(c, res); c->r[rd] = res; break;
            case 14: res = a & ~b; nz(c, res); c->r[rd] = res; break;
            default: res = ~b; nz(c, res); c->r[rd] = res; break;
            }
            return;
        } else {
            uint32_t op = (h >> 8) & 3;
            uint32_t rd = (h & 7) | ((h >> 4) & 8), rm = (h >> 3) & 15;
            uint32_t b = (rm == 15) ? pc + 4 : c->r[rm];
            if (op == 0) {
                uint32_t a = (rd == 15) ? pc + 4 : c->r[rd];
                if (rd == 15) branch_to(c, a + b, 0); else c->r[rd] = a + b;
            } else if (op == 1) {
                uint32_t a = (rd == 15) ? pc + 4 : c->r[rd];
                sub_flags(c, a, b, 1);
            } else if (op == 2) {
                if (rd == 15) branch_to(c, b, 0); else c->r[rd] = b;
            } else {
                if (h & 0x80) c->r[14] = (pc + 2) | 1;
                branch_to(c, b, 1);
            }
            return;
        }
    }
    case 9: {
        uint32_t a = ((pc + 4) & ~3u) + (h & 0xff) * 4;
        c->r[(h >> 8) & 7] = ld32(a);
        return;
    }
    case 10: case 11: {
        uint32_t rd = h & 7, rn = (h >> 3) & 7, rm = (h >> 6) & 7;
        uint32_t a = c->r[rn] + c->r[rm];
        switch ((h >> 9) & 7) {
        case 0: st32(a, c->r[rd]); break;
        case 1: st16(a, c->r[rd]); break;
        case 2: st8(a, c->r[rd]); break;
        case 3: c->r[rd] = (uint32_t)(int32_t)(int8_t)ld8(a); break;
        case 4: c->r[rd] = ld32(a); break;
        case 5: c->r[rd] = ld16(a); break;
        case 6: c->r[rd] = ld8(a); break;
        default: c->r[rd] = (uint32_t)(int32_t)(int16_t)ld16(a); break;
        }
        return;
    }
    case 12: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31) * 4; st32(a, c->r[h & 7]); return; }
    case 13: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31) * 4; c->r[h & 7] = ld32(a); return; }
    case 14: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31); st8(a, c->r[h & 7]); return; }
    case 15: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31); c->r[h & 7] = ld8(a); return; }
    case 16: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31) * 2; st16(a, c->r[h & 7]); return; }
    case 17: { uint32_t a = c->r[(h >> 3) & 7] + ((h >> 6) & 31) * 2; c->r[h & 7] = ld16(a); return; }
    case 18: st32(c->r[13] + (h & 0xff) * 4, c->r[(h >> 8) & 7]); return;
    case 19: c->r[(h >> 8) & 7] = ld32(c->r[13] + (h & 0xff) * 4); return;
    case 20: c->r[(h >> 8) & 7] = ((pc + 4) & ~3u) + (h & 0xff) * 4; return;
    case 21: c->r[(h >> 8) & 7] = c->r[13] + (h & 0xff) * 4; return;
    case 22: case 23: {
        if ((h & 0xff00) == 0xb000) {
            uint32_t off = (h & 0x7f) * 4;
            if (h & 0x80) c->r[13] -= off; else c->r[13] += off;
            return;
        }
        if ((h & 0xf600) == 0xb400) {
            uint32_t list = h & 0xff;
            int L = (h >> 11) & 1, R = (h >> 8) & 1;
            if (!L) {
                uint32_t cnt = __builtin_popcount(list) + R;
                uint32_t a = c->r[13] - cnt * 4;
                c->r[13] = a;
                for (int i = 0; i < 8; i++) if (list & (1u << i)) { st32(a, c->r[i]); a += 4; }
                if (R) st32(a, c->r[14]);
            } else {
                uint32_t a = c->r[13];
                for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = ld32a(a); a += 4; }
                if (R) { uint32_t v = ld32a(a); a += 4; c->r[13] = a; branch_to(c, v, 1); }
                else c->r[13] = a;
            }
            return;
        }
        if ((h & 0xff00) == 0xbe00) return; /* BKPT */
        undefined(c, pc, h);
        return;
    }
    case 24: case 25: {
        uint32_t rn = (h >> 8) & 7, list = h & 0xff;
        uint32_t a = c->r[rn];
        if (top == 24) {
            for (int i = 0; i < 8; i++) if (list & (1u << i)) { st32(a, c->r[i]); a += 4; }
            c->r[rn] = a;
        } else {
            for (int i = 0; i < 8; i++) if (list & (1u << i)) { c->r[i] = ld32a(a); a += 4; }
            if (!(list & (1u << rn))) c->r[rn] = a;
        }
        return;
    }
    case 26: case 27: {
        uint32_t cc = (h >> 8) & 15;
        if (cc == 15) { fprintf(stderr, "[cpu] thumb SWI at %08x\n", pc); c->stop = 3; return; }
        if (cc == 14) { undefined(c, pc, h); return; }
        if (cond_ok(c, cc)) {
            int32_t off = (int32_t)(int8_t)(h & 0xff) * 2;
            c->r[15] = pc + 4 + off;
        }
        return;
    }
    case 28: {
        int32_t off = ((int32_t)(h << 21) >> 20);
        c->r[15] = pc + 4 + off;
        return;
    }
    case 29: { /* BLX suffix */
        uint32_t t = c->r[14] + ((h & 0x7ff) << 1);
        c->r[14] = (pc + 2) | 1;
        c->t = 0;
        c->r[15] = t & ~3u;
        return;
    }
    case 30: {
        int32_t off = (int32_t)(h << 21) >> 9;
        c->r[14] = pc + 4 + off;
        return;
    }
    case 31: {
        uint32_t t = c->r[14] + ((h & 0x7ff) << 1);
        c->r[14] = (pc + 2) | 1;
        c->r[15] = t & ~1u;
        return;
    }
    }
    undefined(c, pc, h);
}

#ifdef CPU_HISTORY
uint8_t *cpu_cov; uint32_t cpu_cov_base, cpu_cov_size;
uint32_t cpu_hist[256];
uint32_t cpu_hist_pos;
#endif

void cpu_run(Cpu *c)
{
    c->stop = 0;
    while (!c->stop) {
        uint32_t pc = c->r[15];
        if (pc - g_trap_lo < g_trap_hi - g_trap_lo) {
            g_trap_fn(c, pc);
            continue;
        }
        if (cpu_trace) fprintf(stderr, "%c %08x  r0=%08x r1=%08x r2=%08x r3=%08x sp=%08x lr=%08x\n",
                               c->t ? 'T' : 'A', pc, c->r[0], c->r[1], c->r[2], c->r[3], c->r[13], c->r[14]);
        c->icount++;
#ifdef CPU_HISTORY
        cpu_hist[cpu_hist_pos++ & 255] = pc | c->t;
        cpu_cur_pc = pc;
        if (pc == cpu_bp) cpu_bp_r0 = c->r[0];
        if (pc == cpu_bp2) cpu_bp2_hit(c->r[14], c->r[1]);
        if (pc == cpu_bp3) cpu_bp3_hit(c);
        if (cpu_cov && pc - cpu_cov_base < cpu_cov_size) cpu_cov[(pc - cpu_cov_base) >> 1] = 1;
#endif
        if (c->t) thumb_step(c, pc);
        else arm_step(c, pc);
    }
}
