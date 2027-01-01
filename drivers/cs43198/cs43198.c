/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * CS43198 control port. See munix/cs43198.h. Frame formats: DS1156F2 ch. 4.12.1 (Fig. 4-29 write, Fig. 4-31 read
 * after an aborted write); headphone detect: ch. 4.4.1, registers 7.5.11 / 7.5.12; playback: ch. 5.12.1 (start-up),
 * 5.6.1 (pop-free output power-up), 5.5.1 (power-down), registers ch. 7.
 */
#include <stdint.h>
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"

int cs43198_write(struct cs43198 *d, uint32_t reg, uint8_t val)
{
    if ((reg == CS43198_PCM_VOL_A || reg == CS43198_PCM_VOL_B) && val < d->loudest) val = d->loudest;
    uint8_t f[5] = { (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)reg, 0x00u, val };
    d->last_err = rk_i2c_write(d->bus, d->addr7, f, 5);
    return d->last_err;
}

int cs43198_read(struct cs43198 *d, uint32_t reg, uint8_t *val)
{
    uint8_t f[4] = { (uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)reg, 0x00u };
    int e = rk_i2c_write(d->bus, d->addr7, f, 4);
    if (!e) {
        e = rk_i2c_read(d->bus, d->addr7, val, 1, d->read_mode);
        if (e == RK_I2C_ENAK || e == RK_I2C_ETIMEOUT) {
            /* the other read form of the controller (TRM 22.3.2 item 6); keep whichever works */
            int m = d->read_mode == RK_I2C_READ_TRX ? RK_I2C_READ_RX : RK_I2C_READ_TRX;
            if (rk_i2c_write(d->bus, d->addr7, f, 4) == 0 && rk_i2c_read(d->bus, d->addr7, val, 1, m) == 0) {
                d->read_mode = m;
                e = 0;
            }
        }
    }
    d->last_err = e;
    return e;
}

int cs43198_identify(struct cs43198 *d, struct cs43198_id *id)
{
    int e;
    if ((e = cs43198_read(d, CS43198_DEVID_AB, &id->ab)) || (e = cs43198_read(d, CS43198_DEVID_CD, &id->cd)) ||
        (e = cs43198_read(d, CS43198_DEVID_E, &id->e)) || (e = cs43198_read(d, CS43198_REVID, &id->rev)) ||
        (e = cs43198_read(d, CS43198_SUBREVID, &id->subrev)))
        return e;
    return id->ab == 0x43u && id->cd == 0x19u && (id->e & 0xF0u) == 0x80u;
}

int cs43198_hpdetect(struct cs43198 *d, int on, unsigned rise_dbc, unsigned fall_dbc)
{
    uint8_t v = on ? (uint8_t)(0xC0u | (rise_dbc & 3u) << 3 | (fall_dbc & 3u) << 1) : 0x04u;
    return cs43198_write(d, CS43198_HP_DETECT, v);
}

/* ---- playback path ------------------------------------------------------------------------------------------- */

#define TRY(x) do { int e_ = (x); if (e_) return e_; } while (0)

static int rmw(struct cs43198 *d, uint32_t reg, uint8_t clear, uint8_t set, uint8_t *out)
{
    uint8_t v;
    TRY(cs43198_read(d, reg, &v));
    v = (uint8_t)((v & ~clear) | set);
    TRY(cs43198_write(d, reg, v));
    if (out)
        *out = v;
    return 0;
}

int cs43198_play_setup(struct cs43198 *d, const struct cs43198_play *p, cs43198_sleep_fn sleep_us,
                       struct cs43198_trace *t)
{
    uint8_t v;
    /* crystal: bias, clear pending interrupts, unmask only XTAL ready / error, start the driver (DS 5.12.1 3-7) */
    TRY(cs43198_write(d, CS43198_XTAL_BIAS, p->xtal_bias));
    TRY(cs43198_read(d, CS43198_INT_STATUS1, &v));
    TRY(cs43198_write(d, CS43198_INT_MASK1, 0xE7u));
    TRY(cs43198_write(d, CS43198_PDN, 0xF6u));
    /* ASP: rate, 32-bit slots (XSP 24 bit, unused), slave with I2S clock polarity, 50/50 LRCK, 1-SCLK delay
       (DS 5.12.1 9-16; the N/M and LRCK timing registers only matter in master mode and are set as the example) */
    TRY(cs43198_write(d, CS43198_SPRATE, p->sprate));
    TRY(cs43198_write(d, CS43198_SPSIZE, 0x04u));
    static const uint8_t nm[8] = { 0x01, 0x00, 0x08, 0x00, 0x1F, 0x00, 0x3F, 0x00 };
    for (unsigned i = 0; i < 8; i++)
        TRY(cs43198_write(d, CS43198_ASP_NM + i, nm[i]));
    TRY(cs43198_write(d, CS43198_ASP_CLK, 0x0Cu));
    TRY(cs43198_write(d, CS43198_ASP_FRAME, 0x0Au));
    /* both channels from SCLK 0 of their LRCK phase, 32 bits, enabled (17-18) */
    TRY(cs43198_write(d, CS43198_ASP_CH1_LOC, 0x00u));
    TRY(cs43198_write(d, CS43198_ASP_CH2_LOC, 0x00u));
    TRY(cs43198_write(d, CS43198_ASP_CH1_SZ, 0x07u));
    TRY(cs43198_write(d, CS43198_ASP_CH2_SZ, 0x0Fu));
    /* PCM path: filter, volume (B follows A), soft ramp, auto-mute, no swap / invert (20-23) */
    TRY(cs43198_write(d, CS43198_PCM_FILTER, p->filter));
    TRY(cs43198_write(d, CS43198_PCM_VOL_B, p->volume));
    TRY(cs43198_write(d, CS43198_PCM_VOL_A, p->volume));
    TRY(cs43198_write(d, CS43198_PCM_PATH1, 0xECu));
    TRY(cs43198_write(d, CS43198_PCM_PATH2, 0x00u));
    /* output stage: Class H adaptive with HV_EN, full scale, headphone detect off (25-27) */
    TRY(cs43198_write(d, CS43198_CLASS_H, 0x1Eu));
    TRY(cs43198_write(d, CS43198_OUT_CTRL, p->out_ctrl));
    TRY(cs43198_write(d, CS43198_HP_DETECT, 0x04u));
    /* wait for the crystal (33): poll the sticky XTAL_READY bit, up to 500 ms */
    t->xtal_ok = 0;
    t->int1_xtal = 0;
    for (unsigned ms = 0; ms <= 500u; ms += 2u) {
        TRY(cs43198_read(d, CS43198_INT_STATUS1, &v));
        t->int1_xtal |= v;
        if (v & (CS43198_INT_XTAL_READY | CS43198_INT_XTAL_ERROR)) {
            t->xtal_ok = (v & CS43198_INT_XTAL_READY) && !(v & CS43198_INT_XTAL_ERROR);
            t->xtal_ms = (uint16_t)ms;
            break;
        }
        t->xtal_ms = (uint16_t)ms;
        sleep_us(2000u);
    }
    /* interrupts: clear, unmask the ASP error group (as the example; nothing is wired, status is polled) (30-32) */
    TRY(cs43198_read(d, CS43198_INT_STATUS1, &v));
    TRY(cs43198_read(d, CS43198_INT_STATUS2, &v));
    TRY(cs43198_write(d, CS43198_INT_MASK1, 0x87u));
    TRY(cs43198_write(d, CS43198_INT_MASK2, 0x07u));
    /* internal MCLK from the crystal (34-35), then the ASP pads out of tri-state (36) */
    TRY(cs43198_write(d, CS43198_CLK_CTRL, p->mclk_int ? 0x04u : 0x00u));
    sleep_us(200u);
    TRY(cs43198_write(d, CS43198_PAD_IF, 0x02u));
    return t->xtal_ok ? 0 : 1;
}

int cs43198_output_on(struct cs43198 *d, cs43198_sleep_fn sleep_us, struct cs43198_trace *t)
{
    /* DS 5.6.1: pop-free settings, ASP up, output up, 12 ms, settings back */
    TRY(cs43198_write(d, CS43198_TEST_KEY, 0x99u));
    TRY(cs43198_write(d, CS43198_POPFREE, 0x20u));
    TRY(rmw(d, CS43198_PDN, CS43198_PDN_ASP, 0, 0));
    TRY(rmw(d, CS43198_PDN, CS43198_PDN_HP, 0, &t->pdn_after));
    sleep_us(12000u);
    TRY(cs43198_write(d, CS43198_POPFREE, 0x00u));
    TRY(cs43198_write(d, CS43198_TEST_KEY, 0x00u));
    return 0;
}

int cs43198_output_off(struct cs43198 *d, cs43198_sleep_fn sleep_us, struct cs43198_trace *t)
{
    uint8_t v;
    TRY(cs43198_read(d, CS43198_INT_STATUS1, &v));       /* clear a stale PDN_DONE */
    TRY(rmw(d, CS43198_INT_MASK1, CS43198_INT_PDN_DONE, 0, 0));
    TRY(rmw(d, CS43198_PDN, 0, CS43198_PDN_HP, 0));
    t->pdn_done = 0;
    for (uint32_t us = 0; us <= 600000u; us += 500u) {   /* polled every 0.5 ms: a re-clock waits for this (272 ms seen at 176.4 kHz, T22) */
        TRY(cs43198_read(d, CS43198_INT_STATUS1, &v));
        t->pdn_done_us = us;
        t->pdn_polls = (uint16_t)(us / 500u + 1u);
        t->pdn_done_ms = (uint16_t)(us / 1000u);
        if (v & CS43198_INT_PDN_DONE) {
            t->pdn_done = 1;
            break;
        }
        sleep_us(500u);
    }
    if (!t->pdn_done) return 1;                          /* its serial port needs its clocks until then (DS 4.1.7, 4.5.1) */
    return rmw(d, CS43198_PDN, 0, CS43198_PDN_ASP, &t->pdn_after);
}

int cs43198_power_down_all(struct cs43198 *d)
{
    uint8_t v;
    TRY(cs43198_write(d, CS43198_INT_MASK1, 0xFFu));
    TRY(cs43198_write(d, CS43198_CLK_CTRL, 0x06u));      /* off the crystal first, 150 us (DS 5.12.7): two reads take longer */
    TRY(cs43198_read(d, CS43198_CLK_CTRL, &v));
    TRY(cs43198_read(d, CS43198_CLK_CTRL, &v));
    return cs43198_write(d, CS43198_PDN, 0xFEu);
}

int cs43198_set_volume(struct cs43198 *d, uint8_t code)
{
    TRY(cs43198_write(d, CS43198_PCM_VOL_B, code));
    return cs43198_write(d, CS43198_PCM_VOL_A, code);
}

int cs43198_mute(struct cs43198 *d, int on)
{
    return rmw(d, CS43198_PCM_PATH1, 0x03u, on ? 0x03u : 0x00u, 0);
}

int cs43198_ramp(struct cs43198 *d, int how)
{
    return rmw(d, CS43198_PCM_PATH1, 0x30u, how == 2 ? 0x30u : how ? 0x20u : 0x00u, 0);   /* PCM_SZC */
}

int cs43198_set_rate(struct cs43198 *d, uint8_t sprate)
{
    return cs43198_write(d, CS43198_SPRATE, sprate);
}
