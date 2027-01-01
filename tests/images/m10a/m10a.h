/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#ifndef M10A_H
#define M10A_H
#include <stdint.h>

enum { M_RUN, M_NVIC, M_UDF, M_ARM, M_DIV0, M_STACK, M_HANG, M_CPSID, M_BADARG, M_SVC1, M_SYSTICK, M_EXIT7, M_KWRITE,
       M_BELOW, M_AWAY, M_COND, M_RETURN, M_EDGE, M_LOW, M_COUNT };

void m10a_app(void *arg);
extern uint32_t *const m10a_stack_low;      /* its lowest word */
extern uint32_t *const m10a_stack_end;      /* the first word past the app's stack; 64 bytes of its arena follow */
extern volatile uint32_t m10a_victim;       /* a word of kernel data the app overwrites in M_KWRITE */

#endif
