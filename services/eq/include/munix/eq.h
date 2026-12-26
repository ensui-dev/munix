/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The EQ's core-A half (D-032; specs services.md § 10): the bands and preamp a UI sets, turned into the coefficients
 * the core-B stage `PEQB` runs (coreb/dsp/peq, munix/peq.h) for each output rate, within a share of core B's time.
 * An image with the EQ lists eq_stage among the player's DSP stages; an image without it carries neither half.
 */
#ifndef MUNIX_EQ_H
#define MUNIX_EQ_H

#include <stdint.h>
#include "munix/eqcoef.h"
#include "munix/player.h"

/* the stage for player_cfg.dsp: the embedded peq.mmod and eq_params */
extern const struct player_dsp eq_stage;

/* up to PEQ_BANDS bands and a preamp in 0.1 dB (<= 0); n = 0 and preamp 0 turn it off (bit-perfect: core B skips the
   stage). Taken within a few ms while playing; recomputed for every new output rate (a band at or above half the new
   rate is left out, eq_st.skipped) */
void eq_set(const struct eq_band *bands, unsigned n, int16_t preamp_db10);

/* the EQ from a settings block (PL_DSP_SET for PL_DSP_EQ, = the settings key SET_K_EQ: u8 on, u8 n, i16 preamp,
   n x {u8 type, u32 f0, i16 gain, u16 q100}, little-endian); len 0 or on = 0: off. 0 taken, -1 refused (the EQ
   keeps what it had) */
#define EQ_BLOCK_MAX (4u + PEQ_BANDS * 9u)
int eq_set_block(const void *block, uint32_t len);

/* struct peq_params for env into out (the player's struct player_dsp params callback): its length, < 0 = too small */
int eq_params(const struct player_dsp_env *env, void *out, uint32_t max);

struct eq_stats {
    volatile uint32_t bands, skipped;           /* bands sent to core B; left out (over the budget or out of range) */
    volatile uint32_t cut;                      /* of those left out, the ones over the budget (for want of time) */
};
/* the player's struct player_dsp cut callback: eq_st.cut */
uint32_t eq_cut(void);
extern struct eq_stats eq_st;

#endif
