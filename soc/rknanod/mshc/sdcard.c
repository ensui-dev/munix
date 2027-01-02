/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SD / MMC card layer: identification, bus setup, block reads; block writes with the mshc option `writes`.
 * See munix/sdcard.h.
 * Order follows MUNIX specs storage.md § SD and MMC init (own words), with the MMC path reduced to identification
 * and EXT_CSD read: no SWITCH on MMC (it writes EXT_CSD; test_images.md § T4 safety).
 */
#include <stdint.h>
#include "munix/port.h"
#include "munix/kernel.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"

#define MS K_TICKS_PER_MS

static int run(struct sd_card *c, struct mshc_cmd *m)
{
    m->is_sd = c->is_sd;
    int e = mshc_cmd(c->host, m);
    if (e) {
        c->err = e;
        c->err_cmd = (uint8_t)(m->idx | (m->app ? 0x80u : 0u));
        c->err_rint = m->rintsts;
    }
    return e;
}

static int cmd(struct sd_card *c, uint8_t idx, uint32_t arg, uint8_t resp, uint32_t *r0)
{
    struct mshc_cmd m = { .idx = idx, .resp = resp, .arg = arg };
    int e = run(c, &m);
    if (!e && r0)
        *r0 = m.r[0];
    return e;
}

static int acmd(struct sd_card *c, uint8_t idx, uint32_t arg, uint8_t resp, uint32_t *r0,
                uint16_t blksz, void *buf)
{
    int e = cmd(c, 55, c->rca << 16, MSHC_R_SHORT, 0);
    if (e)
        return e;
    struct mshc_cmd m = { .idx = idx, .app = 1, .resp = resp, .arg = arg, .blksz = blksz,
                          .nblk = blksz ? 1u : 0u, .buf = buf };
    e = run(c, &m);
    if (!e && r0)
        *r0 = m.r[0];
    return e;
}

uint32_t sd_bits(const uint32_t r[4], unsigned hi, unsigned lo)
{
    uint32_t v = 0;
    for (unsigned b = hi + 1u; b-- > lo;)
        v = (v << 1) | ((r[b / 32u] >> (b % 32u)) & 1u);
    return v;
}

static void long_resp(uint32_t dst[4], const struct mshc_cmd *m)
{
    for (int i = 0; i < 4; i++)
        dst[i] = m->r[i];
}

#define R1_STATE(r) (((r) >> 9) & 0xFu)
#define ST_TRAN 4u
#define ST_DATA 5u

/* after a failed read the card may still be in its data state, and the host still waits for the block: a sector the
   card cannot read may be answered by an error bit and no data at all. Then every later command waits for the end of
   that data. CMD12 is the only one the host sends without waiting, so it comes first, also after a single-block read;
   a card already back in its transfer state does not answer it (an illegal command there, which the CMD13 clears).
   The error reported stays the read's, except for a timeout: with the card back in its transfer state it did not go
   silent, it only had no data for that place: MSHC_ENODATA (M-065). Returns the error to report */
static int end_read(struct sd_card *c, int e)
{
    int err = c->err;
    uint8_t err_cmd = c->err_cmd;
    uint32_t err_rint = c->err_rint, st = 0;
    for (int t = 0; t < 2; t++) {
        (void)cmd(c, 12, 0, MSHC_R_SHORT, 0);
        if (cmd(c, 13, c->rca << 16, MSHC_R_SHORT, &st) == MSHC_OK && R1_STATE(st) != ST_DATA) {
            if (e == MSHC_ETIMEOUT && R1_STATE(st) == ST_TRAN)
                e = err = MSHC_ENODATA;
            break;
        }
    }
    c->err = err;
    c->err_cmd = err_cmd;
    c->err_rint = err_rint;
    return e;
}

static uint32_t csd_sectors(const uint32_t csd[4])
{
    if (sd_bits(csd, 127, 126) == 1u) {          /* CSD 2.0: (C_SIZE + 1) x 512 KiB */
        uint64_t n = ((uint64_t)sd_bits(csd, 69, 48) + 1u) * 1024u;
        return n > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)n;   /* 2 TiB exactly (C_SIZE 0x3FFFFF): one sector short
                                                                 rather than 0 (32-bit sector numbers, as MBR) */
    }
    uint32_t c_size = sd_bits(csd, 73, 62), mult = sd_bits(csd, 49, 47), bl = sd_bits(csd, 83, 80);
    uint64_t bytes = (uint64_t)(c_size + 1u) << (mult + 2u + bl);
    return (uint32_t)(bytes / 512u);
}

static uint32_t aligned_buf[128];                /* 512 bytes: SCR, SD status, switch status, EXT_CSD */

int sd_identify(struct sd_card *c, unsigned host)
{
    *c = (struct sd_card){ .host = host, .width = 1 };
    k_time_t from = port_now();
    int e = mshc_init(host);
#if MSHC_WRITES
    int busy = mshc_ready(host);                 /* still programming: no CMD0, whatever became of the start */
    if (busy || port_now() - from > 200u * MS)   /* (it was until just now: the caller checks in first, as what */
        e = busy == MSHC_ETIMEOUT ? busy : MSHC_EBUSY; /* follows takes up to 1.5 s of its own) */
#endif
    (void)from;
    if (e) {
        c->err = e;
        return e;
    }
    c->clk_hz = 400000u;
    struct mshc_cmd m0 = { .idx = 0, .resp = MSHC_R_NONE, .init = 1 };
    if ((e = run(c, &m0)))
        return e;

    uint32_t r;
    if (cmd(c, 8, 0x1AAu, MSHC_R_SHORT, &r) == MSHC_OK && (r & 0xFFFu) == 0x1AAu)
        c->sd_v2 = 1;
    c->err = 0;

    /* SD if the card answers CMD55 */
    if (cmd(c, 55, 0, MSHC_R_SHORT, 0) == MSHC_OK) {
        c->is_sd = 1;
        k_time_t end = port_now() + 1500u * MS;
        for (;;) {
            if ((e = acmd(c, 41, (c->sd_v2 ? 0x40000000u : 0u) | 0x00FF8000u, MSHC_R_SHORT_NOCRC, &r, 0, 0)))
                return e;
            if (r & 0x80000000u)
                break;
            if (port_now() > end) {
                c->err = MSHC_ETIMEOUT;
                c->err_cmd = 0x80u | 41u;
                return MSHC_ETIMEOUT;
            }
            k_sleep(MS);                         /* power-up can take up to a second: let other tasks run */
        }
        c->ocr = r;
        c->ccs = (uint8_t)((r >> 30) & 1u);
        struct mshc_cmd m2 = { .idx = 2, .resp = MSHC_R_LONG };
        if ((e = run(c, &m2)))
            return e;
        long_resp(c->cid, &m2);
        if ((e = cmd(c, 3, 0, MSHC_R_SHORT, &r)))
            return e;
        c->rca = r >> 16;
    } else {
        /* MMC: CMD1 loop, host-assigned RCA */
        c->err = 0;
        c->is_mmc = 1;
        k_time_t end = port_now() + 1500u * MS;
        for (;;) {
            if ((e = cmd(c, 1, 0x40FF8000u, MSHC_R_SHORT_NOCRC, &r)))
                return e;
            if (r & 0x80000000u)
                break;
            if (port_now() > end) {
                c->err = MSHC_ETIMEOUT;
                c->err_cmd = 1;
                return MSHC_ETIMEOUT;
            }
            k_sleep(MS);
        }
        c->ocr = r;
        c->ccs = (uint8_t)((r >> 30) & 1u);
        struct mshc_cmd m2 = { .idx = 2, .resp = MSHC_R_LONG };
        if ((e = run(c, &m2)))
            return e;
        long_resp(c->cid, &m2);
        c->rca = 1u;
        if ((e = cmd(c, 3, c->rca << 16, MSHC_R_SHORT, 0)))
            return e;
    }
    struct mshc_cmd m9 = { .idx = 9, .resp = MSHC_R_LONG, .arg = c->rca << 16 };
    if ((e = run(c, &m9)))
        return e;
    long_resp(c->csd, &m9);
    if ((e = cmd(c, 7, c->rca << 16, MSHC_R_SHORT, 0)))
        return e;
    c->present = 1;

    if (c->is_sd) {
        c->sectors = csd_sectors(c->csd);
        if (!c->ccs && (e = cmd(c, 16, 512u, MSHC_R_SHORT, 0)))
            return e;
        if ((e = acmd(c, 51, 0, MSHC_R_SHORT, 0, 8, aligned_buf)))
            return e;
        for (int i = 0; i < 8; i++)
            c->scr[i] = ((uint8_t *)aligned_buf)[i];
        if (acmd(c, 13, 0, MSHC_R_SHORT, 0, 64, aligned_buf) == MSHC_OK)
            for (int i = 0; i < 64; i++)
                c->sdstat[i] = ((uint8_t *)aligned_buf)[i];
        c->err = 0;
    } else {
        struct mshc_cmd m8 = { .idx = 8, .resp = MSHC_R_SHORT, .blksz = 512, .nblk = 1, .buf = aligned_buf };
        if ((e = run(c, &m8)))
            return e;
        const uint8_t *x = (const uint8_t *)aligned_buf;
        c->sectors = (uint32_t)x[212] | (uint32_t)x[213] << 8 | (uint32_t)x[214] << 16 | (uint32_t)x[215] << 24;
        if (!c->sectors)
            c->sectors = csd_sectors(c->csd);
        for (int i = 0; i < 64; i++)             /* keep the first 64 bytes of EXT_CSD for the report */
            c->sdstat[i] = x[192 + i];
    }
    return MSHC_OK;
}

int sd_set_width4(struct sd_card *c)
{
    if (!c->is_sd || !(c->scr[1] & 0x04u))       /* SCR SD_BUS_WIDTHS bit 2 = 4-bit */
        return MSHC_EPARAM;
    int e = acmd(c, 6, 2u, MSHC_R_SHORT, 0, 0, 0);
    if (e)
        return e;
    mshc_set_width(c->host, 4);
    c->width = 4;
    return MSHC_OK;
}

static int switch_func(struct sd_card *c, uint32_t arg)
{
    struct mshc_cmd m = { .idx = 6, .resp = MSHC_R_SHORT, .arg = arg, .blksz = 64, .nblk = 1, .buf = aligned_buf };
    int e = run(c, &m);
    if (!e)
        for (int i = 0; i < 64; i++)
            c->sw[i] = ((uint8_t *)aligned_buf)[i];
    return e;
}

int sd_set_high_speed(struct sd_card *c)
{
    if (!c->is_sd || ((c->scr[0] & 0x0Fu) < 1u))  /* SD_SPEC 1.10+ has CMD6 */
        return MSHC_EPARAM;
    int e = switch_func(c, 0x00FFFFF1u);         /* mode 0: check group 1 function 1 */
    if (e)
        return e;
    if (!(c->sw[13] & 0x02u))                    /* group 1 support bits 415:400: bit 401 = High Speed */
        return MSHC_EPARAM;
    if ((e = switch_func(c, 0x80FFFFF1u)))       /* mode 1: set (volatile; CMD0 or a power cut undoes it) */
        return e;
    if ((c->sw[16] & 0x0Fu) != 1u)               /* bits 379:376: function selected in group 1 */
        return MSHC_EPARAM;
    c->hs = 1;
    return MSHC_OK;
}

uint32_t sd_set_clock(struct sd_card *c, uint32_t hz)
{
    uint32_t limit = c->hs ? 50000000u : 25000000u;
    if (hz > limit)
        hz = limit;
    c->clk_hz = mshc_set_clock(c->host, hz);
    return c->clk_hz;
}

/* A CRC or data error (the transfer itself failed: a bad bit on the bus, a missing start or end bit) is read again,
 * twice at most, as SD hosts commonly do; the failed command has been stopped (CMD12) by then. A timeout is not
 * retried: a card that stopped answering (or was pulled) would hold the caller for three read limits, near the
 * watchdog, and card-out has its own path. */
#define SD_READ_TRIES 3
int sd_read(struct sd_card *c, uint32_t lba, uint32_t n, void *buf)
{
    if (!c->present || !n || lba >= c->sectors || n > c->sectors - lba)
        return MSHC_EPARAM;
    int e = MSHC_OK;
    for (int t = 0; t < SD_READ_TRIES; t++) {
        struct mshc_cmd m = { .idx = (uint8_t)(n == 1u ? 17 : 18), .resp = MSHC_R_SHORT,
                              .arg = c->ccs ? lba : lba * 512u, .blksz = 512, .nblk = n, .buf = buf, .dma = c->dma,
                              .more = n > 1u && c->ccs && c->more <= c->sectors - lba - n ? c->more : 0u };
        e = run(c, &m);
        if (!e || e == MSHC_EPARAM || e == MSHC_EREFUSED)
            break;
        e = end_read(c, e);
        if (e != MSHC_ECRC && e != MSHC_EDATA)
            break;
        if (t + 1 < SD_READ_TRIES)
            c->retried++;
    }
    return e;
}

int sd_read_multi(struct sd_card *c, uint32_t lba, uint32_t n, void *buf)
{
    if (!c->present || !n || lba >= c->sectors || n > c->sectors - lba)
        return MSHC_EPARAM;
    struct mshc_cmd m = { .idx = 18, .resp = MSHC_R_SHORT, .arg = c->ccs ? lba : lba * 512u, .blksz = 512, .nblk = n,
                          .buf = buf, .dma = c->dma };
    int e = run(c, &m);
    if (e && e != MSHC_EPARAM && e != MSHC_EREFUSED)
        e = end_read(c, e);
    return e;
}

void sd_go_idle(struct sd_card *c)
{
    struct mshc_cmd m = { .idx = 0, .resp = MSHC_R_NONE };
#if MSHC_WRITES
    int e;
    while ((e = mshc_ready(c->host)) == MSHC_EBUSY) {
    }
    if (e)
        return;                                  /* it hangs in its busy phase: no CMD0 then either */
#endif
    c->clk_hz = mshc_set_clock(c->host, 400000u);
    mshc_set_width(c->host, 1);
    (void)mshc_cmd(c->host, &m);
    c->width = 1;
    c->hs = 0;
}

#if MSHC_WRITES
/* card status (R1) error bits: OUT_OF_RANGE, ADDRESS_ERROR, BLOCK_LEN_ERROR, ERASE_SEQ_ERROR, ERASE_PARAM,
   WP_VIOLATION, LOCK_UNLOCK_FAILED, COM_CRC_ERROR, ILLEGAL_COMMAND, CARD_ECC_FAILED, CC_ERROR, ERROR, CSD_OVERWRITE,
   WP_ERASE_SKIP (SD Physical Layer Simplified Specification § 4.10.1) */
#define R1_ERRORS 0xFDF98008u
#define ST_PRG  7u

int sd_write(struct sd_card *c, uint32_t lba, uint32_t n, const void *buf)
{
    if (!c->present || !n || n > MSHC_WRITE_MAX || lba >= c->sectors || n > c->sectors - lba)
        return MSHC_EPARAM;
    uint32_t r1 = 0;
    int e = mshc_write(c->host, lba, !c->ccs, n, buf, &r1);
    if (!e && (r1 & R1_ERRORS))
        e = MSHC_EDATA;
    /* the card's own verdict after the busy phase: back in transfer state, no error bit (CMD13 polled while it
       still programs) */
    k_time_t end = port_now() + 600u * MS;       /* (SDXC: up to 500 ms) */
    uint32_t st = 0;
    for (;;) {
        int e2 = cmd(c, 13, c->rca << 16, MSHC_R_SHORT, &st);
        if (e2) {
            if (!e)
                e = e2;
            break;
        }
        if (R1_STATE(st) != ST_PRG || port_now() > end) {
            if (e == MSHC_ETIMEOUT && R1_STATE(st) == ST_TRAN)
                e = MSHC_EDATA;                  /* it answers and is ready: this write failed, the card isn't silent */
            break;
        }
    }
    if (!e && ((st & R1_ERRORS) || R1_STATE(st) != ST_TRAN))
        e = MSHC_EDATA;
    if (e) {
        c->err = e;
        c->err_cmd = (uint8_t)(n == 1u ? 24 : 25);
        c->err_rint = st;
    }
    return e;
}
#endif
