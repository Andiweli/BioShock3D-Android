/*
 * Native mode glue (32-bit ARM only).
 *
 * rt_native_entry: target of every HLE thunk. r12 = function index.
 *   Builds a contiguous argument array (r0-r3 followed by the caller's
 *   stack arguments), realigns the stack to 8 bytes (the original code uses
 *   the older ATPCS with 4-byte stack alignment) and calls
 *   uint64_t rt_native_dispatch(uint32_t idx, uint32_t *args).
 *
 * rt_call_native(fn, args, n): calls guest function with n (>=4) arguments.
 */
#if defined(__arm__)
    .text
    .syntax unified
    .arm

    .global rt_native_entry
    .type   rt_native_entry, %function
    .align  2
rt_native_entry:
    push    {r0-r3}
    push    {r4, r5, r6, lr}
    add     r1, sp, #16
    mov     r0, r12
    mov     r4, sp
    bic     sp, sp, #7
    bl      rt_native_dispatch
    mov     sp, r4
    pop     {r4, r5, r6, lr}
    add     sp, sp, #16
    bx      lr
    .size   rt_native_entry, .-rt_native_entry

    .global rt_call_native
    .type   rt_call_native, %function
    .align  2
rt_call_native:
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r5, r1
    mov     r6, sp
    subs    r2, r2, #4
    ble     2f
    sub     sp, sp, r2, lsl #2
    bic     sp, sp, #7
    mov     r3, #0
1:
    add     r12, r3, #4
    ldr     r12, [r5, r12, lsl #2]
    str     r12, [sp, r3, lsl #2]
    add     r3, r3, #1
    cmp     r3, r2
    blt     1b
2:
    ldm     r5, {r0-r3}
    blx     r4
    mov     sp, r6
    pop     {r4, r5, r6, pc}
    .size   rt_call_native, .-rt_call_native

    .section .note.GNU-stack,"",%progbits
#endif
