/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SD/MMC host controllers (DesignWare-style MSHC): SDMMC (microSD) and EMMC (internal flash); data reads by PIO or
 * through DMAC1, block writes by PIO only when the image enables them.
 * MUNIX specs storage.md § [SoC] hardware, § Writes; test_images.md § T4 safety; TRM ch10, ch11.
 *
 * Safety:
 *  - mshc_cmd accepts only the allow-listed commands (test_images.md § T4): CMD0, 1, 2, 3, 6 (SD only), 7, 8, 9, 10,
 *    12, 13, 16, 17, 18, 55 and ACMD6, 13, 41, 51; everything else (writes included) is refused with MSHC_EREFUSED,
 *    and its CMD store clears the write-direction bit (bit 10).
 *  - Block writes exist only with the component option `writes` (decision D-017; default off: an image without it
 *    has no write code at all). They go through mshc_write alone (CMD24 / CMD25), which refuses everything unless a
 *    write guard is set for that controller and allows every sector of the request (the internal flash's guard is
 *    the partition map's part_write_allowed: never the boot area, firmware slots only for the updater).
 * The controller base addresses appear only in mshc_* functions (mkimage --storage-in mshc_).
 */
#ifndef MUNIX_RK_MSHC_H
#define MUNIX_RK_MSHC_H

#include <stdint.h>
#if defined(__has_include)
#if __has_include("config.h")
#include "config.h"
#endif
#endif
#if defined(CFG_SOC_RKNANOD_MSHC_PRESENCE) && CFG_SOC_RKNANOD_MSHC_PRESENCE
#define MSHC_PRESENCE 1
#else
#define MSHC_PRESENCE 0
#endif
#if defined(CFG_SOC_RKNANOD_MSHC_WRITES) && CFG_SOC_RKNANOD_MSHC_WRITES
#define MSHC_WRITES 1
#else
#define MSHC_WRITES 0
#endif

#define MSHC_SDMMC 0u                            /* controller 0: the microSD slot */
#define MSHC_EMMC  1u                            /* controller 1: the internal flash */

#define MSHC_OK        0
#define MSHC_EREFUSED (-1)                       /* not on the allow-list */
#define MSHC_ETIMEOUT (-2)                       /* no response (RTO) or the command never started */
#define MSHC_ECRC     (-3)                       /* response CRC */
#define MSHC_EDATA    (-4)                       /* data CRC, data timeout, FIFO or start-bit error */
#define MSHC_EPARAM   (-5)
#define MSHC_EBUSY    (-7)                       /* sd_identify: the card still programs. Nothing was sent to it: ask again */
#define MSHC_ENODATA  (-6)                       /* sd_read*: the data of a read never came, but the card still answers
                                                    (a sector it cannot read); each try costs the read's time limit */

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
    uint32_t more;                               /* CMD18, block addressing: blocks the caller reads right after these.
                                                    The card's transfer stays open for them: below */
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
/* An open transfer: the card goes on sending where the last read ended, so the next one needs no command. Between the two the
   controller stops the card's clock once its FIFO is full, and no word is lost. A read that goes on there takes it up; any other
   command, a write or a new clock ends it first. mshc_close: the caller wants no more of it (none open: does nothing) */
void mshc_close(unsigned id);
uint32_t mshc_refused(void);                     /* count of refused commands */
/* DMAC1 channel for data reads (requests 12 SDMMC / 13 EMMC), or -1 for PIO only. The caller has initialised
   DMAC1 (rk_dmac1_init). Transfers must be whole 64-byte bursts (sectors are). */
void mshc_use_dma(int channel);
/* the same for one controller only (MSHC_SDMMC / MSHC_EMMC): each with its own channel and descriptor chain, so the
   card and the internal flash can be read from two tasks at once */
void mshc_use_dma_for(unsigned id, int channel);
/* 1: DMA reads let the calling task sleep while the data moves (task context only); 0 (default): spin */
void mshc_sleep_while_waiting(int on);
/* DMA burst for reads: 1 / 2 / 3 = 4 / 8 / 16 words (default 3, the stock value; design_review C6) */
void mshc_set_burst(unsigned code);

#if MSHC_PRESENCE
/* present() = 0: no card in this controller's slot. Asked while a read waits for data (from the reading task, often:
   a pin read, no blocking); when it says 0 for 1 ms the read ends with MSHC_ETIMEOUT. A contact that opens for less
   ends nothing. NULL (default): not asked */
void mshc_set_presence(unsigned id, int (*present)(void));
#endif

#if MSHC_WRITES
#ifdef CFG_SOC_RKNANOD_MSHC_WRITE_MAX
#define MSHC_WRITE_MAX ((uint32_t)CFG_SOC_RKNANOD_MSHC_WRITE_MAX)   /* sectors per mshc_write */
#else
#define MSHC_WRITE_MAX 8u
#endif
_Static_assert(MSHC_WRITE_MAX >= 1u && MSHC_WRITE_MAX <= 256u, "write_max");
/* allow(ctx, lba, n): nonzero = sectors lba .. lba + n - 1 may be written. NULL removes the guard (no writes). */
void mshc_set_write_guard(unsigned id, int (*allow)(void *ctx, uint32_t lba, uint32_t n), void *ctx);
/* n (1..MSHC_WRITE_MAX) sectors from buf (4-byte aligned) to card sector lba: CMD24 or CMD25 + CMD12, then the
   busy phase. byte_addr = 1 for byte-addressed cards (SDSC / MMC <= 2 GB). r1 = the write command's card status. */
int mshc_write(unsigned id, uint32_t lba, int byte_addr, uint32_t n, const void *buf, uint32_t *r1);
/* before a card is reset: MSHC_OK when it is free, MSHC_EBUSY while it programs (up to 0.5 s a call),
   MSHC_ETIMEOUT when that took 3 s: it hangs */
int mshc_ready(unsigned id);
uint32_t mshc_writes_done(void);                 /* sectors written since boot (for the report) */
#endif

#endif
