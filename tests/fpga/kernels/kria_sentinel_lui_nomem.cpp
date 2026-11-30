// Diagnostic-only variant: the real kria_sentinel kernel's exact first 3
// instructions (LUI/ADDI/LUI - building the value and address constants)
// but WITHOUT the SW that follows them in the real kernel, then HALT.
// Isolates whether LUI decode itself is the problem or specifically the
// SW/memory round-trip that follows it.
extern "C" void kria_sentinel_lui_nomem() {
    asm volatile(
        ".word 0x47504537\n"   // lui  a0, 0x47504
        ".word 0x75050513\n"   // addi a0, a0, 0x750
        ".word 0x000105b7\n"   // lui  a1, 0x10
        ".word 0x0000302b\n"   // custom-1 funct3=3: HALT
        ::: "memory");
}
