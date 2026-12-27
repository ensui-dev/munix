/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Two identical vector tables (16 system + 41 external = 57 words, 256-byte
 * aligned as ARMv7-M requires for a 57-entry table):
 *  - .vectors       placed by the linker at 0x03004000, the start of stage3
 *                   section 0 data: the IDB loader boots through it.
 *  - .text.vectors  placed at the start of section 0 code (0x03050000): a
 *                   table outside SYSRAM0, for tests that disturb SYSRAM0.
 *
 * Every entry is a weak symbol that defaults to the image's fault handler
 * (system exceptions) or Default_IRQ_Handler (PendSV, SysTick and the external
 * lines), so the kernel and drivers claim a vector by defining SVC_Handler,
 * PendSV_Handler, SysTick_Handler or rk_irqN_handler.
 */
#include <stdint.h>
#include "rknanod/memmap.h"
#include "rknanod/entry.h"

extern uint32_t __stack_top[];
void Reset_Handler(void);
void Fault_Handler(void);
void Default_IRQ_Handler(void);

/* GCC aliases must target a function of this file: these trampolines tail-call
 * the image's handlers (a single branch each). */
void rk_unclaimed_fault(void) { Fault_Handler(); }
void rk_unclaimed_irq(void) { Default_IRQ_Handler(); }

#define WEAK_ALIAS(name, target) void name(void) __attribute__((weak, alias(#target)))
WEAK_ALIAS(SVC_Handler, rk_unclaimed_fault);      /* unused until a kernel defines it */
WEAK_ALIAS(PendSV_Handler, rk_unclaimed_irq);
WEAK_ALIAS(SysTick_Handler, rk_unclaimed_irq);

#define IRQ_WEAK(n) WEAK_ALIAS(rk_irq##n##_handler, rk_unclaimed_irq)
IRQ_WEAK(0);  IRQ_WEAK(1);  IRQ_WEAK(2);  IRQ_WEAK(3);  IRQ_WEAK(4);  IRQ_WEAK(5);
IRQ_WEAK(6);  IRQ_WEAK(7);  IRQ_WEAK(8);  IRQ_WEAK(9);  IRQ_WEAK(10); IRQ_WEAK(11);
IRQ_WEAK(12); IRQ_WEAK(13); IRQ_WEAK(14); IRQ_WEAK(15); IRQ_WEAK(16); IRQ_WEAK(17);
IRQ_WEAK(18); IRQ_WEAK(19); IRQ_WEAK(20); IRQ_WEAK(21); IRQ_WEAK(22); IRQ_WEAK(23);
IRQ_WEAK(24); IRQ_WEAK(25); IRQ_WEAK(26); IRQ_WEAK(27); IRQ_WEAK(28); IRQ_WEAK(29);
IRQ_WEAK(30); IRQ_WEAK(31); IRQ_WEAK(32); IRQ_WEAK(33); IRQ_WEAK(34); IRQ_WEAK(35);
IRQ_WEAK(36); IRQ_WEAK(37); IRQ_WEAK(38); IRQ_WEAK(39); IRQ_WEAK(40);

#define VT_WORDS (16u + RK_IRQ_LINES)
#define IRQ_VEC(n) [16 + n] = (uintptr_t)rk_irq##n##_handler

#define VECTOR_TABLE_BODY                                                    \
    [0] = (uintptr_t)__stack_top,                                            \
    [1] = (uintptr_t)Reset_Handler,                                          \
    [2] = (uintptr_t)Fault_Handler,   /* NMI */                              \
    [3] = (uintptr_t)Fault_Handler,   /* HardFault */                        \
    [4] = (uintptr_t)Fault_Handler,   /* MemManage */                        \
    [5] = (uintptr_t)Fault_Handler,   /* BusFault */                         \
    [6] = (uintptr_t)Fault_Handler,   /* UsageFault */                       \
    [11] = (uintptr_t)SVC_Handler,                                           \
    [12] = (uintptr_t)Fault_Handler,  /* DebugMonitor */                     \
    [14] = (uintptr_t)PendSV_Handler,                                        \
    [15] = (uintptr_t)SysTick_Handler,                                       \
    IRQ_VEC(0),  IRQ_VEC(1),  IRQ_VEC(2),  IRQ_VEC(3),  IRQ_VEC(4),          \
    IRQ_VEC(5),  IRQ_VEC(6),  IRQ_VEC(7),  IRQ_VEC(8),  IRQ_VEC(9),          \
    IRQ_VEC(10), IRQ_VEC(11), IRQ_VEC(12), IRQ_VEC(13), IRQ_VEC(14),         \
    IRQ_VEC(15), IRQ_VEC(16), IRQ_VEC(17), IRQ_VEC(18), IRQ_VEC(19),         \
    IRQ_VEC(20), IRQ_VEC(21), IRQ_VEC(22), IRQ_VEC(23), IRQ_VEC(24),         \
    IRQ_VEC(25), IRQ_VEC(26), IRQ_VEC(27), IRQ_VEC(28), IRQ_VEC(29),         \
    IRQ_VEC(30), IRQ_VEC(31), IRQ_VEC(32), IRQ_VEC(33), IRQ_VEC(34),         \
    IRQ_VEC(35), IRQ_VEC(36), IRQ_VEC(37), IRQ_VEC(38), IRQ_VEC(39),         \
    IRQ_VEC(40)

_Static_assert(RK_IRQ_LINES == 41, "IRQ_VEC list must cover every line");

__attribute__((section(".vectors"), used, aligned(256)))
const uintptr_t rk_boot_vectors[VT_WORDS] = { VECTOR_TABLE_BODY };

__attribute__((section(".text.vectors"), used, aligned(256)))
const uintptr_t rk_code_vectors[VT_WORDS] = { VECTOR_TABLE_BODY };
