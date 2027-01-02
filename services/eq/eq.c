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

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

int eq_set_block(const void *block, uint32_t len)
{
    const uint8_t *b = (const uint8_t *)block;
    struct eq_band bands[PEQ_BANDS];
    if (!len || !b[0]) { eq_set(0, 0, 0); return 0; }       /* off */
    if (len < 4u || b[1] > PEQ_BANDS || len != 4u + b[1] * 9u) return -1;
    int16_t pre = (int16_t)rd16(b + 2);
    if (pre < -240 || pre > 0) return -1;
    for (unsigned i = 0; i < b[1]; i++) {
        const uint8_t *p = b + 4 + i * 9u;
        bands[i] = (struct eq_band){ p[0], rd16(p + 1) | rd16(p + 3) << 16, (int16_t)rd16(p + 5), (uint16_t)rd16(p + 7) };
        /* the settings key's ranges (services/settings band_ok) */
        if (bands[i].type > 2u || bands[i].f0 < 20u || bands[i].f0 > 24000u || bands[i].gain_db10 < -EQ_GAIN_MAX ||
            bands[i].gain_db10 > EQ_GAIN_MAX || bands[i].q100 < 10u || bands[i].q100 > 2000u)
            return -1;
    }
    eq_set(bands, b[1], pre);
    return 0;
}

/* Core B's time for the EQ: at most EQ_BUDGET_PERMILLE of its clock. A biquad costs about EQ_CYCLES per sample and
 * channel (five 64-bit multiply-accumulates), and the stage EQ_FIXED_PERMILLE whatever its bands: ap30emu measured
 * five bands at 48 kHz stereo at 28.6 % of core B at 100 MHz, about 54 cycles a band, sample and channel plus 2.4 %
 * (the earlier 48 cycles in a 25 % budget had five bands overrun it); to be calibrated by the device runs (T10). Since
 * M-180 peaking bands take less and shelves about as much.
 * 30 % keeps five bands at 44.1 and 48 kHz; the player may give less for a costlier decoder (env->dsp_permille:
 * Opus 24 %, four bands). With more bands than fit at the current rate, the bands with the smallest gain are left out
 * (eq_st.skipped). DSD128 leaves no time (env->heavy): no bands. */
#define EQ_BUDGET_PERMILLE 300u
#define EQ_FIXED_PERMILLE 24u
#define EQ_CYCLES 54u
static unsigned eq_max_bands(const struct player_dsp_env *env)
{
    if (env->heavy)
        return 0;
    uint32_t budget = env->dsp_permille ? env->dsp_permille : EQ_BUDGET_PERMILLE;   /* the player's, or ours */
    if (budget <= EQ_FIXED_PERMILLE)
        return 0;
    uint64_t per_band = (uint64_t)EQ_CYCLES * 2u * env->fs;
    uint64_t m = per_band ? ((uint64_t)env->coreb_hz * (budget - EQ_FIXED_PERMILLE) / 1000u) / per_band : 0u;
    return m > PEQ_BANDS ? PEQ_BANDS : (unsigned)m;
}

uint32_t eq_cut(void) { return eq_st.cut; }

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
    int boost = 0;                               /* the kept bands' boosts together, 0.1 dB: no peak is higher */
    for (unsigned i = 0; i < n; i++) {
        if (drop[i] || eq_coef(&b[i], env->fs, &p->c[used])) { skipped++; continue; }
        if (b[i].gain_db10 > 0) boost += b[i].gain_db10;
        b[used++] = b[i];
    }
    p->nbands = used;
    /* the preamp makes room for the bands' boosts; a stream that leaves no time for any band (DSD128: env->heavy)
       gets none either, so it is not made quieter for an EQ that does not run (ap30emu: Loudness took 5.1 dB off
       an Opus file) */
    p->pre = used || (pre && !env->heavy) ? eq_preamp(pre) : PEQ_ONE;
    /* neighbouring boosts add up: a preamp of only the largest one would let loud music clip (M-042) */
    if (boost > -pre) {
        int32_t room = eq_room(b, used, env->fs);
        if (room < p->pre) p->pre = room;
    }
    eq_st.bands = used;
    eq_st.skipped = skipped;
    eq_st.cut = n > keep ? n - keep : 0u;
    return (int)PEQ_PARAMS_LEN(used);
}
