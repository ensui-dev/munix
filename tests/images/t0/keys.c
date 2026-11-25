/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Run-time keys (specs test_images.md § Run-time keys; ladder table from the
 * board manifest, display_input.md § Key ladder) and the Power key.
 *
 * Safety rules, stricter than the spec's minimum (see NOTES.md):
 *  - keys are armed only after 3 s of uptime AND 1 s of continuous "released"
 *    readings, so a stuck or misread ADC can never fire an action at boot and
 *    a reset action can never turn into a reboot loop;
 *  - an action fires once per press, after 300 ms of the same key, and the key
 *    must be released before the next one;
 *  - D-pad Right (the loader key) is never an action;
 *  - Power: armed after 5 s of uptime and 200 ms of Power released; a 2 s hold
 *    powers off. With USB the board stays powered by VBUS; then T0 restores
 *    POWERHOLD once Power is released and carries on.
 */
#include "t0.h"

struct ladder { uint16_t lo, hi; uint8_t key; };
static const struct ladder ladder[BOARD_KEY_LADDER_N] = BOARD_KEY_LADDER_INIT;
static const char *const key_names[KEY_COUNT] = BOARD_KEY_NAMES_INIT;

#define ADC_TIMEOUT_US   1000u
#define ARM_UPTIME_MS    3000u
#define ARM_RELEASED     100u   /* samples (10 ms) */
#define PRESS_SAMPLES    30u
#define RELEASE_SAMPLES  20u
#define PWR_ARM_MS       5000u
#define PWR_ARM_SAMPLES  20u
#define PWR_HOLD_SAMPLES 200u

static int adc_ok = 1;
static unsigned adc_fail;
static unsigned released_run, same_run;
static int armed, cur_key, fired, need_release;
static unsigned pwr_low_run, pwr_high_run;
static int pwr_armed;

int keys_adc_ok(void) { return adc_ok; }

/* One single conversion (TRM ch17.6): power down with the channel selected,
 * then power up (bit 3) and start (bit 4). */
int adc_sample(unsigned ch, uint32_t *out)
{
    REG32(RK_SARADC_BASE + SARADC_CTRL) = SARADC_CTRL_CH(ch);   /* power down, select */
    tb_delay_us(2);
    REG32(RK_SARADC_BASE + SARADC_CTRL) = SARADC_CTRL_CH(ch) | SARADC_CTRL_POWER | SARADC_CTRL_START;
    tb_delay_us(30);
    uint32_t t0 = tb_now();
    while (REG32(RK_SARADC_BASE + SARADC_STAS) & 1u)
        if (tb_now() - t0 > ADC_TIMEOUT_US * TICKS_PER_US)
            return 0;
    *out = REG32(RK_SARADC_BASE + SARADC_DATA) & 0x3FFu;
    return 1;
}

static int classify(uint32_t code)
{
    if (code >= BOARD_KEY_RELEASED)
        return KEY_NONE;
    for (unsigned i = 0; i < BOARD_KEY_LADDER_N; i++)
        if (code >= ladder[i].lo && code <= ladder[i].hi)
            return ladder[i].key;
    return -1;  /* in a gap: no new sample */
}

void keys_init(void)
{
    /* SAR-ADC: the loader leaves it powered with a 1 MHz clock; make sure its
     * clocks are on and it is out of reset (harmless if already so). */
    cru_gate(CLK_PCLK_SARADC, 0);
    cru_gate(CLK_SARADC, 0);
    cru_reset(RST_SARADC, 0);
    gpio_set_input(BOARD_PIN_POWER_KEY);
}

void power_off(void)
{
    con_kv("POWER_OFF", 1);
    con_flush(200);
    T0P->last_action = ACT_POWER_OFF;
    PMU_REG(PMU_SYS_REG(0)) = T0_REG0_TAG | ACT_POWER_OFF;
    backlight(0);
    gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
    /* On battery the supply drops here. With USB, VBUS keeps us running. */
    uint32_t t0 = tb_now();
    while (gpio_read(BOARD_PIN_POWER_KEY) == BOARD_POWER_KEY_ACTIVE_HIGH ||
           tb_now() - t0 < 1000u * TICKS_PER_MS) {
        if (gpio_read(BOARD_PIN_POWER_KEY) == BOARD_POWER_KEY_ACTIVE_HIGH)
            t0 = tb_now();
        con_poll();
    }
    gpio_write(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    con_kv("POWER_OFF_HELD_BY_VBUS", 1);
    pwr_armed = 0;
    pwr_low_run = pwr_high_run = 0;
}

static void poll_power(uint32_t up)
{
    int pressed = gpio_read(BOARD_PIN_POWER_KEY) == BOARD_POWER_KEY_ACTIVE_HIGH;
    if (!pressed) {
        pwr_high_run = 0;
        if (pwr_low_run < PWR_ARM_SAMPLES)
            pwr_low_run++;
        if (!pwr_armed && up >= PWR_ARM_MS && pwr_low_run >= PWR_ARM_SAMPLES) {
            pwr_armed = 1;
            con_kv("POWER_ARMED", 1);
        }
        return;
    }
    pwr_low_run = 0;
    if (pwr_armed && ++pwr_high_run >= PWR_HOLD_SAMPLES)
        power_off();
}

void keys_poll(void)
{
    uint32_t up = tb_uptime_ms();
    poll_power(up);
    if (!adc_ok)
        return;
    uint32_t code;
    if (!adc_sample(BOARD_ADC_KEY_LADDER, &code)) {
        if (++adc_fail >= 10) {
            adc_ok = 0;
            con_kv("KEYS_DISABLED_ADC_TIMEOUT", adc_fail);
        }
        return;
    }
    adc_fail = 0;
    int k = classify(code);
    if (k < 0)
        return;
    if (k == KEY_NONE) {
        if (released_run < 0xFFFFu)
            released_run++;
        if (released_run >= RELEASE_SAMPLES)
            need_release = 0;
        if (!armed && up >= ARM_UPTIME_MS && released_run >= ARM_RELEASED) {
            armed = 1;
            con_kv("KEYS_ARMED", 1);
        }
        cur_key = KEY_NONE;
        same_run = 0;
        fired = 0;
        return;
    }
    released_run = 0;
    if (k != cur_key) {
        cur_key = k;
        same_run = 0;
        fired = 0;
    }
    if (++same_run < PRESS_SAMPLES || fired)
        return;
    fired = 1;
    con_kv_str("KEY", key_names[k]);
    con_kv("KEY_ADC", code);
    if (!armed || need_release) {
        con_kv("KEY_IGNORED_NOT_ARMED", (uint32_t)k);
        return;
    }
    need_release = 1;
    if (k == BOARD_LOADER_KEY) {
        con_kv("KEY_IGNORED_LOADER_KEY", (uint32_t)k);
        return;
    }
    action_run(k);
}
