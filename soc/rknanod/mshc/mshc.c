/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SD/MMC host controllers, polled PIO reads (or DMAC1), guarded PIO block writes when the image enables them.
 * See munix/rk_mshc.h.
 * Register layout and command word: MUNIX specs storage.md § Registers that matter (TRM ch10.4); clock change
 * procedure: storage.md § Clocks and resets (TRM ch10.5.1).
 *
 * Every function that touches a controller register is named mshc_*: the image check (mkimage --storage-in)
 * proves that no other code holds a controller address.
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_mshc.h"
#include "munix/rk_dmac.h"
#include "munix/kernel.h"

#define MS K_TICKS_PER_MS

/* registers */
#define R_CTRL     0x00u
#define R_PWREN    0x04u
#define R_CLKDIV   0x08u
#define R_CLKSRC   0x0Cu
#define R_CLKENA   0x10u
#define R_TMOUT    0x14u
#define R_CTYPE    0x18u
#define R_BLKSIZ   0x1Cu
#define R_BYTCNT   0x20u
#define R_INTMASK  0x24u
#define R_CMDARG   0x28u
#define R_CMD      0x2Cu
#define R_RESP0    0x30u
#define R_RINTSTS  0x44u
#define R_STATUS   0x48u
#define R_FIFOTH   0x4Cu
#define R_FIFO     0x200u

/* CMD word */
#define C_RESP       (1u << 6)
#define C_LONG       (1u << 7)
#define C_CRC        (1u << 8)
#define C_DATA       (1u << 9)
#define C_WRITE      (1u << 10)                  /* only in mshc_write_store (option writes) */
#define C_WAITPRV    (1u << 13)
#define C_STOP       (1u << 14)
#define C_INIT       (1u << 15)
#define C_UPDCLK     (1u << 21)
#define C_HOLD       (1u << 29)
#define C_START      (1u << 31)

/* RINTSTS */
#define I_RE    (1u << 1)
#define I_CD    (1u << 2)
#define I_DTO   (1u << 3)
#define I_RXDR  (1u << 5)
#define I_RCRC  (1u << 6)
#define I_DCRC  (1u << 7)
#define I_RTO   (1u << 8)
#define I_DRTO  (1u << 9)
#define I_HTO   (1u << 10)
#define I_FRUN  (1u << 11)
#define I_HLE   (1u << 12)
#define I_SBE   (1u << 13)
#define I_ACD   (1u << 14)
#define I_EBE   (1u << 15)
#define I_DERR  (I_DCRC | I_DRTO | I_HTO | I_FRUN | I_SBE | I_EBE)
/* writes: the host running dry (HTO) only pauses the card clock until the FIFO is filled again (TRM ch10, block
   write step 7), so it is not an error there */
#define I_TXDR  (1u << 4)
#define I_WERR  (I_DCRC | I_DRTO | I_FRUN | I_SBE | I_EBE)
#define S_FULL  (1u << 3)                        /* STATUS fifo_full */
#define S_BUSY  (1u << 9)                        /* STATUS data_busy: the card holds D0 low */

#define XTAL_HZ 24000000u

static uint32_t refused;
static int dma_ch[2] = { -1, -1 };              /* per controller: the two may read at once from two tasks */
static uint8_t fifoth_changed[2];               /* FIFOTH holds a value other than mshc_init's */
#define MSHC_LLI 10u                            /* 256 sectors = 32768 words = 9 blocks of 4080 */
static struct rk_dma_lli dma_lli[2][MSHC_LLI];
static uint32_t cur_hz[2] = { 400000u, 400000u };
static uint8_t cur_width[2] = { 1, 1 };

static inline uintptr_t mshc_base(unsigned id)
{
    return id == MSHC_EMMC ? 0x60030000u : 0x60020000u;
}
#define RG(id, off) (*(volatile uint32_t *)(mshc_base(id) + (off)))

static int mshc_wait_clear(unsigned id, uint32_t off, uint32_t bits, uint32_t ms)
{
    k_time_t end = port_now() + (k_time_t)ms * MS;
    while (RG(id, off) & bits)
        if (port_now() > end)
            return MSHC_ETIMEOUT;
    return MSHC_OK;
}

static int sleep_waits;                          /* mshc_sleep_while_waiting */
#if MSHC_WRITES
/* the card keeps D0 low while it programs: about 0.3 ms as a rule, but now and then 95 ms on the AP30's internal flash
   (M12b on the device, 2026-12-27: about one write in twenty). So after the first 0.5 ms from `from` the task sleeps
   between looks, and tasks below it run meanwhile. A slow card is no hang: the watchdog is told, for the callers of
   this task too (k_wd_checkin). Every such wait ends after WRITE_MS, so a hang still shows.
   WRITE_MS: over the 500 ms that the specification allows, as some cards take longer. Giving up earlier would report a
   write as failed that is still going on, and write it again */
#define WRITE_MS 3000u
static void write_wait_step(k_time_t from)
{
    if (sleep_waits && k_self() && port_now() - from > MS / 2u) {
        k_wd_checkin();
        k_sleep(MS / 2u);
    }
}
static int mshc_wait_busy(unsigned id, uint32_t ms)
{
    k_time_t from = port_now(), end = from + (k_time_t)ms * MS;
    while (RG(id, R_STATUS) & S_BUSY) {
        if (port_now() > end)
            return RG(id, R_STATUS) & S_BUSY ? MSHC_ETIMEOUT : MSHC_OK;   /* (slept past the end: a last look) */
        write_wait_step(from);
    }
    return MSHC_OK;
}
#else
#define mshc_wait_busy(id, ms) mshc_wait_clear(id, R_STATUS, S_BUSY, ms)
#endif

#if MSHC_WRITES
/* May the card be reset? While it programs, a CMD0 "may destroy the data contents on the card" (SD Physical Layer 4.3), and
   real cards can take up to 3 s, well past the 250 or 500 ms of the specification. One call waits 500 ms at most: the
   caller may have to check in with the watchdog, and asks again. After 3 s in all the card counts as hung:
   MSHC_ETIMEOUT, and only taking its power away helps. Its clock keeps running meanwhile (mshc_set_clock): it needs
   one to end the busy phase */
int mshc_ready(unsigned id)
{
    static k_time_t since[2];
    k_time_t from = port_now();
    int e = mshc_wait_busy(id, 500);
    if (!e) {
        since[id & 1u] = 0;
        return MSHC_OK;
    }
    if (!since[id & 1u])
        since[id & 1u] = from;
    if (port_now() - since[id & 1u] <= 3000u * MS)
        return MSHC_EBUSY;
    since[id & 1u] = 0;
    return MSHC_ETIMEOUT;
}
#endif

/* the only store to the CMD register */
static void mshc_cmd_store(unsigned id, uint32_t w)
{
    RG(id, R_CMD) = w & ~C_WRITE;
}

static int mshc_clock_update(unsigned id)
{
    for (int tries = 0; tries < 3; tries++) {
        RG(id, R_RINTSTS) = I_HLE;
        mshc_cmd_store(id, C_START | C_UPDCLK | C_WAITPRV);
        if (mshc_wait_clear(id, R_CMD, C_START, 50) == MSHC_OK && !(RG(id, R_RINTSTS) & I_HLE))
            return MSHC_OK;
    }
    return MSHC_ETIMEOUT;
}

void mshc_snapshot(unsigned id, struct mshc_regs *r)
{
    r->cru_clksel7 = CRU_REG(CRU_CLKSEL_CON(7));
    r->cru_gate1 = CRU_REG(CRU_CLKGATE_CON(1));
    r->cru_gate6 = CRU_REG(CRU_CLKGATE_CON(6));
    unsigned h = id == MSHC_EMMC ? CLK_HCLK_EMMC : CLK_HCLK_SDMMC;
    if (cru_gated(h)) {                          /* bus clock off: registers not readable */
        r->ctrl = r->pwren = r->clkdiv = r->clksrc = r->clkena = r->tmout = 0xFFFFFFFFu;
        r->ctype = r->blksiz = r->intmask = r->status = r->fifoth = r->rintsts = 0xFFFFFFFFu;
        return;
    }
    r->ctrl = RG(id, R_CTRL);
    r->pwren = RG(id, R_PWREN);
    r->clkdiv = RG(id, R_CLKDIV);
    r->clksrc = RG(id, R_CLKSRC);
    r->clkena = RG(id, R_CLKENA);
    r->tmout = RG(id, R_TMOUT);
    r->ctype = RG(id, R_CTYPE);
    r->blksiz = RG(id, R_BLKSIZ);
    r->intmask = RG(id, R_INTMASK);
    r->status = RG(id, R_STATUS);
    r->fifoth = RG(id, R_FIFOTH);
    r->rintsts = RG(id, R_RINTSTS);
}

uint32_t mshc_set_clock(unsigned id, uint32_t hz)
{
    if (!hz)
        return 0;
#if MSHC_WRITES
    if (mshc_wait_busy(id, 500))                 /* never while the card programs: see mshc_ready */
        return 0;
#else
    (void)mshc_wait_clear(id, R_STATUS, 1u << 9, 500);   /* data not busy */
#endif
    RG(id, R_CLKENA) = 0;
    if (mshc_clock_update(id))
        return 0;
    uint32_t src_xtal, div, clkdiv, actual;
    if (hz <= XTAL_HZ) {                         /* 24 MHz crystal, CRU divider 1, MSHC divider */
        src_xtal = 1u;
        div = 0;
        clkdiv = hz >= XTAL_HZ ? 0u : (XTAL_HZ + 2u * hz - 1u) / (2u * hz);
        actual = clkdiv ? XTAL_HZ / (2u * clkdiv) : XTAL_HZ;
    } else {                                     /* PLL, CRU divider so that the card clock <= hz */
        uint32_t pll = rk_clk_pll_now_hz();
        if (!pll)
            return 0;
        src_xtal = 0;
        div = (pll + hz - 1u) / hz - 1u;
        if (div > 31u)
            div = 31u;
        clkdiv = 0;
        actual = pll / (div + 1u);
    }
    uint32_t v = (src_xtal << 7) | div;
    if (id == MSHC_EMMC)
        CRU_REG(CRU_CLKSEL_CON(7)) = RK_MASKED(0x9F00u, v << 8);
    else
        CRU_REG(CRU_CLKSEL_CON(7)) = RK_MASKED(0x009Fu, v);
    RG(id, R_CLKSRC) = 0;
    RG(id, R_CLKDIV) = clkdiv;
    if (mshc_clock_update(id))
        return 0;
    RG(id, R_CLKENA) = 1u;                       /* card 0 clock on, no low-power gating */
    if (mshc_clock_update(id))
        return 0;
    cur_hz[id & 1u] = actual;
    return actual;
}

void mshc_set_width(unsigned id, unsigned bits)
{
    RG(id, R_CTYPE) = bits == 4u ? 1u : 0u;
    cur_width[id & 1u] = (uint8_t)(bits == 4u ? 4u : 1u);
}

/* after a data error or timeout: stop the card sending (CMD12) and empty the FIFO */
/* CMD12 STOP_TRANSMISSION (R1b) after a multi-block read */
static void mshc_stop(unsigned id)
{
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
    RG(id, R_CMDARG) = 0;
    mshc_cmd_store(id, C_START | C_HOLD | C_RESP | C_CRC | C_STOP | 12u);
    (void)mshc_wait_clear(id, R_CMD, C_START, 50);
    k_time_t end = port_now() + 50u * MS;
    while (!(RG(id, R_RINTSTS) & (I_CD | I_RTO)) && port_now() < end) {
    }
    (void)mshc_wait_busy(id, 500);
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
}

static void mshc_abort(unsigned id, int multi)
{
    RG(id, R_CTRL) = RG(id, R_CTRL) | 6u;        /* FIFO + DMA reset */
    (void)mshc_wait_clear(id, R_CTRL, 6u, 10);
    if (multi)
        mshc_stop(id);
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
}

int mshc_init(unsigned id)
{
    if (id == MSHC_EMMC) {
        /* the loader left the internal flash's host clocked and its pins muxed: no pin or CRU reset change */
        cru_gate(CLK_HCLK_EMMC, 0);
        cru_gate(CLK_EMMC, 0);
    } else {
        cru_gate(CLK_HCLK_SDMMC, 0);
        cru_gate(CLK_SDMMC, 0);
        cru_reset(RST_SDMMC, 0);                 /* release only, never assert */
        /* GPIO1_A5..A7 (CMD, CLK, D0), GPIO1_B0..B2 (D1..D3): function 1; GPIO1_A0..A4 / B3 untouched */
        GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0xFC00u, 0x5400u);
        GRF_REG(GRF_IOMUX(1, 1)) = RK_MASKED(0x003Fu, 0x0015u);
    }
    RG(id, R_CTRL) = 7u;                         /* controller, FIFO, DMA reset; global IRQ off (polled) */
    if (mshc_wait_clear(id, R_CTRL, 7u, 50))
        return MSHC_ETIMEOUT;
    RG(id, R_INTMASK) = 0;
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
    RG(id, R_FIFOTH) = (3u << 28) | (15u << 16) | 16u;   /* burst 16, RX watermark 15, TX 16 (stock) */
    fifoth_changed[id & 1u] = 0;
    RG(id, R_TMOUT) = 0xFFFFFFFFu;
    RG(id, R_CTYPE) = 0;
    cur_width[id & 1u] = 1;
    /* 1 = card power on: the stock driver writes 1 to switch a card on and 0 to switch it off (storage.md,
       AP30 SDC_Power); no power cycle here */
    RG(id, R_PWREN) = 1u;
    return mshc_set_clock(id, 400000u) ? MSHC_OK : MSHC_ETIMEOUT;
}

/* allow-list: test_images.md § T4 safety */
static int mshc_allowed(const struct mshc_cmd *c)
{
    if (c->app)                                  /* ACMD6 bus width, ACMD13 SD status, ACMD41 OCR, ACMD51 SCR */
        return c->idx == 6u || c->idx == 13u || c->idx == 41u || c->idx == 51u;
    switch (c->idx) {
    case 0: case 1: case 2: case 3: case 7: case 8: case 9: case 10:
    case 12: case 13: case 16: case 17: case 18: case 55:
        return 1;
    case 6:                                      /* SD SWITCH_FUNC only; on MMC it writes EXT_CSD */
        return c->is_sd;
    default:                                     /* above all CMD24/25, 27, 28/29, 32/33/38, 42, 56 */
        return 0;
    }
}

uint32_t mshc_refused(void) { return refused; }

/* design_review S2, D9: while a DMA transfer runs, the calling task parks until the channel's transfer-complete
   interrupt (k_park / k_unpark), so other tasks get the CPU for the whole read (16 KiB: about 0.8 ms of transfer plus
   up to ~1 ms of card access time). Before D9 it slept in 200 us steps: 1.0-1.8 % of the read rate on the device
   (T11, 2026-12-21). One waiter per channel in use: per controller, or one for both when they share a channel (then
   only one reads at a time). */
static struct k_task *volatile dma_waiter[2];
static inline unsigned waiter_slot(unsigned id) { return dma_ch[0] == dma_ch[1] ? 0u : id; }

static void mshc_dma_done(unsigned ch, int err)
{
    (void)err;
    k_unpark(dma_waiter[dma_ch[0] == (int)ch ? waiter_slot(0) : waiter_slot(1)]);
}

static void hook_dma(void)
{
    for (unsigned id = 0; id < 2u; id++)
        if (sleep_waits && dma_ch[id] >= 0)
            rk_dma_on_done((unsigned)dma_ch[id], mshc_dma_done);
}

void mshc_use_dma(int channel) { dma_ch[0] = dma_ch[1] = channel; hook_dma(); }
void mshc_use_dma_for(unsigned id, int channel) { if (id < 2u) dma_ch[id] = channel; hook_dma(); }
/* burst of the FIFO-to-DMA handshake (FIFOTH bits 30:28 and the DMAC1 burst, codes 1 / 2 / 3 = 4 / 8 / 16 words,
   RX watermark = burst - 1): 16 words as stock by default; design_review C6 sweeps it */
static unsigned burst_code = 3u;
void mshc_set_burst(unsigned code) { if (code >= 1u && code <= 3u) burst_code = code; }
void mshc_sleep_while_waiting(int on) { sleep_waits = on; hook_dma(); }

/* parks while the DMA runs (its interrupt ends the park), at most 2 ms at a time: a data error that stops the
   transfer early ends no DMA, so the loop looks at the controller's error bits again (with 200 us sleeps it did
   every 200 us; a read that fails this way is noticed within 2 ms instead of at the read's limit). Once the DMA is
   done and only the controller's data-over is missing, short sleeps */
static void dma_wait_step(unsigned id, k_time_t end)
{
    if (!sleep_waits || !k_self())
        return;
    if (rk_dma_busy((unsigned)dma_ch[id])) {
        k_time_t now = port_now();
        if (now < end) {
            k_time_t left = end - now, cap = 2u * MS;
            (void)k_park((uint32_t)(left < cap ? left : cap));
        }
    } else {
        k_sleep(20u * (uint32_t)K_TICKS_PER_US);
    }
}

/* start DMAC1 from the host's FIFO window into buf */
static int mshc_dma_start(unsigned id, void *buf, uint32_t words)
{
    struct rk_dma_p2m p = {
        .src = mshc_base(id) + R_FIFO, .request = id == MSHC_EMMC ? 13u : 12u,
        .width = RK_DMA_W32, .msize = burst_code,   /* = FIFOTH burst size and RX watermark + 1 */
    };
    return rk_dma_p2m_start((unsigned)dma_ch[id], &p, buf, words, dma_lli[id], MSHC_LLI);
}

static void mshc_dma_stop(unsigned id)
{
    rk_dma_abort((unsigned)dma_ch[id]);
    (void)rk_dma_wait_poll((unsigned)dma_ch[id], 24u);
    RG(id, R_CTRL) = RG(id, R_CTRL) & ~(1u << 5);
}

#if MSHC_PRESENCE
static int (*presence[2])(void);
void mshc_set_presence(unsigned id, int (*present)(void)) { presence[id & 1u] = present; }
/* 1 once the slot has read empty for 1 ms; *since: when it first did in this wait (0: it has a card) */
static int slot_empty(unsigned id, k_time_t *since)
{
    int (*f)(void) = presence[id & 1u];
    if (!f || f()) { *since = 0; return 0; }
    k_time_t now = port_now();
    if (!*since) { *since = now | 1u; return 0; }
    return now > *since && now - *since >= 1u * MS;
}
#else
#define slot_empty(id, since) ((void)(since), 0)
#endif

int mshc_cmd(unsigned id, struct mshc_cmd *c)
{
    if (!mshc_allowed(c)) {
        refused++;
        return MSHC_EREFUSED;
    }
    if (c->blksz && (!c->buf || ((uintptr_t)c->buf & 3u) || !c->nblk || (c->blksz & 3u)))
        return MSHC_EPARAM;
    int use_dma = c->dma && c->blksz && dma_ch[id] >= 0 && ((uint32_t)c->blksz * c->nblk) % 64u == 0 &&
                  (uint32_t)c->blksz * c->nblk / 4u <= RK_DMA_BLOCK_MAX * MSHC_LLI;

    uint32_t w = C_START | C_HOLD | (c->idx & 0x3Fu);
    if (c->resp != MSHC_R_NONE)
        w |= C_RESP;
    if (c->resp == MSHC_R_LONG)
        w |= C_LONG;
    if (c->resp == MSHC_R_SHORT || c->resp == MSHC_R_LONG)
        w |= C_CRC;
    if (c->init)
        w |= C_INIT;
    if (!c->app && c->idx == 12u)
        w |= C_STOP;
    else
        w |= C_WAITPRV;
    if (c->blksz) {
        w |= C_DATA;                             /* read: the write-direction bit stays clear */
        /* CMD18 ends with our own CMD12 after the data (the stock driver's way; no auto-stop) */
        RG(id, R_CTRL) = RG(id, R_CTRL) | 2u;     /* FIFO reset */
        (void)mshc_wait_clear(id, R_CTRL, 2u, 10);
        if (burst_code != 3u || fifoth_changed[id & 1u]) {   /* the default (init value): no extra write */
            unsigned words = burst_code == 1u ? 4u : burst_code == 2u ? 8u : 16u;
            RG(id, R_FIFOTH) = (burst_code << 28) | ((words - 1u) << 16) | 16u;
            fifoth_changed[id & 1u] = burst_code != 3u;
        }
        RG(id, R_BLKSIZ) = c->blksz;
        RG(id, R_BYTCNT) = (uint32_t)c->blksz * c->nblk;
        if (use_dma) {
            RG(id, R_CTRL) = RG(id, R_CTRL) | (1u << 5);         /* external DMA interface on */
            if (sleep_waits && k_self()) {
                dma_waiter[waiter_slot(id)] = k_self();
                (void)k_park(K_NOWAIT);          /* an unpark left from an earlier transfer */
            }
            if (mshc_dma_start(id, c->buf, (uint32_t)c->blksz * c->nblk / 4u)) {
                RG(id, R_CTRL) = RG(id, R_CTRL) & ~(1u << 5);
                return MSHC_EPARAM;
            }
        }
    }
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
    RG(id, R_CMDARG) = c->arg;
    mshc_cmd_store(id, w);

    if (mshc_wait_clear(id, R_CMD, C_START, 50)) {
        c->rintsts = RG(id, R_RINTSTS);
        if (use_dma)
            mshc_dma_stop(id);
        return MSHC_ETIMEOUT;
    }
    k_time_t end = port_now() + 200u * MS;
    uint32_t st;
    while (!((st = RG(id, R_RINTSTS)) & (I_CD | I_RTO)))
        if (port_now() > end) {
            c->rintsts = st;
            if (use_dma)
                mshc_dma_stop(id);
            return MSHC_ETIMEOUT;
        }
    c->rintsts = st;
    if ((st & I_RTO) || ((w & C_CRC) && (st & I_RCRC)) || (st & I_RE)) {
        if (use_dma)
            mshc_dma_stop(id);
        return (st & I_RTO) ? MSHC_ETIMEOUT : MSHC_ECRC;
    }
    c->r[0] = RG(id, R_RESP0);
    c->r[1] = RG(id, R_RESP0 + 4u);
    c->r[2] = RG(id, R_RESP0 + 8u);
    c->r[3] = RG(id, R_RESP0 + 12u);

    if (c->blksz && use_dma) {
        int multi = !c->app && c->idx == 18u;
        uint32_t bus_ms = (uint32_t)((uint64_t)c->blksz * c->nblk * 8u * 1000u /
                                     ((uint64_t)cur_hz[id & 1u] * cur_width[id & 1u])) + 1u;
        uint32_t lim = 200u + 2u * bus_ms;
        if (lim > 1000u)
            lim = 1000u;
        end = port_now() + lim * MS;
        k_time_t out = 0;
        for (;;) {                               /* data transfer over and the DMAC done */
            st = RG(id, R_RINTSTS);
            if (st & I_DERR) {
                c->rintsts = st;
                mshc_dma_stop(id);
                mshc_abort(id, multi);
                return MSHC_EDATA;
            }
            if ((st & I_DTO) && !rk_dma_busy((unsigned)dma_ch[id]))
                break;
            dma_wait_step(id, end);
            if (port_now() > end || slot_empty(id, &out)) {
                c->rintsts = st;
                mshc_dma_stop(id);
                mshc_abort(id, multi);
                return MSHC_ETIMEOUT;
            }
        }
        int de = rk_dma_wait_poll((unsigned)dma_ch[id], 24000u);
        RG(id, R_CTRL) = RG(id, R_CTRL) & ~(1u << 5);
        c->rintsts = RG(id, R_RINTSTS);
        if (multi)
            mshc_stop(id);
        if (de)
            return MSHC_EDATA;
    } else if (c->blksz) {
        volatile uint32_t *fifo = (volatile uint32_t *)(mshc_base(id) + R_FIFO);
        uint32_t *p = (uint32_t *)c->buf;
        uint32_t left = (uint32_t)c->blksz * c->nblk / 4u;
        /* twice the bus time at the current clock and width, plus 200 ms (SD read access <= 100 ms) */
        uint32_t bus_ms = (uint32_t)((uint64_t)c->blksz * c->nblk * 8u * 1000u /
                                     ((uint64_t)cur_hz[id & 1u] * cur_width[id & 1u])) + 1u;
        uint32_t lim = 200u + 2u * bus_ms;
        if (lim > 1000u)                         /* stay below the 1.4 s watchdog: callers keep runs short */
            lim = 1000u;
        end = port_now() + lim * MS;
        int multi = !c->app && c->idx == 18u;
        k_time_t out = 0, quiet = 0;             /* since when no word came; 0: one did */
        for (;;) {
            st = RG(id, R_RINTSTS);
            if (st & I_DERR) {
                c->rintsts = st;
                mshc_abort(id, multi);
                return MSHC_EDATA;
            }
            uint32_t n = (RG(id, R_STATUS) >> 17) & 0x1FFFu;
            if (n > left) n = left;
            uint32_t some = n;                   /* words taken: `left` falls, so a look that took some needs no clock */
            left -= n;
            for (; n >= 4u; n -= 4u, p += 4) {   /* at 48 MHz the bus is as fast as this loop */
                uint32_t a = *fifo, b = *fifo, d = *fifo, e = *fifo;
                p[0] = a; p[1] = b; p[2] = d; p[3] = e;
            }
            for (; n; n--) *p++ = *fifo;
            if (st & I_RXDR)
                RG(id, R_RINTSTS) = I_RXDR;
            if ((st & I_DTO) && !((RG(id, R_STATUS) >> 17) & 0x1FFFu))
                break;
            if (some) {
                quiet = 0;
                continue;
            }
            k_time_t now = port_now();
            if (now > end || slot_empty(id, &out)) {
                c->rintsts = st;
                mshc_abort(id, multi);
                return MSHC_ETIMEOUT;
            }
            /* a card answers in under 1 ms as a rule, but may take 100: from then on the task sleeps between looks, and tasks
               below it run (as write_wait_step). With its FIFO full the controller stops the card's clock: no word is lost */
            if (!quiet) quiet = now | 1u;
            else if (sleep_waits && k_self() && now > quiet && now - quiet > 1u * MS) k_sleep(MS / 4u);
        }
        c->rintsts = RG(id, R_RINTSTS);
        if (multi)
            mshc_stop(id);
        if (left) {
            mshc_abort(id, multi);
            return MSHC_EDATA;
        }
    }
    if (!c->app && (c->idx == 7u || c->idx == 12u))   /* R1b: wait while the card holds D0 low */
        (void)mshc_wait_clear(id, R_STATUS, 1u << 9, 500);
    return MSHC_OK;
}

#if MSHC_WRITES
static int (*wguard[2])(void *ctx, uint32_t lba, uint32_t n);
static void *wguard_ctx[2];
static uint32_t written;

void mshc_set_write_guard(unsigned id, int (*allow)(void *ctx, uint32_t lba, uint32_t n), void *ctx)
{
    wguard[id & 1u] = allow;
    wguard_ctx[id & 1u] = ctx;
}

uint32_t mshc_writes_done(void) { return written; }

/* the only store to the CMD register that keeps the write-direction bit */
static void mshc_write_store(unsigned id, uint32_t w)
{
    RG(id, R_CMD) = w;
}

/* push words into the TX FIFO while it has room; returns the words left */
static uint32_t mshc_fill(unsigned id, const uint32_t **p, uint32_t left)
{
    volatile uint32_t *fifo = (volatile uint32_t *)(mshc_base(id) + R_FIFO);
    while (left && !(RG(id, R_STATUS) & S_FULL)) {
        *fifo = *(*p)++;
        left--;
    }
    return left;
}

#define INTERNAL_FIRST ((uint32_t)CFG_SOC_RKNANOD_MSHC_INTERNAL_FIRST)
#define INTERNAL_END   ((uint32_t)CFG_SOC_RKNANOD_MSHC_INTERNAL_END)
_Static_assert(INTERNAL_FIRST < INTERNAL_END && INTERNAL_FIRST >= 0x2000u, "never the start of the internal flash (the boot loader)");
/* storage.md § Writes; TRM ch10 "Single-Block or Multiple-Block Write" */
int mshc_write(unsigned id, uint32_t lba, int byte_addr, uint32_t n, const void *buf, uint32_t *r1)
{
    if (id > MSHC_EMMC || !n || n > MSHC_WRITE_MAX || !buf || ((uintptr_t)buf & 3u) ||
        (byte_addr && lba > 0xFFFFFFFFu / 512u - n))
        return MSHC_EPARAM;
    /* the internal flash: what RAM holds (the guard, the map, the card's addressing) can't move a write out of its area */
    if (id == MSHC_EMMC && ((byte_addr != 0) != CFG_SOC_RKNANOD_MSHC_INTERNAL_BYTE_ADDRESSED ||
                            lba - INTERNAL_FIRST >= INTERNAL_END - INTERNAL_FIRST || n > INTERNAL_END - lba)) {
        refused++;
        return MSHC_EREFUSED;
    }
    if (!wguard[id] || !wguard[id](wguard_ctx[id], lba, n)) {
        refused++;
        return MSHC_EREFUSED;
    }
    int multi = n > 1u;
    const uint32_t *p = (const uint32_t *)buf;
    uint32_t left = n * 128u;

    RG(id, R_CTRL) = RG(id, R_CTRL) | 2u;         /* FIFO reset */
    if (mshc_wait_clear(id, R_CTRL, 2u, 10))
        return MSHC_ETIMEOUT;
    if (mshc_wait_busy(id, WRITE_MS))            /* a previous write still programming */
        return MSHC_ETIMEOUT;
    RG(id, R_BLKSIZ) = 512u;
    RG(id, R_BYTCNT) = n * 512u;
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
    RG(id, R_CMDARG) = byte_addr ? lba * 512u : lba;
    left = mshc_fill(id, &p, left);               /* step 4: the FIFO filled before the command */
    mshc_write_store(id, C_START | C_HOLD | C_RESP | C_CRC | C_DATA | C_WRITE | C_WAITPRV | (multi ? 25u : 24u));

    if (mshc_wait_clear(id, R_CMD, C_START, 50)) {
        mshc_abort(id, 1);                       /* (here and below, with one block too: the card may have taken the */
        return MSHC_ETIMEOUT;                    /* command and only its answer got lost. It waits for data then, and */
    }                                            /* takes no other command until a CMD12) */
    k_time_t end = port_now() + 200u * MS;
    uint32_t st;
    while (!((st = RG(id, R_RINTSTS)) & (I_CD | I_RTO)))
        if (port_now() > end) {
            mshc_abort(id, 1);
            return MSHC_ETIMEOUT;
        }
    if ((st & (I_RTO | I_RCRC | I_RE))) {
        mshc_abort(id, 1);
        return (st & I_RTO) ? MSHC_ETIMEOUT : MSHC_ECRC;
    }
    if (r1)
        *r1 = RG(id, R_RESP0);

    k_time_t from = port_now();                  /* (the card may be busy between two blocks too; the last busy phase is */
    end = from + WRITE_MS * MS;                  /* waited for below) */
    for (;;) {
        st = RG(id, R_RINTSTS);
        if (st & I_WERR) {
            mshc_abort(id, multi);
            return MSHC_EDATA;
        }
        left = mshc_fill(id, &p, left);
        if (st & (I_TXDR | I_HTO))
            RG(id, R_RINTSTS) = st & (I_TXDR | I_HTO);
        if ((st & I_DTO) && !left)
            break;
        if (port_now() > end) {
            mshc_abort(id, multi);
            return MSHC_ETIMEOUT;
        }
        write_wait_step(from);                   /* (the host holds the card clock while the FIFO is empty) */
    }
    if (multi)
        mshc_stop(id);                           /* CMD12 (R1b), then the busy phase */
    if (mshc_wait_busy(id, WRITE_MS))
        return MSHC_ETIMEOUT;
    RG(id, R_RINTSTS) = 0xFFFFFFFFu;
    written += n;
    return MSHC_OK;
}
#endif
