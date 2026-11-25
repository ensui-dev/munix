/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T0 "hello": proves that a MUNIX image boots through the stock IDB loader,
 * and reports CPU features, the loader handoff state and reset behaviour.
 * Plan: MUNIX specs test_images.md § Common design and § T0.
 */
#include "t0.h"

#define MAX_VERDICTS 8u
static struct blink_value verdicts[MAX_VERDICTS];

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    /* T0 step 1 first: read the handoff state (SCB, SysTick and NVIC as found
     * included) before any write. Interrupts are already masked by
     * Reset_Handler; the only access that can fault (boot ROM word) goes
     * through probe_read. */
    probes_snapshot(st);

    /* Startup 1: stop SysTick, clear SHCSR, disable and un-pend every NVIC
     * line. PRIMASK stays set for the whole run. */
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();

    /* Startup 3: POWERHOLD stays high; Bluetooth module off (GPIO2_7 low) so
     * console text reaches no powered receiver. GPIO function for the pins we
     * drive or read: GPIO2_A4 (backlight), A5 (power key), A7 (BT power). */
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);   /* bits 15:14, 11:10, 9:8 = gpio */
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);   /* lit: first sign of life */

    /* Startup 4: time base on TIMER ch1 / 24 MHz. Startup 5: no watchdog. */
    tb_init();
    (void)tb_uptime_ms();

    con_init();
    con_line("");
    con_kv_str("HELLO", "munix-t0 " MUNIX_BOARD);

    keys_init();
    probes_persistence();       /* step 2 */
    probes_cpu();               /* step 3 */
    probes_clocks();            /* step 5 (the dump of step 4 is the snapshot) */
    probes_dump();              /* first full report */

    unsigned n = probes_verdicts(verdicts, MAX_VERDICTS);
    blink_init(verdicts, n);    /* step 7: verdict list on the backlight */

    uint32_t t_key = tb_now(), t_dump = tb_now();
    for (;;) {
        uint32_t now = tb_now();
        if (now - t_key >= 10u * TICKS_PER_MS) {        /* keys every 10 ms */
            t_key = now;
            keys_poll();
        }
        if (now - t_dump >= 1000u * TICKS_PER_MS) {     /* full dump every second */
            t_dump = now;
            if (con_enabled() && con_ring_empty())
                probes_dump();
        }
        blink_poll();
        con_poll();
    }
}
