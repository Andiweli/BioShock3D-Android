/*
 * ARMv5TE interpreter (ARM + Thumb) used in "compatibility mode" and for testing.
 * Guest addresses are identical to host addresses (32-bit address space).
 */
#ifndef BREW_CPU_H
#define BREW_CPU_H

#include <stdint.h>

typedef struct Cpu {
    uint32_t r[16];
    uint32_t n, z, c, v, q;   /* flags, each 0 or 1 */
    uint32_t t;               /* 1 = Thumb state */
    uint64_t icount;          /* executed instructions */
    int      stop;            /* set by trap handler to leave run loop */
} Cpu;

/* Trap area: if PC enters [trap_lo, trap_hi) the trap callback is invoked. */
typedef void (*CpuTrapFn)(Cpu *cpu, uint32_t addr);

void cpu_init(Cpu *cpu);
void cpu_set_trap(uint32_t lo, uint32_t hi, CpuTrapFn fn);
/* run until cpu->stop is set by a trap handler */
void cpu_run(Cpu *cpu);

extern int cpu_trace;     /* debug: print every instruction */
extern uint32_t cpu_unaligned_count;
extern uint32_t cpu_lowpage_hits;

#endif
