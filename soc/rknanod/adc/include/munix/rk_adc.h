/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* SAR-ADC: one conversion at a time, the caller waits (about 13 us at the
 * 1 MHz converter clock). Not reentrant: one user, or the caller serialises. */
#ifndef MUNIX_RK_ADC_H
#define MUNIX_RK_ADC_H

#include <stdint.h>

#define RK_ADC_MAX     1023u
#define RK_ADC_TIMEOUT (-1)

/* Ungate, release the reset, converter clock 24 MHz / 24 = 1 MHz (what the
 * loader leaves), power the converter up. */
void rk_adc_init(void);
/* One conversion of channel ch (0..7). Returns the 10-bit code, or
 * RK_ADC_TIMEOUT if no end of conversion within about 200 us. */
int rk_adc_read(unsigned ch);
/* 1: a read from a task sleeps through the conversion (k_park) and the end-of-conversion interrupt (NVIC line 20)
 * wakes it, instead of polling the flag (design review I3). One reading task at a time, and while it is on every
 * read must come from a task (the interrupt takes the flag). 0: polled again, the line disabled. */
void rk_adc_sleep_waits(int on);
/* Conversions that ended by the busy bit instead of the end-of-conversion
 * flag (diagnostic: should stay 0). */
uint32_t rk_adc_flag_misses(void);

#endif
