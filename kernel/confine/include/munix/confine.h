/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Confined tasks: native code that nobody vouches for, on a chip without a memory protection unit. Before such a task
 * exists, the kernel reads its code and makes sure that every store and load stays in the task's data window and every
 * jump in its code (munix/appcheck.h has the rules). Checking and starting are one call: there is no way to start one
 * unchecked, and nothing is remembered from an earlier start.
 *
 * Whoever loads the app lays it out; what the check rests on is looked at here again and not taken from the caller:
 *
 *     code window, 2^code_bits bytes, aligned to its size: the code, then filled here with undefined instructions
 *     data window, 2^data_bits bytes, aligned to its size | slop | the system's stack for the task
 *
 * The task may name its data window and the slop in system calls, never its code nor the system's stack.
 */
#ifndef MUNIX_CONFINE_H
#define MUNIX_CONFINE_H
#include "munix/kernel.h"

#define K_CONFINED_SLOP  256u
#define K_CONFINED_ARG   64u                     /* what arg points to lies in the data window for at least so long */
#define K_CONFINED_STACK 1024u                  /* the system's stack for one */

/* Where confined tasks may lie at all: said once, while the system starts, by whoever divides its memory. A second call changes
   nothing. Without it none starts */
void k_confine_arena(uintptr_t base, uint32_t size);

struct k_confined {
    uintptr_t code, data;                       /* the windows */
    uint8_t code_bits, data_bits;               /* 8-16, 12-16 */
    uint32_t code_size;                         /* a multiple of 16 */
    uint32_t entry;                             /* offset of the first instruction, a multiple of 16, bit 0 set */
    /* 1 while the hardware still writes into lo..hi-1: code could change after the check. Needed. Asked about the whole
       arena, before the check and once more as the task is made: nothing else may be loaded into it meanwhile */
    int (*written)(uintptr_t lo, uintptr_t hi);
};
/* K_OK: it runs. K_EINVAL: the layout is wrong, or no task is free. K_ESTATE: the hardware still writes there. K_EFAULT: the
   code could leave its memory; *at says where. def: name, arg (in the data window), prio; the
   entry and the stack come from c. u: owner and owner_bits; the region comes from c. The upper code_size / 16 bytes of the data window (in
   whole words) are used for the check, and are 0 after it. Not from an interrupt: 16 KiB take milliseconds */
int k_task_start_confined(struct k_task *t, const struct k_task_def *def, const struct k_user_def *u, const struct k_confined *c, uint32_t *at);
#endif
