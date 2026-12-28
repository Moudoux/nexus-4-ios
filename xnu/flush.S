/* void flush_all(void): clean and invalidate every data and unified cache level
 * by set and way, from CLIDR and CCSIDR, then the instruction cache. */
    .syntax unified
    .arm
    .arch armv7-a
    .text
    .global flush_all
flush_all:
    push {r4-r11, lr}
    dmb
    mrc p15, 1, r0, c0, c0, 1       @ CLIDR
    ubfx r3, r0, #24, #3            @ level of coherency
    mov r10, #0                     @ level, already shifted left by one
1:  cmp r10, r3, lsl #1
    bhs 5f
    add r2, r10, r10, lsr #1        @ 3 x level
    lsr r1, r0, r2
    and r1, r1, #7
    cmp r1, #2                      @ no data cache at this level
    blo 4f
    mcr p15, 2, r10, c0, c0, 0      @ CSSELR
    isb
    mrc p15, 1, r1, c0, c0, 0       @ CCSIDR
    and r2, r1, #7
    add r2, r2, #4                  @ log2(line size)
    ubfx r4, r1, #3, #10            @ ways - 1
    clz r5, r4                      @ way position
    ubfx r7, r1, #13, #15           @ sets - 1
2:  mov r9, r4
3:  orr r11, r10, r9, lsl r5
    orr r11, r11, r7, lsl r2
    mcr p15, 0, r11, c7, c14, 2     @ DCCISW
    subs r9, r9, #1
    bge 3b
    subs r7, r7, #1
    bge 2b
4:  add r10, r10, #2
    b 1b
5:  mov r0, #0
    mcr p15, 2, r0, c0, c0, 0
    dsb
    mcr p15, 0, r0, c7, c5, 0       @ ICIALLU
    mcr p15, 0, r0, c7, c5, 6       @ BPIALL
    dsb
    isb
    pop {r4-r11, pc}
