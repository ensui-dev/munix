/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The start of a firmware. The part above (a product) writes firmware_start(); everything before it is the same for all. */
#ifndef MUNIX_SYSTEM_H
#define MUNIX_SYSTEM_H

#include <stdint.h>

/* supplied by the firmware: create the first tasks, start the services that start before the scheduler (input_init).
   Clocks run at core_hz, the kernel is ready, interrupts are off. Return: the scheduler starts, and the watchdog with it
   (tasks that register with k_wd_register must check in) */
void firmware_start(uint32_t core_hz);

/* how the last run ended, kept through a reset but not through switching off. SYS_END_FAULT | 12: a store through a null
   pointer (option null_watch) */
enum { SYS_END_NONE = 0, SYS_END_WATCHDOG = 0x10, SYS_END_FAULT = 0x20, SYS_END_IRQ = 0x30, SYS_END_CORRUPT = 0x40 };
struct system_last {
    uint32_t boots, code, phase;                 /* boots: 1 after switching on; code: SYS_END_* | detail */
    uint32_t where[3];                           /* SYS_END_FAULT: the instruction, the return address, the fault bits (CFSR); else 0 */
};
const struct system_last *system_last(void);
/* goes up when a warning of the watchdog has ended well. The warning switched the amplifier off: whoever owns the sound
   switches it on again now, and not before, or the restart would be heard */
extern volatile uint32_t system_hushed;
/* a note for that record: what the firmware is doing (any number) */
void system_phase(uint32_t phase);

/* off: the supply let go. With USB power in it stays dark until a new press of the key that down() reads, then starts
   again. before_restart (may be NULL) then stops what must not run into a restart (USB). Call from a task, the
   screen and the sound already off */
void system_power_off(int (*down)(void), void (*before_restart)(void)) __attribute__((noreturn));

#endif
