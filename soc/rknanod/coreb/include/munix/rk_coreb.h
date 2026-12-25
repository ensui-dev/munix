/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B control from core A (specs dualcore.md § Behaviour 1-2, § Interfaces).
 *
 * Typical start:  rk_mbox_init(); rk_coreb_power_on(); rk_coreb_set_clock();
 *                 rk_coreb_load(); rk_coreb_ctrl_init(); rk_coreb_release();
 *                 then wait for the READY event (B->A doorbell ch0).
 * Kill switch:    rk_coreb_hold() (reset) always works, whatever core B does.
 *
 * Not thread-safe: one owner task drives core B. Times are TIMER ch1 ticks.
 */
#ifndef MUNIX_RK_COREB_H
#define MUNIX_RK_COREB_H

#include <stdint.h>
#include "munix/coreb_proto.h"

#define RK_COREB_ESTATE   (-1)  /* wrong state (e.g. core B not held) */
#define RK_COREB_ETIMEOUT (-2)
#define RK_COREB_EVERIFY  (-3)  /* read-back after the copy differs */
#define RK_COREB_ESIZE    (-4)
#define RK_COREB_EFORMAT  (-5)  /* not a module container this build can load */

/* GRF_SOC_STATUS1, core B: bit 0 sleeping, 1 sleepdeep, 2 lockup, 3 halted */
#define RK_COREB_HW_LOCKUP 0x4u

/* Mailbox: clock on, reset pulsed, both INTEN registers 0, status cleared. */
void rk_mbox_init(void);
/* Ring core B: DSB, then CMD, then DAT of A->B channel ch. */
void rk_mbox_ring(unsigned ch, uint32_t cmd, uint32_t dat);
/* B->A side, owned by core A: enable / acknowledge channel ch. */
void rk_mbox_enable(unsigned ch);
void rk_mbox_ack(unsigned ch);

/* PD_HIGH on (polls PMU_PWRDN_ST), its clocks on (core B's bus clock
 * included), infrastructure resets released, core B, HIFIACC and DMAC2 held
 * in reset. *took = ticks spent
 * waiting for the power domain (0 if it was already on). */
int rk_coreb_power_on(uint32_t timeout, uint32_t *took);
/* Core B held, PD_HIGH resets asserted and clocks gated, domain powered down.
 * HIGHRAM contents are lost. */
int rk_coreb_power_off(uint32_t timeout, uint32_t *took);
int rk_coreb_powered(void);
/* Gate / ungate only the HIGHRAM bank clocks (core B must be held). */
void rk_coreb_gate_ram(int off);

/* Core B clock: the PLL output divided down to at most max_hz (divider 1..8);
 * core B must be held. Returns the resulting frequency, 0 if unknown. */
uint32_t rk_coreb_set_clock(uint32_t max_hz);
/* HIFIACC + DMAC2 clocks on and resets pulsed (1), or held in reset and gated (0): only when a module mode uses
   them (executive service hifi_lpc); after rk_coreb_power_on() */
void rk_coreb_hifi(int on);

/* Kill switch: assert core B's reset. Its bus clock stays on while PD_HIGH
 * is powered: HIGHRAM and the mailbox status logic need it. */
void rk_coreb_hold(void);
int rk_coreb_held(void);
/* Copy the embedded executive into its slot and verify it (core B held). */
int rk_coreb_load(void);
uint32_t rk_coreb_exec_size(void);
/* Fresh control block: magic, ABI, clocks, empty rings, test addresses 0. */
struct coreb_ctrl *rk_coreb_ctrl_init(uint32_t core_b_hz);
/* Clear both mailbox status registers, wait 5 us, release core B. */
void rk_coreb_release(void);
/* TIMER ch1's raw low word just before the last release (24 MHz down-counter; with the control block's t_reset /
   t_ready: core B's start-up split) */
extern volatile uint32_t rk_coreb_t_release;
uint32_t rk_coreb_hw_status(void);

/* A placed codec module or DSP stage (rk_coreb_module_place, rk_coreb_dsp_place). */
struct rk_coreb_mod {
    uint32_t entry;                     /* its struct coreb_module (COREB_R_MODULE w[1]) or coreb_dsp */
    uint32_t formats[2];
    uint32_t code_size, data_size;      /* data_size includes the bss */
    char name[13];
};
/* Check an .mmod container (coreb_module.h), copy it into code / data slot `slot`, zero the bss, relocate.
 * A container read into the code slot itself keeps its code where it lies (64 bytes in; out->entry tells).
 * The executive must not be using the slot. 0, RK_COREB_EFORMAT, RK_COREB_ESIZE or RK_COREB_EVERIFY (CRC). */
int rk_coreb_module_place(unsigned slot, const void *blob, uint32_t len, struct rk_coreb_mod *out);
/* The same for a DSP stage (module ABI 1.4): its code at COREB_DSP_CODE + code_off, its data at COREB_DSP_DATA +
 * data_off (both multiples of 8), within the DSP areas. out->entry is its struct coreb_dsp (COREB_R_DSP SET w[2]),
 * out->formats[0] its id; code_size / data_size tell the caller where the next stage may go. The executive must not
 * be running a stage placed there. */
int rk_coreb_dsp_place(uint32_t code_off, uint32_t data_off, const void *blob, uint32_t len, struct rk_coreb_mod *out);

static inline struct coreb_ctrl *rk_coreb_ctrl(void)
{
    return (struct coreb_ctrl *)COREB_CTRL_ADDR;
}

#endif
