/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Integrity monitor (M11; specs architecture.md § 4.6 layer 3): without an MPU a user task can store anywhere, so
 * the kernel looks for the damage instead. Memory that never changes after boot (the kernel's code and read-only
 * data, the vector tables) is registered with kg_add(); its CRC-32 is kept per 4 KiB chunk. A monitor task, a
 * priority step above the apps so no app can starve it, checks one chunk per period and every task struct's seal;
 * a mismatch calls k_corrupt() with the chunk's address (or the task struct). With the defaults (one 4 KiB chunk
 * per 20 ms) 100 KiB of code are covered every half second for about 1.5 % of the CPU at 200 MHz.
 */
#ifndef MUNIX_KGUARD_H
#define MUNIX_KGUARD_H

#include <stdint.h>
#include "munix/kernel.h"

#define KG_CHUNK      4096u
#define KG_MAX_CHUNKS 64u               /* over all regions: 256 KiB */
#define KG_MAX_REGIONS 4u

struct kg_stats {
    volatile uint32_t passes;           /* complete passes over every region */
    volatile uint32_t chunks;           /* chunks checked */
    volatile uint32_t pass_ms;          /* the last pass took this long */
    volatile uint32_t seal_checks;      /* task structs checked by the monitor */
    uint32_t bytes;                     /* registered */
};
extern struct kg_stats kg_stats;

/* register [base, base + size) (4-byte aligned) as never changing; its reference CRCs are taken now. 0 = ok,
   < 0 = no room (more than KG_MAX_REGIONS regions or KG_MAX_CHUNKS chunks) or a bad range */
int kg_add(const void *base, uint32_t size);
/* one step: the next chunk and every task struct's seal; calls k_corrupt() on a mismatch; 1 = a pass ended */
int kg_step(void);
/* the monitor task (after kg_add, before or after k_start): one step every period_ms */
int kg_start(uint8_t prio, uint32_t period_ms);
/* the CRC-32 the monitor uses (IEEE 802.3, reflected) */
uint32_t kg_crc32(const void *p, uint32_t n);

#endif
