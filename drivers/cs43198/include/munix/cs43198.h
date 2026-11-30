/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Cirrus Logic CS43198 DAC, control port over I2C. Register numbers are 24-bit (page << 16 | offset). A write is
 * chip address, 3 MAP bytes (high, mid, low), the control byte (0x00: 8-bit access, no auto-increment), the data.
 * A read is that header without data (an aborted write that only sets the MAP), STOP, then a read of the byte at
 * the MAP. Source: DS1156F2 ch. 4.12.1, Table 4-13.
 */
#ifndef MUNIX_CS43198_H
#define MUNIX_CS43198_H

#include <stdint.h>

/* registers used so far (DS1156F2 ch. 7) */
#define CS43198_DEVID_AB    0x010000u   /* 0x43 */
#define CS43198_DEVID_CD    0x010001u   /* 0x19 */
#define CS43198_DEVID_E     0x010002u   /* 0x8x */
#define CS43198_REVID       0x010004u
#define CS43198_SUBREVID    0x010005u
#define CS43198_CLK_CTRL    0x010006u   /* MCLK_INT bit 2, MCLK_SRC_SEL 1:0 (default 0x06 = RCO) */
#define CS43198_PDN         0x020000u   /* power-down bits, default 0xFE */
#define CS43198_HP_DETECT   0x0D0000u   /* HPDETECT_CTRL 7:6, INV 5, RISE_DBC 4:3, FALL_DBC 2:1; default 0x04 */
#define CS43198_HP_STATUS   0x0D0001u   /* bit 6 PLUG_DBC, bit 5 UNPLUG_DBC */
#define CS43198_INT_STATUS1 0x0F0000u   /* sticky, cleared on read: bit 6 HP plug, bit 5 HP unplug, ... */
#define CS43198_INT_STATUS2 0x0F0001u   /* ASP errors */
#define CS43198_INT_MASK1   0x0F0010u

#define CS43198_HP_PLUG     (1u << 6)
#define CS43198_HP_UNPLUG   (1u << 5)

struct cs43198 {
    unsigned bus, addr7;
    int read_mode;                      /* RK_I2C_READ_* that worked last */
    int last_err;
};

struct cs43198_id { uint8_t ab, cd, e, rev, subrev; };

/* register access; return 0 or an RK_I2C_* error */
int cs43198_write(struct cs43198 *d, uint32_t reg, uint8_t val);
int cs43198_read(struct cs43198 *d, uint32_t reg, uint8_t *val);
/* read the ID registers; 1 = a CS43198 answered (43 19 8x), 0 = something else answered, < 0 = I2C error */
int cs43198_identify(struct cs43198 *d, struct cs43198_id *id);
/* headphone detect on (debounce codes 0..3 = 0 / 250 / 500 / 1000 ms) or off (back to the reset value) */
int cs43198_hpdetect(struct cs43198 *d, int on, unsigned rise_dbc, unsigned fall_dbc);

#endif
