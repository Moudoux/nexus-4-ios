/* Entry from the bootloader: MMU off, r0 = 0, r1 = machine type, r2 = ATAGs. */
    .syntax unified
    .arm
    .arch armv7-a
    .arch_extension sec
    .section .text.start, "ax"
    .global _start
_start:
    mrs r8, cpsr
    cpsid if, #0x13
    mov r4, r0
    mov r5, r1
    mov r6, r2
    mrc p15, 0, r9, c1, c0, 0       @ SCTLR as we found it
    adr r7, _start                  @ where we really are

    @ The bootloader should have put us at the link address; move there if not.
    ldr r0, =_start
    cmp r0, r7
    beq 2f
    mov r1, r7
    ldr r2, =_image_end
1:  ldr r3, [r1], #4
    str r3, [r0], #4
    cmp r0, r2
    blo 1b
2:  mov r0, #0
    mcr p15, 0, r0, c7, c5, 0       @ invalidate the instruction cache
    dsb
    isb
    ldr pc, =3f

3:  ldr r0, =_bss_start
    ldr r1, =_bss_end
    mov r2, #0
4:  cmp r0, r1
    strlo r2, [r0], #4
    blo 4b

    ldr sp, =_stack_top
    ldr r0, =vectors
    mcr p15, 0, r0, c12, c0, 0      @ VBAR
    bic r0, r9, #(1 << 13)          @ use VBAR, not the high vectors
    bic r0, r0, #(1 << 2)           @ data cache off
    bic r0, r0, #1                  @ MMU off
    orr r0, r0, #(1 << 12)          @ instruction cache on
    mcr p15, 0, r0, c1, c0, 0
    dsb
    isb

    ldr r0, =entry_state
    stmia r0, {r4-r9}
    bl probe_main
5:  b 5b
    .ltorg

    .balign 32
vectors:
    b vec_hang
    b vec_undef
    b vec_hang                      @ SVC, never used
    b vec_pabt
    b vec_dabt
    b vec_hang
    b vec_irq
    b vec_fiq

/* Save the return address and state on the SVC stack, tell C, and return. */
    .macro handler name, kind, adjust
\name:
    .if \adjust
    sub lr, lr, #\adjust
    .endif
    srsdb sp!, #0x13
    cps #0x13
    push {r0-r3, r12, lr}
    mov r0, #\kind
    ldr r1, [sp, #24]
    bl exception
    pop {r0-r3, r12, lr}
    rfeia sp!
    .endm

    @ Undefined and data aborts resume after the instruction that failed.
    handler vec_undef, 1, 0
    handler vec_pabt, 2, 4
    handler vec_dabt, 3, 4
    handler vec_irq, 4, 4
    handler vec_fiq, 5, 4
vec_hang:
    b vec_hang                      @ the watchdog ends this

/* u32 raw_read(u32 address): one load that the abort handler can skip. */
    .text
    .global raw_read
raw_read:
    mov r1, r0
    mov r0, #0
    ldr r0, [r1]
    dsb
    isb
    bx lr

/* u32 read_scr(void): undefined unless we are in secure state. */
    .global read_scr
read_scr:
    mov r0, #0
    mrc p15, 0, r0, c1, c1, 0
    isb
    bx lr
