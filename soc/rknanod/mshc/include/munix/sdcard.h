/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SD / MMC card layer over the MSHC host: identification, bus setup, block reads; block writes only with the mshc
 * option `writes` (decision D-017), through the controller's write guard.
 * MUNIX specs storage.md § SD and MMC init, § Internal storage; SD Physical Layer Simplified Specification
 * (public) for the command set and register layouts.
 */
#ifndef MUNIX_SDCARD_H
#define MUNIX_SDCARD_H

#include <stdint.h>
#include "munix/rk_mshc.h"

struct sd_card {
    unsigned host;                               /* MSHC_SDMMC / MSHC_EMMC */
    uint8_t present, is_sd, is_mmc, sd_v2, ccs;  /* ccs: block addressing */
    uint8_t width, hs;                           /* 1 / 4; High Speed switched */
    uint32_t more;                               /* sd_read: blocks the caller reads right after these (rk_mshc.h); 0 as a rule */
    uint8_t dma;                                 /* 1 = sd_read moves data through DMAC1 (mshc_use_dma) */
    uint32_t ocr, rca;
    uint32_t cid[4], csd[4];                     /* response words, [0] = bits 31:0 */
    uint8_t scr[8];                              /* big-endian as sent by the card */
    uint8_t sdstat[64];                          /* ACMD13, big-endian */
    uint8_t sw[64];                              /* CMD6 switch status (last one) */
    uint32_t sectors;
    uint32_t clk_hz;
    int err;                                     /* last error (MSHC_E*) */
    uint8_t err_cmd;                             /* command that failed */
    uint16_t retried;                            /* sd_read: reads that failed once and were read again (wraps) */
    uint32_t err_rint;                           /* its raw interrupt status */
};

/* Identify the card on a host (CMD0, CMD8, CMD55 probe, then SD or MMC init). 1-bit, 400 kHz, card selected.
   MSHC_EBUSY (with `writes`): it still programs an earlier write, ask again. */
int sd_identify(struct sd_card *c, unsigned host);
/* SD only: ACMD6 4-bit if the SCR allows it. */
int sd_set_width4(struct sd_card *c);
/* SD only: CMD6 check, then set function group 1 = High Speed. */
int sd_set_high_speed(struct sd_card *c);
/* card clock (Hz, <= limit of the mode the card is in) */
uint32_t sd_set_clock(struct sd_card *c, uint32_t hz);
/* read n sectors from physical sector lba (CMD17 / CMD18 with auto CMD12) into buf (4-byte aligned) */
int sd_read(struct sd_card *c, uint32_t lba, uint32_t n, void *buf);
/* the same with CMD18 (and auto CMD12) even for one sector (T22 part 3 times CMD18 against CMD17) */
int sd_read_multi(struct sd_card *c, uint32_t lba, uint32_t n, void *buf);
#if MSHC_WRITES
/* write n (1..MSHC_WRITE_MAX) sectors at physical sector lba from buf (4-byte aligned); the controller's write
   guard decides first. OK only when the card reports no error and is back in the transfer state (CMD13). */
int sd_write(struct sd_card *c, uint32_t lba, uint32_t n, const void *buf);
#endif
/* back to the idle state (CMD0: 1-bit, default speed) before leaving */
void sd_go_idle(struct sd_card *c);

/* field from a 128-bit register in response-word form (bits hi..lo) */
uint32_t sd_bits(const uint32_t r[4], unsigned hi, unsigned lo);

#endif
