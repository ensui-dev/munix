/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * CS43198 control port. See munix/cs43198.h. Frame formats: DS1156F2 ch. 4.12.1 (Fig. 4-29 write, Fig. 4-31 read
 * after an aborted write); headphone detect: ch. 4.4.1, registers 7.5.11 / 7.5.12.
 */
#include <stdint.h>
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"

int cs43198_write(struct cs43198 *d, uint32_t reg, uint8_t val)
{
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
