/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Does this code keep to its own memory? Read before every start of a native app from a file: this chip has no memory
   protection, so the code itself has to be of a kind that can't reach anything else. Whoever built it isn't trusted.

   The rules. The code lies in a window of 2^c bytes aligned to its size, the data in one of 2^k bytes, aligned too, with
   `slop` bytes of the app's own behind it.
   - r11 is the data pointer: memory is only reached as [r11, #offset], and only BFI r11, Rn, #0, #k writes r11, which leaves
     its upper bits as the kernel set them. r10 is the same for computed jumps: BFI r10, Rn, #4, #(c - 4), so it always
     points at a multiple of 16 in the code.
   - Nothing reads or writes SP; LR is written by calls only; the PC by branches, BX lr, BX r10 and BLX r10 only.
   - No instruction and no IT block crosses a multiple of 16; a branch goes to an instruction, never into one or into an IT block.
   - What isn't listed in the table is refused, also what the architecture leaves undefined or unpredictable.
   No rule relies on an instruction being skipped. */
#ifndef MUNIX_APPCHECK_H
#define MUNIX_APPCHECK_H
#include <stdint.h>

enum {
    APPCHECK_OK = 0,
    APPCHECK_SIZE,                               /* not a multiple of 16, nothing, or more than the window */
    APPCHECK_CODE,                               /* an instruction that isn't in the table, or with an operand it may not have */
    APPCHECK_CROSS,                              /* crosses a multiple of 16 */
    APPCHECK_IT,                                 /* not allowed inside an IT block, or not there */
    APPCHECK_TARGET,                             /* a branch to where no instruction begins */
    APPCHECK_END,                                /* runs on past the last instruction */
};
struct appcheck {
    uint8_t c, k;                                /* the windows: 2^c and 2^k bytes; c 5..16, k 5..20 */
    uint16_t slop;                               /* 64..4096 */
    uint32_t *map;                               /* size / 64 words, rounded up: overwritten */
};
/* APPCHECK_OK, or why not; *at = where in the code */
int appcheck(const uint16_t *code, uint32_t size, const struct appcheck *a, uint32_t *at);
#endif
