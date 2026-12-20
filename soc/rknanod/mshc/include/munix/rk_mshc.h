/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SD/MMC host controllers (DesignWare-style MSHC): SDMMC (microSD) and EMMC (internal flash), READ-ONLY;
 * data by PIO or through DMAC1.
 * MUNIX specs storage.md § [SoC] hardware, test_images.md § T4 safety; TRM ch10, ch11.
 *
 * Safety: there is no write path. Every command goes through one encoder that
 *  - accepts only the allow-listed commands (test_images.md § T4): CMD0, 1, 2, 3, 6 (SD only), 7, 8, 9, 10, 12, 13,
 *    16, 17, 18, 55 and ACMD6, 13, 41, 51; everything else is refused with MSHC_EREFUSED,
 *  - clears the CMD register's write-direction bit (bit 10) on every store.
 * The controller base addresses appear only in mshc_* functions (mkimage --storage-in mshc_).
 */
#ifndef MUNIX_RK_MSHC_H
#define MUNIX_RK_MSHC_H

#include <stdint.h>

#define MSHC_SDMMC 0u                            /* controller 0: the microSD slot */
#define MSHC_EMMC  1u                            /* controller 1: the internal flash */

#define MSHC_OK        0
#define MSHC_EREFUSED (-1)                       /* not on the allow-list */
#define MSHC_ETIMEOUT (-2)                       /* no response (RTO) or the command never started */
#define MSHC_ECRC     (-3)                       /* response CRC */
#define MSHC_EDATA    (-4)                       /* data CRC, data timeout, FIFO or start-bit error */
#define MSHC_EPARAM   (-5)

enum mshc_resp { MSHC_R_NONE, MSHC_R_SHORT, MSHC_R_LONG, MSHC_R_SHORT_NOCRC };

struct mshc_cmd {
    uint8_t idx;                                 /* command index */
    uint8_t app;                                 /* 1 = application command (after CMD55) */
    uint8_t resp;                                /* enum mshc_resp */
    uint8_t init;                                /* 1 = send the 80 initialisation clocks first (CMD0) */
    uint8_t is_sd;                               /* the card answered CMD55 (CMD6 is refused otherwise) */
    uint8_t dma;                                 /* data through DMAC1 (mshc_use_dma) instead of PIO */
    uint32_t arg;
    uint16_t blksz;                              /* data read: block size; 0 = no data */
    uint32_t nblk;
    void *buf;                                   /* 4-byte aligned */
    uint32_t r[4];                               /* response words: r[0] = RESP0 (bits 31:0) ... */
    uint32_t rintsts;                            /* raw interrupt status at the end */
};

struct mshc_regs {                               /* a register snapshot for the report */
    uint32_t ctrl, pwren, clkdiv, clksrc, clkena, tmout, ctype, blksiz, intmask, status, fifoth, rintsts;
    uint32_t cru_clksel7, cru_gate1, cru_gate6;
};

void mshc_snapshot(unsigned id, struct mshc_regs *r);
/* clocks on, reset released (SDMMC), pins (SDMMC), controller + FIFO reset, 1-bit, 400 kHz, card powered */
int mshc_init(unsigned id);
/* card clock: <= hz; returns the clock set (Hz), 0 on error */
uint32_t mshc_set_clock(unsigned id, uint32_t hz);
void mshc_set_width(unsigned id, unsigned bits); /* 1 or 4 */
int mshc_cmd(unsigned id, struct mshc_cmd *c);
uint32_t mshc_refused(void);                     /* count of refused commands */
/* DMAC1 channel for data reads (requests 12 SDMMC / 13 EMMC), or -1 for PIO only. The caller has initialised
   DMAC1 (rk_dmac1_init). Transfers must be whole 64-byte bursts (sectors are). */
void mshc_use_dma(int channel);
/* 1: DMA reads let the calling task sleep while the data moves (task context only); 0 (default): spin */
void mshc_sleep_while_waiting(int on);
/* DMA burst for reads: 1 / 2 / 3 = 4 / 8 / 16 words (default 3, the stock value; design_review C6) */
void mshc_set_burst(unsigned code);

#endif
