/* The parts of the shim that can't be C: vector table entries and the clock.
 * The way the timer interrupt is routed, and the exception records, follow
 * 5420Xnu (GPL-3.0, xnushim5420/fiq.S). */
#include "layout.h"
    .syntax unified
    .arm
    .arch armv7-a
    .text

/* IRQ vector. We are non-secure, so the timer is an ordinary interrupt: look at
 * what is pending without acknowledging it, and give the timer to the kernel's
 * decrementer handler. Only sp and lr may be used. */
    .global irq_entry
irq_entry:
    ldr sp, =shim_log + LOG_IRQ
    str lr, [sp]
    mrs lr, spsr
    str lr, [sp, #4]
    mrc p15, 0, lr, c13, c0, 4
    str lr, [sp, #8]
    ldr lr, [sp, #12]
    add lr, lr, #1
    str lr, [sp, #12]
    ldr lr, [sp]
    mcr p15, 0, sp, c7, c10, 1      @ clean to RAM
    ldr sp, =gicc
    ldr sp, [sp]
    cmp sp, #0
    ldreq pc, =0x800c68e0           @ fleh_irq
    ldr sp, [sp, #0x18]             @ GICC_HPPIR
    ubfx sp, sp, #0, #10
    cmp sp, #17                     @ DGT
    cmpne sp, #18                   @ GPT, for the samples
    ldreq pc, =0x800c6ae0           @ fleh_decirq
    ldr pc, =0x800c68e0
    .ltorg

/* Record the last 8 exceptions of a kind, then go on in the kernel's handler.
 * Those from the kernel's own exception code are only counted, so a storm of them
 * doesn't push out the first one. */
    .macro record name, slot, address, status, next
    .global \name
\name:
    ldr sp, =shim_log + LOG_EXC + \slot * 0x100
    str lr, [sp]
    sub lr, lr, #0x80000000
    sub lr, lr, #0x000c0000
    sub lr, lr, #0x00006000
    cmp lr, #0x2000
    bhs 1f
    ldr lr, [sp, #8]
    add lr, lr, #1
    str lr, [sp, #8]
    mcr p15, 0, sp, c7, c10, 1
    ldr lr, [sp]
    ldr pc, =\next
1:  ldr lr, [sp, #4]
    add lr, lr, #1
    str lr, [sp, #4]
    sub lr, lr, #1
    and lr, lr, #7
    add sp, sp, lr, lsl #4
    add sp, sp, #0x40
    ldr lr, =shim_log + LOG_EXC + \slot * 0x100
    ldr lr, [lr]
    str lr, [sp]
    mrs lr, spsr
    str lr, [sp, #4]
    mrc p15, 0, lr, c6, c0, \address
    str lr, [sp, #8]
    mrc p15, 0, lr, c5, c0, \status
    str lr, [sp, #12]
    mcr p15, 0, sp, c7, c10, 1
    ldr sp, =shim_log + LOG_EXC + \slot * 0x100
    mcr p15, 0, sp, c7, c10, 1
    dsb
    ldr lr, [sp]
    ldr pc, =\next
    .ltorg
    .endm
    record undef_entry, 0, 0, 0, 0x800c6048
    record pabt_entry, 1, 2, 1, 0x800c651c
    record dabt_entry, 2, 0, 0, 0x800c6690

/* System calls: count them and keep the last 8. From user space, the kernel's
 * handler doesn't need this mode's sp yet, so it is free here; lr isn't. */
    .global swi_entry
swi_entry:
    ldr sp, =shim_log + LOG_EXC + 0x300
    str lr, [sp]
    ldr sp, =calls                  @ and per number: system calls from 0 up, Mach's from 1023 down
    ubfx lr, r12, #0, #10
    add sp, sp, lr, lsl #2
    ldr lr, [sp]
    add lr, lr, #1
    str lr, [sp]
    ldr sp, =shim_log + LOG_EXC + 0x300
    ldr lr, [sp, #4]
    add lr, lr, #1
    str lr, [sp, #4]
    sub lr, lr, #1
    and lr, lr, #7
    add sp, sp, lr, lsl #4
    add sp, sp, #0x40
    str r12, [sp, #4]               @ the call's number
    str r0, [sp, #8]
    mrc p15, 0, lr, c13, c0, 4
    str lr, [sp, #12]
    ldr lr, =shim_log + LOG_EXC + 0x300
    ldr lr, [lr]
    str lr, [sp]
    mcr p15, 0, sp, c7, c10, 1
    ldr sp, =shim_log + LOG_EXC + 0x300
    mcr p15, 0, sp, c7, c10, 1
    ldr pc, =0x800c61c0
    .ltorg

/* In place of a user page fault's call to vm_fault: the same call, with the saved
 * user registers as a ninth argument. The caller keeps them at its sp + 0x70. */
    .thumb
    .global user_fault
    .thumb_func
user_fault:
    push {r4, lr}
    sub sp, sp, #24
    add r12, sp, #32
    ldr lr, [r12, #0x70]
    str lr, [sp, #16]
    ldr lr, [r12]
    str lr, [sp]
    ldr lr, [r12, #4]
    str lr, [sp, #4]
    ldr lr, [r12, #8]
    str lr, [sp, #8]
    ldr lr, [r12, #12]
    str lr, [sp, #12]
    bl user_vm_fault
    add sp, sp, #24
    pop {r4, pc}
    .arm
    .balign 4

/* \count = the DGT counter, r12 = its registers. The counter can be read
 * mid-change, so want two reads that differ by at most one (as Linux does). */
    .macro read_dgt count, other
    ldr r12, =tmr
    ldr r12, [r12]
    .rept 6
    ldr \other, [r12, #0x28]
    ldr \count, [r12, #0x28]
    sub \other, \count, \other
    cmp \other, #1
    bls 9f
    .endr
9:
    .endm

/* uint64_t get_timebase(void): r0-r3 and r12 only, there may be no stack.
 * The tick stores a 64-bit value every 100 ms at most; add what has passed since. */
    .global get_timebase
get_timebase:
    read_dgt r1, r0
    ldr r12, =clock_base
    ldrd r2, r3, [r12]
    subs r1, r1, r2
    movmi r1, #0
    adds r0, r2, r1
    adc r1, r3, #0
    mrc p15, 0, r12, c13, c0, 4
    ldr r12, [r12, #0x5ac]          @ cpu_data
    ldr r2, [r12, #0x50]            @ its timebase offset
    ldr r3, [r12, #0x54]
    adds r0, r0, r2
    adc r1, r1, r3
    bx lr

/* uint32_t get_decrementer(void): ticks until the next event, or 0. */
    .global get_decrementer
get_decrementer:
    read_dgt r1, r0
    ldr r12, =deadline
    ldr r0, [r12]
    subs r0, r0, r1
    movmi r0, #0
    bx lr
    .ltorg

/* The kernel's request for the next timer interrupt, with r7 (its frame) and the return address for C. */
    .global set_decrementer
set_decrementer:
    mov r1, r7
    mov r2, lr
    ldr pc, =decrementer_set
    .ltorg

/* Entry of conslog_putc(char): log the character, replay the replaced 8 bytes. */
    .global tap_conslog
tap_conslog:
    push {r0-r5, r12, lr}
    bl log_from_printf
    pop {r0-r5, r12, lr}
    push {r4, r5, r7, lr}
    add r7, sp, #8
    movw r5, #0xde9e
    ldr pc, =0x800287c5
    .ltorg

/* Entry of panic(format, ...): log it, replay the replaced instructions. An early
 * panic has no console yet and would otherwise look like a silent hang. */
    .global tap_panic
tap_panic:
    push {r0-r3, r12, lr}
    mov r1, sp
    bl log_panic
    pop {r0-r3, r12, lr}
    sub sp, sp, #12
    push {r4-r7, lr}
    add r7, sp, #12
    str r8, [sp, #-4]!
    ldr pc, =0x80020ecb
    .ltorg
