/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The EQ stage for the player: munix/eq.h eq_stage. */
#include "munix/eq.h"

extern const uint8_t eq_peq_mmod[], eq_peq_mmod_end[];
const struct player_dsp eq_stage = { PEQ_ID, eq_peq_mmod, eq_peq_mmod_end, eq_params, eq_set_block, EQ_BLOCK_MAX,
                                     eq_cut, 0 };
