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

/* playback path (DS1156F2 ch. 5.6, 5.5, 5.12.1, 7) */
#define CS43198_SPRATE      0x01000Bu   /* ASP_SPRATE: 0 32k, 1 44.1k, 2 48k, 3 88.2k, 4 96k, 5 176.4k, 6 192k */
#define CS43198_SPSIZE      0x01000Cu
#define CS43198_PAD_IF      0x01000Du   /* bit 0 ASP_3ST */
#define CS43198_TEST_KEY    0x010010u   /* 0x99 opens the pop-free settings, 0 closes */
#define CS43198_XTAL_BIAS   0x020052u
#define CS43198_ASP_NM      0x040010u   /* N lsb/msb, M lsb/msb, LRCK high lsb/msb, period lsb/msb: 8 registers */
#define CS43198_ASP_CLK     0x040018u
#define CS43198_ASP_FRAME   0x040019u
#define CS43198_ASP_CH1_LOC 0x050000u
#define CS43198_ASP_CH2_LOC 0x050001u
#define CS43198_ASP_CH1_SZ  0x05000Au
#define CS43198_ASP_CH2_SZ  0x05000Bu
#define CS43198_OUT_CTRL    0x080000u   /* OUT_FS 5:4, +1dB_EN 0 */
#define CS43198_POPFREE     0x080032u
#define CS43198_PCM_FILTER  0x090000u
#define CS43198_PCM_VOL_B   0x090001u
#define CS43198_PCM_VOL_A   0x090002u   /* 0.5 dB steps, 0 = 0 dB, 0xFF = mute */
#define CS43198_PCM_PATH1   0x090003u   /* bits 1:0 mute A / B */
#define CS43198_PCM_PATH2   0x090004u
#define CS43198_CLASS_H     0x0B0000u
#define CS43198_INT_MASK2   0x0F0011u

#define CS43198_PDN_XSP     (1u << 7)
#define CS43198_PDN_ASP     (1u << 6)
#define CS43198_PDN_DSDIF   (1u << 5)
#define CS43198_PDN_HP      (1u << 4)
#define CS43198_PDN_XTAL    (1u << 3)
#define CS43198_PDN_PLL     (1u << 2)
#define CS43198_PDN_CLKOUT  (1u << 1)

/* INT_STATUS1 / INT_MASK1 bits besides the headphone ones */
#define CS43198_INT_XTAL_READY (1u << 4)
#define CS43198_INT_XTAL_ERROR (1u << 3)
#define CS43198_INT_PDN_DONE   (1u << 0)
/* INT_STATUS2 */
#define CS43198_INT2_ASP_OVFL  (1u << 7)
#define CS43198_INT2_ASP_ERROR (1u << 6)
#define CS43198_INT2_ASP_LATE  (1u << 5)
#define CS43198_INT2_ASP_EARLY (1u << 4)
#define CS43198_INT2_ASP_NOLRCK (1u << 3)

struct cs43198 {
    unsigned bus, addr7;
    int read_mode;                      /* RK_I2C_READ_* that worked last */
    int last_err;
    uint8_t loudest;                    /* no volume register gets less attenuation than this (its code, 0.5 dB a step), from
                                           whatever code it is written; 0: no limit. The caller sets it before the first use */
};

struct cs43198_id { uint8_t ab, cd, e, rev, subrev; };

/* register access; return 0 or an RK_I2C_* error */
int cs43198_write(struct cs43198 *d, uint32_t reg, uint8_t val);
int cs43198_read(struct cs43198 *d, uint32_t reg, uint8_t *val);
/* read the ID registers; 1 = a CS43198 answered (43 19 8x), 0 = something else answered, < 0 = I2C error */
int cs43198_identify(struct cs43198 *d, struct cs43198_id *id);
/* Playback set-up with the DAC as I2S slave, 32-bit slots, both channels at slot 0 / its LRCK phase, from the
   reset power-down state with the supply applied (DS 5.12.1 steps 3-36, ASP slave as on the AP30). The output stays
   powered down (PDN_HP); cs43198_output_on() powers it. */
struct cs43198_play {
    uint8_t sprate;         /* ASP_SPRATE code */
    uint8_t xtal_bias;      /* 0x020052 */
    uint8_t mclk_int;       /* 1: internal MCLK 22.5792 MHz, 0: 24.576 MHz (MCLK_INT, 0x010006 bit 2) */
    uint8_t filter;         /* 0x090000 */
    uint8_t volume;         /* PCM_VOLUME code (both channels, B = A) */
    uint8_t out_ctrl;       /* 0x080000: 0x20 = 1.41 V, 0x30 = 1.73 V, 0x31 = 2 V full scale (HV_EN on) */
};
struct cs43198_trace {
    uint8_t int1_xtal;      /* INT_STATUS1 when XTAL ready was seen (or at the timeout) */
    uint8_t xtal_ok;
    uint16_t xtal_ms;       /* time to XTAL_READY */
    uint8_t pdn_after;      /* 0x020000 after the last power step */
    uint8_t pdn_done;       /* PDN_DONE seen on the last power-down */
    uint16_t pdn_done_ms;
    uint32_t pdn_done_us;   /* the waits between the polls, in microseconds (0.5 ms steps; without the I2C reads) */
    uint16_t pdn_polls;     /* INT_STATUS1 reads until PDN_DONE */
};
/* a wait of `us` microseconds, supplied by the caller (busy wait or task sleep) */
typedef void (*cs43198_sleep_fn)(uint32_t us);
int cs43198_play_setup(struct cs43198 *d, const struct cs43198_play *p, cs43198_sleep_fn sleep_us,
                       struct cs43198_trace *t);
/* DS 5.6.1 pop-free PCM power-up: ASP on, output on, 12 ms */
int cs43198_output_on(struct cs43198 *d, cs43198_sleep_fn sleep_us, struct cs43198_trace *t);
/* DS 5.5.1: output off, wait for PDN_DONE (up to 600 ms), ASP off. 1: no PDN_DONE; the ASP is left on, and its clocks must
   go on (without them the part may need a reset): silence the lines behind it, then take its supply away */
int cs43198_output_off(struct cs43198 *d, cs43198_sleep_fn sleep_us, struct cs43198_trace *t);
/* everything back to the reset power-down value (0xFE) */
int cs43198_power_down_all(struct cs43198 *d);
int cs43198_set_volume(struct cs43198 *d, uint8_t code);
/* soft-ramped mute of both channels on / off (PCM_PATH1 bits 1:0) */
int cs43198_mute(struct cs43198 *d, int on);
/* how volume and mute changes take effect (PCM_SZC, DS 7.5.5; allowed with the output on, DS 4.1.7): soft ramp (the
   setup's choice) or immediate. Immediate is only for moments when the input is already silent, such as a re-clock
   after the ring has played out: a soft-ramped mute then only delays PDN_DONE (M7b: ~50 ms after a 30 ms wait;
   M7c: at once after 150 ms). */
int cs43198_ramp(struct cs43198 *d, int how);    /* 0 at once, 1 soft, 2 soft and only where the signal crosses zero: while
                                                    it plays. A mute wants 1: with 2 it may wait for a crossing */
/* new rate with the ASP powered down (DS 4.8.1): caller mutes and powers the output off first */
int cs43198_set_rate(struct cs43198 *d, uint8_t sprate);

/* headphone detect on (debounce codes 0..3 = 0 / 250 / 500 / 1000 ms) or off (back to the reset value) */
int cs43198_hpdetect(struct cs43198 *d, int on, unsigned rise_dbc, unsigned fall_dbc);

#endif
