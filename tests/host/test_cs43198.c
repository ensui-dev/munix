/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The DAC driver's volume limit, on a bus that only notes what is written (drivers/cs43198). */
#include <stdio.h>
#include <string.h>
#include "munix/cs43198.h"
#include "munix/rk_i2c.h"

static uint8_t vol[2];                           /* registers B, A */
static unsigned writes, loud;
static uint8_t limit;
static unsigned naks;                            /* this many reads fail */

int rk_i2c_write(unsigned bus, unsigned addr7, const uint8_t *f, unsigned n)
{
    (void)bus; (void)addr7;
    uint32_t reg = (uint32_t)f[0] << 16 | (uint32_t)f[1] << 8 | f[2];
    if (n == 5u && (reg == CS43198_PCM_VOL_A || reg == CS43198_PCM_VOL_B)) {
        vol[reg == CS43198_PCM_VOL_A] = f[4];
        writes++;
        if (f[4] < limit) loud++;
    }
    return 0;
}
int rk_i2c_read(unsigned bus, unsigned addr7, uint8_t *b, unsigned n, int mode)
{
    (void)bus; (void)addr7;
    if (mode != RK_I2C_READ_TRX) { memset(b, 0xFF, n); return 0; }        /* as on the chip: nobody is addressed, and no error */
    if (naks) { naks--; return RK_I2C_ENAK; }
    memset(b, CS43198_INT_XTAL_READY, n);
    return 0;
}
static void nosleep(uint32_t us) { (void)us; }

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    struct cs43198 d = { .bus = 1, .addr7 = 0x30 };
    uint8_t v = 0;
    naks = 1; CHECK(cs43198_read(&d, CS43198_INT_STATUS1, &v) == 0 && v == CS43198_INT_XTAL_READY);      /* once more helps */
    naks = 2; v = 0; CHECK(cs43198_read(&d, CS43198_INT_STATUS1, &v) == RK_I2C_ENAK && v == 0);          /* a lasting one is told */
    CHECK(cs43198_read(&d, CS43198_INT_STATUS1, &v) == 0 && v == CS43198_INT_XTAL_READY);                /* and nothing stays changed */
    /* no limit: every code goes through */
    for (unsigned c = 0; c < 256u; c++) { CHECK(!cs43198_set_volume(&d, (uint8_t)c)); CHECK(vol[0] == c && vol[1] == c); }
    /* a limit of -20 dB: louder codes become it, quieter ones stay */
    d.loudest = limit = 40u;
    for (unsigned c = 0; c < 256u; c++) {
        CHECK(!cs43198_set_volume(&d, (uint8_t)c));
        CHECK(vol[0] == (c < 40u ? 40u : c) && vol[1] == vol[0]);
    }
    /* the set-up and a plain register write can't get past it either */
    struct cs43198_play p = { .volume = 0 };
    struct cs43198_trace t;
    vol[0] = vol[1] = 255u; writes = 0;
    CHECK(cs43198_play_setup(&d, &p, nosleep, &t) == 0);
    CHECK(writes == 2u && vol[0] == 40u && vol[1] == 40u);
    CHECK(!cs43198_write(&d, CS43198_PCM_VOL_A, 0) && vol[1] == 40u);
    CHECK(!loud);
    printf("%s %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails != 0;
}
