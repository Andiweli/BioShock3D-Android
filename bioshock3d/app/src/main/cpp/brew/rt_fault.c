/*
 * Native mode only: the original game occasionally reads/writes through NULL
 * pointers (harmless on the handsets, which had no memory protection).
 * This SIGSEGV handler emulates such ARM load/store instructions against a
 * dummy page and continues execution. Any other fault is passed on.
 */
#include "rt.h"
#if defined(__arm__)
#include <signal.h>
#include <sys/ucontext.h>
#include <string.h>

extern uint32_t rt_mod_base, rt_mod_end;
static struct sigaction g_old_segv, g_old_bus;
static uint8_t g_low[0x10000 + 64];
volatile uint32_t rt_fault_fixups;

static uint8_t *LP(uint32_t a) { return g_low + (a & 0xffff); }

static uint32_t shift_imm(const uint32_t *r, uint32_t ins, uint32_t pc)
{
    uint32_t rm = ins & 15, v = rm == 15 ? pc + 8 : r[rm];
    uint32_t t = (ins >> 5) & 3, n = (ins >> 7) & 31;
    switch (t) {
    case 0: return v << n;
    case 1: return n ? v >> n : 0;
    case 2: return n ? (uint32_t)((int32_t)v >> n) : (uint32_t)((int32_t)v >> 31);
    default: return n ? (v >> n) | (v << (32 - n)) : v >> 1;
    }
}

static int emulate(uint32_t *r)
{
    uint32_t pc = r[15];
    uint32_t ins;
    memcpy(&ins, (void *)(uintptr_t)pc, 4);
    if ((ins >> 28) == 0xf) return 0;
    if ((ins & 0x0c000000) == 0x04000000) {               /* LDR/STR/LDRB/STRB */
        uint32_t I = ins >> 25 & 1, P = ins >> 24 & 1, U = ins >> 23 & 1, B = ins >> 22 & 1, W = ins >> 21 & 1, L = ins >> 20 & 1;
        uint32_t rn = ins >> 16 & 15, rd = ins >> 12 & 15;
        if (rd == 15) return 0;
        uint32_t off = I ? shift_imm(r, ins, pc) : (ins & 0xfff);
        uint32_t base = rn == 15 ? pc + 8 : r[rn];
        uint32_t na = U ? base + off : base - off;
        uint32_t addr = P ? na : base;
        if (addr >= 0x10000) return 0;
        if (L) { uint32_t v; if (B) v = *LP(addr); else memcpy(&v, LP(addr & ~3u), 4); r[rd] = v; }
        else { uint32_t v = r[rd]; if (B) *LP(addr) = (uint8_t)v; else memcpy(LP(addr & ~3u), &v, 4); }
        if ((!P || W) && !(L && rn == rd)) r[rn] = na;
        r[15] = pc + 4;
        return 1;
    }
    if ((ins & 0x0e000090) == 0x00000090 && (ins & 0x60)) { /* halfword / signed / doubleword */
        uint32_t P = ins >> 24 & 1, U = ins >> 23 & 1, I = ins >> 22 & 1, W = ins >> 21 & 1, L = ins >> 20 & 1;
        uint32_t rn = ins >> 16 & 15, rd = ins >> 12 & 15, sh = (ins >> 5) & 3;
        if (rd == 15) return 0;
        uint32_t off = I ? (((ins >> 4) & 0xf0) | (ins & 15)) : r[ins & 15];
        uint32_t base = rn == 15 ? pc + 8 : r[rn];
        uint32_t na = U ? base + off : base - off;
        uint32_t addr = P ? na : base;
        if (addr >= 0x10000) return 0;
        if (L) {
            uint16_t h; memcpy(&h, LP(addr & ~1u), 2);
            if (sh == 1) r[rd] = h;
            else if (sh == 2) r[rd] = (uint32_t)(int32_t)(int8_t)*LP(addr);
            else r[rd] = (uint32_t)(int32_t)(int16_t)h;
        } else if (sh == 1) {
            uint16_t h = (uint16_t)r[rd]; memcpy(LP(addr & ~1u), &h, 2);
        } else if (sh == 2) { /* LDRD */
            if (rd == 14) return 0;
            memcpy(&r[rd], LP(addr), 4); memcpy(&r[rd + 1], LP(addr + 4), 4);
        } else {             /* STRD */
            if (rd == 14) return 0;
            memcpy(LP(addr), &r[rd], 4); memcpy(LP(addr + 4), &r[rd + 1], 4);
        }
        if ((!P || W) && !(L && rn == rd)) r[rn] = na;
        r[15] = pc + 4;
        return 1;
    }
    if ((ins & 0x0e000000) == 0x08000000) {               /* LDM/STM */
        uint32_t P = ins >> 24 & 1, U = ins >> 23 & 1, W = ins >> 21 & 1, L = ins >> 20 & 1;
        uint32_t rn = ins >> 16 & 15, list = ins & 0xffff;
        if (L && (list & 0x8000)) return 0;
        uint32_t cnt = (uint32_t)__builtin_popcount(list), base = r[rn];
        uint32_t start = U ? (P ? base + 4 : base) : (P ? base - cnt * 4 : base - cnt * 4 + 4);
        if (start >= 0x10000) return 0;
        uint32_t a = start;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1u << i))) continue;
            if (L) memcpy(&r[i], LP(a), 4); else memcpy(LP(a), &r[i], 4);
            a += 4;
        }
        if (W && !(L && (list & (1u << rn)))) r[rn] = U ? base + cnt * 4 : base - cnt * 4;
        r[15] = pc + 4;
        return 1;
    }
    return 0;
}

static void handler(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = (ucontext_t *)ucv;
    uint32_t *r = (uint32_t *)&uc->uc_mcontext.arm_r0;   /* r0..r15 contiguous */
    uint32_t fault = (uint32_t)(uintptr_t)si->si_addr;
    uint32_t pc = r[15];
    if (fault < 0x10000 && !(uc->uc_mcontext.arm_cpsr & 0x20) &&
        pc >= rt_mod_base && pc < rt_mod_end && emulate(r)) {
        rt_fault_fixups++;
        return;
    }
    /* not ours: restore previous handler, the fault re-occurs and is reported normally */
    sigaction(sig, sig == SIGSEGV ? &g_old_segv : &g_old_bus, NULL);
}

void rt_fault_install(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_old_segv);
    sigaction(SIGBUS, &sa, &g_old_bus);
}
#else
void rt_fault_install(void) {}
#endif
