/*
 * startup.S - CAT Bootloader 2 reset entry (CPU address 0x00000000).
 *
 * Stays in machine mode and uses no interrupts (USB is polled), so there is no vector table.
 * Any trap (exception) restarts the chip with a system reset; the bootloader then decides
 * again where to go.
 */
#define PFIC_CFGR       0xE000E048
#define PFIC_KEY_RESET  0xBEEF0080   /* NVIC_KEY3 | SYSRESET (core_riscv.h NVIC_SystemReset) */

    .section .init, "ax", @progbits
    .global _start
_start:
.option push
.option norelax
    la      gp, __global_pointer$
.option pop
    la      sp, _eusrstack
    la      t0, trap
    csrw    mtvec, t0               /* direct mode: every trap goes to `trap` */

    /* .data (normally empty) */
    la      a0, _data_lma
    la      a1, _data_vma
    la      a2, _edata
1:  bgeu    a1, a2, 2f
    lw      t0, 0(a0)
    sw      t0, 0(a1)
    addi    a0, a0, 4
    addi    a1, a1, 4
    j       1b
2:
    /* .bss */
    la      a0, _sbss
    la      a1, _ebss
3:  bgeu    a0, a1, 4f
    sw      zero, 0(a0)
    addi    a0, a0, 4
    j       3b
4:
    j       main

    .align  2
trap:
    li      t0, PFIC_CFGR
    li      t1, PFIC_KEY_RESET
    sw      t1, 0(t0)
5:  j       5b
