/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Two identical vector tables (16 system + 41 external = 57 words, 256-byte
 * aligned as ARMv7-M requires for a 57-entry table):
 *  - .vectors       placed by the linker at 0x03004000, the start of stage3
 *                   section 0 data: the IDB loader boots through it.
 *  - .text.vectors  placed at 0x03050000, the start of section 0 code: a
 *                   table outside SYSRAM0, for tests that disturb SYSRAM0.
 */
#include <stdint.h>
#include "rknanod/memmap.h"
#include "rknanod/entry.h"

extern uint32_t __stack_top[];
void Reset_Handler(void);
void Fault_Handler(void);
void Default_IRQ_Handler(void);

#define VT_WORDS (16u + RK_IRQ_LINES)

#define VECTOR_TABLE_BODY                                                    \
    [0] = (uintptr_t)__stack_top,                                            \
    [1] = (uintptr_t)Reset_Handler,                                          \
    [2] = (uintptr_t)Fault_Handler,   /* NMI */                              \
    [3] = (uintptr_t)Fault_Handler,   /* HardFault */                        \
    [4] = (uintptr_t)Fault_Handler,   /* MemManage */                        \
    [5] = (uintptr_t)Fault_Handler,   /* BusFault */                         \
    [6] = (uintptr_t)Fault_Handler,   /* UsageFault */                       \
    [11] = (uintptr_t)Fault_Handler,  /* SVCall: unused, treated as fault */ \
    [12] = (uintptr_t)Fault_Handler,  /* DebugMonitor */                     \
    [14] = (uintptr_t)Default_IRQ_Handler, /* PendSV */                      \
    [15] = (uintptr_t)Default_IRQ_Handler, /* SysTick */                     \
    [16 ... VT_WORDS - 1] = (uintptr_t)Default_IRQ_Handler

__attribute__((section(".vectors"), used, aligned(256)))
const uintptr_t rk_boot_vectors[VT_WORDS] = { VECTOR_TABLE_BODY };

__attribute__((section(".text.vectors"), used, aligned(256)))
const uintptr_t rk_code_vectors[VT_WORDS] = { VECTOR_TABLE_BODY };
