/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The EQ's core-A half: munix/eq.h. */
#include <stdint.h>
#include "munix/port.h"
#include "munix/eq.h"
#include "munix/peq.h"

struct eq_stats eq_st;

static struct eq_band eq_cfg[PEQ_BANDS];
static unsigned eq_n;
static int16_t eq_pre;

void eq_set(const struct eq_band *bands, unsigned n, int16_t preamp_db10)
{
    if (n > PEQ_BANDS) n = PEQ_BANDS;
    uint32_t k = port_crit_enter();
    for (unsigned i = 0; i < n; i++) eq_cfg[i] = bands[i];
    eq_n = n;
    eq_pre = preamp_db10 > 0 ? 0 : preamp_db10;
    port_crit_exit(k);
    player_dsp_changed();
}

/* Core B's time for the EQ: at most EQ_BUDGET_PCT of its clock. A biquad costs about EQ_CYCLES per sample and channel
 * (five 64-bit multiply-accumulates: measured in ap30emu, M12a; to be calibrated by the device runs, T10). With more
 * bands than that at the current rate, the bands with the smallest gain are left out (eq_st.skipped). DSD leaves no
 * time: no bands. */
#define EQ_BUDGET_PCT 25u
#define EQ_CYCLES 48u
static unsigned eq_max_bands(const struct player_dsp_env *env)
{
    if (env->heavy)
        return 0;
    uint64_t per_band = (uint64_t)EQ_CYCLES * 2u * env->fs;
    uint64_t m = per_band ? ((uint64_t)env->coreb_hz * EQ_BUDGET_PCT / 100u) / per_band : 0u;
    return m > PEQ_BANDS ? PEQ_BANDS : (unsigned)m;
}

int eq_params(const struct player_dsp_env *env, void *out, uint32_t max)
{
    struct peq_params *p = (struct peq_params *)out;
    struct eq_band b[PEQ_BANDS];
    if (max < sizeof *p)
        return -1;
    uint32_t k = port_crit_enter();
    unsigned n = eq_n;
    int16_t pre = eq_pre;
    for (unsigned i = 0; i < n; i++) b[i] = eq_cfg[i];
    port_crit_exit(k);
    uint32_t used = 0, skipped = 0;
    /* over the budget: drop the smallest gains (selection by repeated minimum; n <= 10) */
    unsigned keep = eq_max_bands(env);
    uint8_t drop[PEQ_BANDS] = { 0 };
    for (unsigned d = n > keep ? n - keep : 0u; d; d--) {
        int best = -1;
        for (unsigned i = 0; i < n; i++) {
            int g = b[i].gain_db10 < 0 ? -b[i].gain_db10 : b[i].gain_db10;
            int gb = best < 0 ? 0 : (b[best].gain_db10 < 0 ? -b[best].gain_db10 : b[best].gain_db10);
            if (!drop[i] && (best < 0 || g < gb)) best = (int)i;
        }
        drop[best] = 1;
    }
    for (unsigned i = 0; i < n; i++) {
        if (drop[i] || eq_coef(&b[i], env->fs, &p->c[used])) { skipped++; continue; }
        used++;
    }
    p->nbands = used;
    p->pre = used || pre ? eq_preamp(pre) : PEQ_ONE;
    eq_st.bands = used;
    eq_st.skipped = skipped;
    return (int)PEQ_PARAMS_LEN(used);
}
