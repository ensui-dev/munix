/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Interface between the SoC startup code and the image it boots. */
#ifndef MUNIX_RKNANOD_ENTRY_H
#define MUNIX_RKNANOD_ENTRY_H

#include <stdint.h>

/* Laid out by Reset_Handler on the stack (lowest address first). */
struct rk_entry_state {
    uint32_t msp;       /* SP as loaded from the vector table */
    uint32_t primask;   /* as found, before cpsid i */
    uint32_t faultmask;
    uint32_t basepri;
    uint32_t control;
};

#define RK_PROBE_FAULT 0xFA17FA17u

/* Provided by the image */
void munix_entry(const struct rk_entry_state *st) __attribute__((noreturn));
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr);
void irq_unexpected(uint32_t ipsr);

/* Provided by startup.S */
uint32_t probe_read(uint32_t addr);
extern const uint16_t probe_read_insn[];
void call_on_stack(void (*fn)(void), uint32_t sp_top);

extern const uintptr_t rk_boot_vectors[];
extern const uintptr_t rk_code_vectors[];

#endif
