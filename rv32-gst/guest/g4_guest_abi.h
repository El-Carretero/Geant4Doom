#ifndef G4_GUEST_ABI_H
#define G4_GUEST_ABI_H

#include <stdint.h>

enum G4HostCall {
    G4_EXIT = 0x100,
    G4_CONSOLE = 0x101,
    G4_WAD_SIZE = 0x102,
    G4_WAD_READ = 0x103,
    G4_PRESENT = 0x104,
    G4_NEXT_KEY = 0x105,
    G4_TIME_MS = 0x106,
    G4_SLEEP_MS = 0x107,
    G4_OPTIONS = 0x108
};

static inline int32_t g4_host(uint32_t operation, uint32_t first, uint32_t second,
                              uint32_t third, uint32_t fourth)
{
    register uint32_t a0 __asm__("a0") = first;
    register uint32_t a1 __asm__("a1") = second;
    register uint32_t a2 __asm__("a2") = third;
    register uint32_t a3 __asm__("a3") = fourth;
    register uint32_t a7 __asm__("a7") = operation;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return (int32_t)a0;
}

static inline uint32_t g4_milliseconds(void)
{
    return (uint32_t)g4_host(G4_TIME_MS, 0, 0, 0, 0);
}

#endif
