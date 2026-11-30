#include <stdint.h>

#ifndef MODULAR_SENTINEL_DATA_BASE
#define MODULAR_SENTINEL_DATA_BASE 0x1000u
#endif

/* No runtime, stack, calls, or return path: only HALT is hand encoded. */
__attribute__((noreturn)) void modular_sentinel(void)
{
    volatile uint32_t *const first = (volatile uint32_t *)MODULAR_SENTINEL_DATA_BASE;
    volatile uint32_t *const second = (volatile uint32_t *)(MODULAR_SENTINEL_DATA_BASE + 4u);
    *first = 0x1123u;
    uint32_t loaded = *first;
    *second = loaded;
    __asm__ volatile (".word 0x0000302b" ::: "memory");
    __builtin_unreachable();
}