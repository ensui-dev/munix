/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#ifndef MUNIX_M2_H
#define MUNIX_M2_H

#include <stdint.h>

/* PMU-SRAM record codes (high nibble of the first reported value) */
#define M2_REC_NONE       0u
#define M2_REC_WATCHDOG   1u    /* low nibble: id of the late critical task */
#define M2_REC_FAULT      2u    /* low nibble: exception number */
#define M2_REC_STRAY_IRQ  3u    /* low nibble: IRQ line & 15 */
#define M2_REC_BADREPLY   4u    /* an IPC reply had the wrong contents */

struct m2_value {
    uint32_t value;
    unsigned nibbles;
};

void m2_record(uint32_t code);
/* Blink one round of the list (docs/t0.md timing), using k_sleep(). */
void m2_blink_list(const struct m2_value *v, unsigned n);

#endif
