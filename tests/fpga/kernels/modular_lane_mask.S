// Independently assembled verification only, NEVER loaded by the runner.
// No lane-ID exists in the current modular system. Shared-address mask test.
.option norvc
.text
.globl _start
_start:
    lui x11, 0x60000
    addi x11, x11, 256
    addi x10, x0, 0x321
    sw x10, 0(x11)
    lw x12, 0(x11)
    addi x12, x12, 1
    sw x12, 64(x11)
    .word 0x0000302b