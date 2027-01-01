/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Input service (M5): key ladder, Power key (PLAYON = the wheel press) and the
 * volume wheel, turned into an event queue plus a lossless wheel counter.
 * MUNIX specs display_input.md § Interfaces (Input service), § Key ladder,
 * § Power key, § Volume wheel; requirements R-IN-4, R-IN-7, R-IN-9.
 *
 * One task samples the ladder (SAR-ADC channel 1) every 1 ms and owns the
 * SAR-ADC: it also samples the battery (channel 0) every 10 ms and any extra
 * channels asked for with input_adc_watch(). The wheel is sampled by SysTick at
 * INPUT_WHEEL_HZ above the kernel's interrupt mask.
 *
 * Single consumer: input_get() and input_wheel_take() from one task only.
 */
#ifndef MUNIX_INPUT_H
#define MUNIX_INPUT_H

#include <stdint.h>
#include "config.h"
#include "munix/kernel.h"

#define INPUT_KEY_POWER   ((uint8_t)KEY_COUNT)   /* PLAYON, after the ladder keys */
#define INPUT_KEY_COUNT   (KEY_COUNT + 1)
#define INPUT_WHEEL_HZ    10000u                 /* lost no step on fast spins (M5) */
#define INPUT_QUEUE_LEN   32u

enum input_type {
    INPUT_PRESS = 1,
    INPUT_LONG = 2,
    INPUT_REPEAT = 3,
    INPUT_SHORT_RELEASE = 4,
    INPUT_LONG_RELEASE = 5,
};

struct input_event {
    uint32_t t_ms;                               /* port clock, ms */
    uint8_t key;                                 /* enum board_key or INPUT_KEY_POWER */
    uint8_t type;                                /* enum input_type */
    uint16_t aux;                                /* press: settled ADC code (ladder);
                                                    release: hold time in 10 ms units */
};

struct input_timing {
    uint16_t press_ms;                           /* decide the ladder key this long after it leaves "released" */
    uint16_t long_ms;                            /* press -> long */
    uint16_t repeat_ms;                          /* repeat period after long */
    uint16_t power_debounce_ms;                  /* PLAYON level stable this long */
    uint16_t wheel_mask_ms;                      /* drop wheel detents while PLAYON is high and this long after */
};
/* press 20 ms: the ladder settles in up to 13 ms (M5); long / repeat as stock nominal */
#define INPUT_TIMING_DEFAULT { 20u, 400u, 120u, 20u, 100u }

struct input_stats {
    uint32_t events, dropped;                    /* queued / lost on a full queue */
    uint32_t glitches;                           /* ladder excursions that never settled */
    uint32_t wheel_invalid;                      /* samples with both phases changed */
    uint32_t wheel_masked;                       /* detents dropped around a wheel press */
    uint32_t wheel_samples;
    uint32_t adc_errors;
    int32_t  wheel_x4;                           /* raw x4 position */
    uint8_t  wheel_state;                        /* bit 0 A, bit 1 B */
    uint32_t wheel_irqs, wheel_runs;             /* low-wake: GPIO2 edge interrupts, sampling runs started */
    uint32_t slow_ticks;                         /* low-wake: 10 ms ladder ticks */
};

/* Before k_start(): pins, SysTick, the service task. notify / bits: signalled
   on every queued event and every wheel detent (notify may be NULL). */
void input_init(uint32_t core_hz, uint8_t prio, const struct input_timing *tm,
                struct k_task *notify, uint32_t bits);
/* The SysTick reload after a core clock change. */
void input_set_core_hz(uint32_t core_hz);

int input_get(struct input_event *ev);          /* 1 = got one, 0 = empty */
int32_t input_wheel_take(void);                 /* detents since the last call, + = volume up */

int input_key_down(void);                       /* decided key held now, or KEY_NONE */
int input_power_down(void);                     /* debounced PLAYON */
uint32_t input_power_held_ms(void);             /* 0 when up */
int input_adc_last(unsigned ch);                /* last code, -1 if never sampled */
uint32_t input_battery_mv(void);                /* mean of the last 16 channel-0 samples; 0 = unknown: no answer for 10 s */
void input_adc_watch(uint32_t mask);            /* extra channels sampled every 50 ms */
void input_get_stats(struct input_stats *s);
/* low-wake mode (design review I2): the wheel's 10 kHz sampling only while it moves (GPIO2 edge interrupts start
   it), the key ladder every 10 ms at rest. On from input_init() (image option input.lowwake, default 1) since T12
   passed on the device (2026-12-21: every detent counted, slow and fast; keys as immediate; at rest 202 task
   switches a second instead of 2002, no wheel samples); 0 = the M5-proven fixed sampling. */
void input_set_lowwake(int on);
void input_clear_stats(void);
const char *input_key_name(unsigned key);
const char *input_type_name(unsigned type);

#endif
