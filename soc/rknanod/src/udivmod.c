/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * 64-bit unsigned division, our own implementation, so that no compiler runtime
 * library is linked into MUNIX (the kernel side must be 100 % our own code).
 *
 * Run-time ABI for the Arm Architecture: __aeabi_uldivmod takes the dividend in
 * r0:r1 and the divisor in r2:r3, and returns the quotient in r0:r1 and the
 * remainder in r2:r3. C cannot return four registers, so a small assembly entry
 * calls munix_udivmod64() and loads the remainder into r2:r3.
 *
 * Division by zero returns quotient 0xFFFFFFFFFFFFFFFF and remainder = dividend
 * (no trap): callers must not rely on it.
 */
#include <stdint.h>

uint64_t munix_udivmod64(uint64_t n, uint64_t d, uint64_t *rem);

uint64_t munix_udivmod64(uint64_t n, uint64_t d, uint64_t *rem)
{
    if (d == 0) {
        *rem = n;
        return UINT64_MAX;
    }
    /* Fast path: both fit in 32 bits (the Cortex-M3 has a 32-bit UDIV). */
    if ((n >> 32) == 0 && (d >> 32) == 0) {
        uint32_t n32 = (uint32_t)n, d32 = (uint32_t)d;
        uint32_t q32 = n32 / d32;
        *rem = n32 - q32 * d32;
        return q32;
    }
    /* Restoring shift-subtract, one quotient bit per step. */
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= (uint64_t)1 << i;
        }
    }
    *rem = r;
    return q;
}

#if defined(__arm__)  /* host builds (unit test) compile only the C part */
__attribute__((naked)) void __aeabi_uldivmod(void)
{
    __asm__ volatile(
        "push   {r4, lr}        \n"
        "sub    sp, sp, #16     \n"   /* 8 + 16 bytes: stack stays 8-byte aligned */
        "add    r4, sp, #8      \n"   /* r4 = &remainder                          */
        "str    r4, [sp]        \n"   /* third argument goes on the stack         */
        "bl     munix_udivmod64 \n"
        "ldr    r2, [sp, #8]    \n"
        "ldr    r3, [sp, #12]   \n"
        "add    sp, sp, #16     \n"
        "pop    {r4, pc}        \n");
}
#endif
