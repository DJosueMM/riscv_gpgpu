// Diagnostic-only variant: 3 real RV32I ALU instructions (raw-encoded so the
// compiler can't constant-fold/optimize them away) then HALT, still zero
// memory access. Isolates whether the decode loop can advance past its
// FIRST instruction at all (kria_sentinel_nomem.cpp only ever dispatches
// one instruction, so it can't test this) - independent of whether the hang
// is specific to the memory round-trip.
extern "C" void kria_sentinel_multi_nomem() {
    asm volatile(
        ".word 0x00100093\n"   // addi x1, x0, 1
        ".word 0x00108093\n"   // addi x1, x1, 1
        ".word 0x00108093\n"   // addi x1, x1, 1
        ".word 0x0000302b\n"   // custom-1 funct3=3: HALT
        ::: "memory");
}
