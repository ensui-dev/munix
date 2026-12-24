/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The EQ as a core-B DSP stage (module ABI 1.4, munix/coreb_module.h struct coreb_dsp; services.md § 10). The
 * parameters are the coefficients its core-A half made for the output rate (services/eq, struct peq_params); the
 * filter is munix/peq.h. Parameters that leave it flat (no bands, unity preamp) make it an identity: the executive
 * then skips it and the samples pass untouched (bit-perfect).
 */
#include "munix/coreb_module.h"
#include "munix/peq.h"

static struct peq q;

static int stage_configure(const void *params, uint32_t len, uint32_t rate, unsigned channels)
{
    (void)rate;                                 /* the coefficients were made for it by core A */
    (void)channels;
    const struct peq_params *p = (const struct peq_params *)params;
    if (len < PEQ_PARAMS_LEN(0) || p->nbands > PEQ_BANDS || len != PEQ_PARAMS_LEN(p->nbands))
        return -1;
    for (uint32_t i = 0; i < p->nbands; i++)
        q.c[i] = p->c[i];
    q.nbands = p->nbands;                       /* the filter state is kept, as the built-in EQ kept it */
    q.pre = p->pre;
    return peq_active(&q) ? 0 : COREB_DSP_IDENTITY;
}

static void stage_run(int32_t *pcm, uint32_t frames, unsigned channels)
{
    peq_run(&q, pcm, frames, channels);
}

static void stage_reset(void)
{
    peq_reset(&q);
}

__attribute__((section(".module_entry"), used))
const struct coreb_dsp coreb_dsp_entry = {
    COREB_DSP_MAGIC, COREB_MOD_ABI, PEQ_ID, stage_configure, stage_run, stage_reset,
};
