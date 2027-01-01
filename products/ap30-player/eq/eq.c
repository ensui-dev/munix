/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's EQ: the stage `PEQB` on core B (coreb/dsp/peq) with its core-A half (services/eq). The stored setting is
   applied at the start and whenever its key changes, so a UI only stores it (or sets it live with PL_DSP_SET). */
#include "munix/hooks.h"
#include "munix/eq.h"
#include "munix/settings.h"
#include "munix/svc_system.h"
#include "ap30_player.h"

/* core B's half lies in the slot's resource store (image.toml), not in the base */
static const struct player_dsp stage = { .id = PEQ_ID, .params = eq_params, .set = eq_set_block, .set_max = EQ_BLOCK_MAX,
                                         .cut = eq_cut, .res = "peq.mmod" };

static void apply(void)
{
    uint8_t blk[SET_VALUE_BYTES];
    int n = settings_get_key(ap30_settings(), SET_K_EQ, blk, sizeof blk);
    (void)eq_set_block(blk, n > 0 ? (uint32_t)n : 0u);
}
static void setting(void *ctx, uint16_t key) { (void)ctx; if (key == SET_K_EQ) apply(); }
static struct svc_hook hook = { .setting = setting };

static SVC_ONCE void early(void)
{
    if (ap30_dsp_add(&stage)) { ap30_log("EQ: NO ROOM FOR ITS STAGE"); return; }
    apply();
    hooks_add(&hook);
    ap30_can(SYSI_CAN_EQ);
}
SVC_PART(eq, PART_EARLY, early);
