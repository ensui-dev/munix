/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * DMAC1 driver. Registers and programming model: RKNanoD TRM V1.0 ch8.3
 * (DesignWare AHB DMAC layout); stock transfer settings for the display:
 * MUNIX specs display_input.md § DMAC1 (memory on AHB master 2, peripheral on
 * master 1, source software handshake, destination hardware handshake, FIFO
 * mode and flow-control mode set; LLIs on master 1). The last LLI ends the
 * chain with LLP = 0 and its LLP enables cleared, as the TRM asks (the stock
 * driver leaves them set and relies on LLP = 0, which the TRM also accepts).
 * Each channel keeps its reset priority, the channel number (CFG CH_PRIOR, 7
 * highest): I2S on channel 5 outranks card reads on 1 and the display on 0.
 * Writing 0 (all equal) let a 4 KiB memory copy on channel 2 starve a 192 kHz
 * stream for one underrun (M3b R1, design review C7).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/memmap.h"
#include "munix/port.h"
#include "munix/rk_dmac.h"

#define B           RK_DMAC1_BASE
#define CH(c, off)  DMAC_REG(B, DMAC_CH(c) + (off))
#define MEM_MASTER  1u                          /* AHB master 2: memory side of a transfer */
#define PER_MASTER  0u                          /* AHB master 1: peripheral side */
#define LLI_MASTER  0u                          /* LLIs fetched through master 1, as stock (LMS 0) */

void rk_dmac1_init(void)
{
    cru_reset(RST_SFC, 1);                       /* no driver uses these two, and DMAC2 only once core B's driver lets it go: */
    cru_reset(RST_EBC, 1);                       /* until then none of them can write to memory */
    cru_reset(RST_DMA2, 1);
    cru_gate(CLK_HCLK_DMA, 0);
    cru_reset(RST_SYSDMA, 1);
    for (volatile int i = 0; i < 100; i++) {
    }
    cru_reset(RST_SYSDMA, 0);
    cpu_dsb();
    DMAC_REG(B, DMAC_CFG_REG) = 0;
    DMAC_REG(B, DMAC_CHEN_REG) = 0xFF00u;       /* all channels off */
    static const uint16_t masks[] = { DMAC_MASK_TFR, DMAC_MASK_BLOCK, DMAC_MASK_SRCTRAN,
                                      DMAC_MASK_DSTTRAN, DMAC_MASK_ERR };
    static const uint16_t clears[] = { DMAC_CLEAR_TFR, DMAC_CLEAR_BLOCK, DMAC_CLEAR_SRCTRAN,
                                       DMAC_CLEAR_DSTTRAN, DMAC_CLEAR_ERR };
    for (unsigned i = 0; i < sizeof masks / sizeof masks[0]; i++) {
        DMAC_REG(B, masks[i]) = 0xFF00u;        /* write-enable all, mask all */
        DMAC_REG(B, clears[i]) = 0xFFu;
    }
    DMAC_REG(B, DMAC_CFG_REG) = 1u;
    cpu_dsb();
}

int rk_dma_busy(unsigned ch)
{
    return (DMAC_REG(B, DMAC_CHEN_REG) >> ch) & 1u;
}

static __attribute__((noinline)) void prep(unsigned ch, uint32_t cfg_lo, uint32_t cfg_hi)
{
    DMAC_REG(B, DMAC_CLEAR_TFR) = 1u << ch;
    DMAC_REG(B, DMAC_CLEAR_BLOCK) = 1u << ch;
    DMAC_REG(B, DMAC_CLEAR_ERR) = 1u << ch;
    CH(ch, DMAC_CFG_LO) = DMAC_CFG_CH_PRIOR(ch) | cfg_lo;
    CH(ch, DMAC_CFG_HI) = DMAC_CFG_HI_FCMODE | DMAC_CFG_HI_FIFO_MODE | DMAC_CFG_HI_PROTCTL(1) | cfg_hi;
}

/* its first block comes from lli too */
static __attribute__((noinline)) void chain(unsigned ch, const struct rk_dma_lli *lli, uint32_t ctl)
{
    cpu_dsb();                                  /* LLIs in RAM before the DMAC fetches them */
    CH(ch, DMAC_LLP) = (uint32_t)(uintptr_t)lli | LLI_MASTER;
    CH(ch, DMAC_CTL_LO) = ctl | DMAC_CTL_LLP_SRC_EN | DMAC_CTL_LLP_DST_EN;
    CH(ch, DMAC_CTL_HI) = 0;
}

static __attribute__((noinline)) int go(unsigned ch)
{
    cpu_dsb();
    DMAC_REG(B, DMAC_CHEN_REG) = 0x101u << ch;
    cpu_dsb();
    return RK_DMA_OK;
}

/* one transfer: mem = the incrementing memory side, per = the fixed peripheral FIFO */
static int dma_start(unsigned ch, int to_mem, uintptr_t per, unsigned request, unsigned width,
                     unsigned msize, uintptr_t mem, uint32_t items, struct rk_dma_lli *lli, unsigned lli_max)
{
    if (ch >= RK_DMA_CHANNELS || !items || request > 15u || width > 2u || msize > 3u)
        return RK_DMA_EINVAL;
    if (rk_dma_busy(ch))
        return RK_DMA_EBUSY;
    uint32_t nblk = (items + RK_DMA_BLOCK_MAX - 1u) / RK_DMA_BLOCK_MAX;
    if (nblk > 1u && (!lli || nblk > lli_max))
        return RK_DMA_EINVAL;

    uint32_t ctl = DMAC_CTL_INT_EN | DMAC_CTL_DST_WIDTH(width) | DMAC_CTL_SRC_WIDTH(width) |
                   DMAC_CTL_DST_MSIZE(msize) | DMAC_CTL_SRC_MSIZE(msize);
    if (to_mem)
        ctl |= DMAC_CTL_SINC_FIXED | DMAC_CTL_TT_P2M | DMAC_CTL_SMS(PER_MASTER) | DMAC_CTL_DMS(MEM_MASTER);
    else
        ctl |= DMAC_CTL_DINC_FIXED | DMAC_CTL_TT_M2P | DMAC_CTL_DMS(PER_MASTER) | DMAC_CTL_SMS(MEM_MASTER);
    uint32_t bytes_per_item = 1u << width;

    /* memory side: software handshake; peripheral side: its hardware request line */
    prep(ch, to_mem ? DMAC_CFG_HS_SEL_DST : DMAC_CFG_HS_SEL_SRC, to_mem ? DMAC_CFG_HI_SRC_PER(request) : DMAC_CFG_HI_DEST_PER(request));

    if (nblk == 1u) {
        CH(ch, DMAC_SAR) = to_mem ? per : mem;
        CH(ch, DMAC_DAR) = to_mem ? mem : per;
        CH(ch, DMAC_LLP) = 0;
        CH(ch, DMAC_CTL_LO) = ctl;
        CH(ch, DMAC_CTL_HI) = DMAC_CTL_HI_BLOCK_TS(items);
    } else {
        for (uint32_t i = 0; i < nblk; i++) {
            uint32_t n = items > RK_DMA_BLOCK_MAX ? RK_DMA_BLOCK_MAX : items;
            int last = i + 1u == nblk;
            lli[i].sar = to_mem ? per : mem;
            lli[i].dar = to_mem ? mem : per;
            lli[i].llp = last ? 0u : ((uint32_t)(uintptr_t)&lli[i + 1u] | LLI_MASTER);
            lli[i].ctl_lo = ctl | (last ? 0u : DMAC_CTL_LLP_SRC_EN | DMAC_CTL_LLP_DST_EN);
            lli[i].ctl_hi = DMAC_CTL_HI_BLOCK_TS(n);
            mem += n * bytes_per_item;
            items -= n;
        }
        chain(ch, lli, ctl);
    }
    return go(ch);
}

/* Memory to memory, one block, both addresses incrementing (TT_FC 0: DMAC flow control, no handshake
   involved [TRM ch8.3]). The masters are the caller's choice, so a test can try each AHB master on each side. */
int rk_dma_m2m_start(unsigned ch, void *dst, const void *src, uint32_t items, unsigned width,
                     unsigned src_master, unsigned dst_master)
{
    if (ch >= RK_DMA_CHANNELS || !items || items > RK_DMA_BLOCK_MAX || width > 2u || src_master > 1u ||
        dst_master > 1u)
        return RK_DMA_EINVAL;
    if (rk_dma_busy(ch))
        return RK_DMA_EBUSY;
    uint32_t ctl = DMAC_CTL_INT_EN | DMAC_CTL_DST_WIDTH(width) | DMAC_CTL_SRC_WIDTH(width) |
                   DMAC_CTL_DST_MSIZE(1u) | DMAC_CTL_SRC_MSIZE(1u) | DMAC_CTL_TT_M2M |
                   DMAC_CTL_SMS(src_master) | DMAC_CTL_DMS(dst_master);
    prep(ch, DMAC_CFG_HS_SEL_SRC | DMAC_CFG_HS_SEL_DST, 0);
    CH(ch, DMAC_SAR) = (uint32_t)(uintptr_t)src;
    CH(ch, DMAC_DAR) = (uint32_t)(uintptr_t)dst;
    CH(ch, DMAC_LLP) = 0;
    CH(ch, DMAC_CTL_LO) = ctl;
    CH(ch, DMAC_CTL_HI) = DMAC_CTL_HI_BLOCK_TS(items);
    return go(ch);
}

int rk_dma_m2p_rows(unsigned ch, const struct rk_dma_m2p *p, const void *src, uint32_t row_items,
                    uint32_t stride_bytes, uint32_t rows, struct rk_dma_lli *lli, unsigned lli_max)
{
    if (ch >= RK_DMA_CHANNELS || !row_items || row_items > RK_DMA_BLOCK_MAX || !rows || rows > lli_max || !lli ||
        p->request > 15u || p->width > 2u || p->msize > 3u)
        return RK_DMA_EINVAL;
    if (rk_dma_busy(ch))
        return RK_DMA_EBUSY;
    uint32_t ctl = DMAC_CTL_INT_EN | DMAC_CTL_DST_WIDTH(p->width) | DMAC_CTL_SRC_WIDTH(p->width) |
                   DMAC_CTL_DST_MSIZE(p->msize) | DMAC_CTL_SRC_MSIZE(p->msize) | DMAC_CTL_DINC_FIXED |
                   DMAC_CTL_TT_M2P | DMAC_CTL_DMS(PER_MASTER) | DMAC_CTL_SMS(MEM_MASTER);
    prep(ch, DMAC_CFG_HS_SEL_SRC, DMAC_CFG_HI_DEST_PER(p->request));
    uintptr_t mem = (uintptr_t)src;
    for (uint32_t i = 0; i < rows; i++, mem += stride_bytes) {
        int last = i + 1u == rows;
        lli[i].sar = (uint32_t)mem;
        lli[i].dar = (uint32_t)p->dst;
        lli[i].llp = last ? 0u : ((uint32_t)(uintptr_t)&lli[i + 1u] | LLI_MASTER);
        lli[i].ctl_lo = ctl | (last ? 0u : DMAC_CTL_LLP_SRC_EN | DMAC_CTL_LLP_DST_EN);
        lli[i].ctl_hi = DMAC_CTL_HI_BLOCK_TS(row_items);
    }
    chain(ch, lli, ctl);
    return go(ch);
}

int rk_dma_m2p_start(unsigned ch, const struct rk_dma_m2p *p, const void *src, uint32_t items,
                     struct rk_dma_lli *lli, unsigned lli_max)
{
    return dma_start(ch, 0, p->dst, p->request, p->width, p->msize, (uintptr_t)src, items, lli, lli_max);
}

int rk_dma_p2m_start(unsigned ch, const struct rk_dma_p2m *p, void *dst, uint32_t items,
                     struct rk_dma_lli *lli, unsigned lli_max)
{
    return dma_start(ch, 1, p->src, p->request, p->width, p->msize, (uintptr_t)dst, items, lli, lli_max);
}

int rk_dma_m2p_ring(unsigned ch, const struct rk_dma_m2p *p, const void *buf, uint32_t items,
                    struct rk_dma_lli *lli, unsigned nblk)
{
    if (ch >= RK_DMA_CHANNELS || !lli || !nblk || !items || items % nblk || items / nblk > RK_DMA_BLOCK_MAX ||
        p->request > 15u || p->width > 2u || p->msize > 3u)
        return RK_DMA_EINVAL;
    if (rk_dma_busy(ch))
        return RK_DMA_EBUSY;
    uint32_t n = items / nblk, step = n << p->width;
    uint32_t ctl = DMAC_CTL_INT_EN | DMAC_CTL_DST_WIDTH(p->width) | DMAC_CTL_SRC_WIDTH(p->width) |
                   DMAC_CTL_DST_MSIZE(p->msize) | DMAC_CTL_SRC_MSIZE(p->msize) | DMAC_CTL_DINC_FIXED |
                   DMAC_CTL_TT_M2P | DMAC_CTL_LLP_SRC_EN | DMAC_CTL_LLP_DST_EN |
                   (p->swap_masters ? DMAC_CTL_DMS(MEM_MASTER) | DMAC_CTL_SMS(PER_MASTER)
                                    : DMAC_CTL_DMS(PER_MASTER) | DMAC_CTL_SMS(MEM_MASTER));
    uintptr_t mem = (uintptr_t)buf;
    for (unsigned i = 0; i < nblk; i++) {
        lli[i].sar = (uint32_t)(mem + i * step);
        lli[i].dar = (uint32_t)p->dst;
        lli[i].llp = (uint32_t)(uintptr_t)&lli[(i + 1u) % nblk] | LLI_MASTER;
        lli[i].ctl_lo = ctl;
        lli[i].ctl_hi = DMAC_CTL_HI_BLOCK_TS(n);
    }
    prep(ch, DMAC_CFG_HS_SEL_SRC, DMAC_CFG_HI_DEST_PER(p->request));
    chain(ch, lli, ctl);
    return go(ch);
}

int rk_dma_block_take(unsigned ch)
{
    if (!(DMAC_REG(B, DMAC_RAW_BLOCK) & (1u << ch)))
        return 0;
    DMAC_REG(B, DMAC_CLEAR_BLOCK) = 1u << ch;
    return 1;
}

uint32_t rk_dma_src_now(unsigned ch)
{
    return CH(ch, DMAC_SAR);
}

/* Suspend (on = 1) or resume a running channel [TRM ch8.3 CFG.CH_SUSP]: the channel keeps its addresses, so a
   self-looping ring resumes exactly where it stopped. */
void rk_dma_pause(unsigned ch, int on)
{
    if (ch >= RK_DMA_CHANNELS)
        return;
    if (on)
        CH(ch, DMAC_CFG_LO) |= DMAC_CFG_CH_SUSP;
    else
        CH(ch, DMAC_CFG_LO) &= ~DMAC_CFG_CH_SUSP;
    cpu_dsb();
}

void rk_dma_abort(unsigned ch)
{
    if (!rk_dma_busy(ch))
        return;
    CH(ch, DMAC_CFG_LO) |= DMAC_CFG_CH_SUSP;
    k_time_t t0 = port_now();
    while (!(CH(ch, DMAC_CFG_LO) & DMAC_CFG_FIFO_EMPTY) && port_now() - t0 < 24000u) {
    }
    DMAC_REG(B, DMAC_CHEN_REG) = 0x100u << ch;
    t0 = port_now();
    while (rk_dma_busy(ch) && port_now() - t0 < 24000u) {
    }
    if (!rk_dma_busy(ch))                        /* else it would go on, into memory that may be someone else's by now (M-122) */
        CH(ch, DMAC_CFG_LO) &= ~DMAC_CFG_CH_SUSP;
}

/* what a block that starts at `at` may write, its length in items of the wider side. What no driver here uses counts as
   everywhere: DINC down, scatter (jumps between its items), a length the peripheral decides */
static __attribute__((noinline)) int block_hits(uint32_t at, uint32_t ctl_lo, uint32_t items, uintptr_t lo, uintptr_t hi)
{
    uint32_t dinc = ctl_lo >> 7 & 3u, n = (dinc & 2u ? 1u : items) << ((ctl_lo >> 1 | ctl_lo >> 4) & 3u);
    return dinc == 1u || (ctl_lo & (DMAC_CTL_SCATTER | DMAC_CTL_TT_PER_FC)) || (at < hi && at + n > lo);
}

int rk_dma_writes(uintptr_t lo, uintptr_t hi)
{
    if (!cru_in_reset(RST_DMA2) || !cru_in_reset(RST_SFC) || !cru_in_reset(RST_EBC)) return 1;   /* it may run, and isn't asked */
    for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++) {
        if (!rk_dma_busy(ch)) continue;
        uint32_t ctl = CH(ch, DMAC_CTL_LO), next = CH(ch, DMAC_LLP) & ~3u, first = next;
        if (CH(ch, DMAC_CFG_LO) & DMAC_CFG_RELOAD_DST) return 1;                       /* it goes back to where it began */
        if (block_hits(CH(ch, DMAC_DAR), ctl, RK_DMA_BLOCK_MAX, lo, hi)) return 1;     /* (how much is left of it isn't asked) */
        for (unsigned n = 0; next && n < 256u; n++) {
            if (next < RK_SYSRAM0_BASE || next > RK_PMUSRAM_BASE + RK_PMUSRAM_SIZE - sizeof(struct rk_dma_lli)) return 1;
            if ((next < hi && next + sizeof(struct rk_dma_lli) > lo) || n == 255u) return 1;   /* it could be rewritten; too long to follow */
            const struct rk_dma_lli *l = (const struct rk_dma_lli *)(uintptr_t)next;
            if (block_hits(l->dar, l->ctl_lo, l->ctl_hi & 0xFFFu, lo, hi)) return 1;
            next = l->llp & ~3u;
            if (next == first) break;            /* a ring: once round */
        }
    }
    return 0;
}

int rk_dma_wait_poll(unsigned ch, uint32_t timeout)
{
    k_time_t t0 = port_now();
    while (rk_dma_busy(ch)) {
        if (DMAC_REG(B, DMAC_RAW_ERR) & (1u << ch)) {
            rk_dma_abort(ch);
            DMAC_REG(B, DMAC_CLEAR_ERR) = 1u << ch;
            return RK_DMA_EERROR;
        }
        if (port_now() - t0 > timeout) {
            rk_dma_abort(ch);
            return RK_DMA_ETIMEOUT;
        }
    }
    int err = (DMAC_REG(B, DMAC_RAW_ERR) >> ch) & 1u;
    DMAC_REG(B, DMAC_CLEAR_TFR) = 1u << ch;
    DMAC_REG(B, DMAC_CLEAR_BLOCK) = 1u << ch;
    DMAC_REG(B, DMAC_CLEAR_ERR) = 1u << ch;
    return err ? RK_DMA_EERROR : RK_DMA_OK;
}

void rk_dma_irq(unsigned ch, int on)
{
    uint32_t v = (0x100u << ch) | (on ? 1u << ch : 0u);
    DMAC_REG(B, DMAC_MASK_TFR) = v;
    DMAC_REG(B, DMAC_MASK_ERR) = v;
    cpu_dsb();
}

uint32_t rk_dma_take(void)
{
    uint32_t tfr = DMAC_REG(B, DMAC_STATUS_TFR) & 0xFFu;
    uint32_t err = DMAC_REG(B, DMAC_STATUS_ERR) & 0xFFu;
    DMAC_REG(B, DMAC_CLEAR_TFR) = tfr;
    DMAC_REG(B, DMAC_CLEAR_BLOCK) = tfr;
    DMAC_REG(B, DMAC_CLEAR_ERR) = err;
    cpu_dsb();
    return tfr | (err << 8);
}

/* ---- completion hooks (IRQ 6, design review D8) ------------------------------- */
#define PRIO_DMA 0xA0u                          /* kernel-aware band, below the timer (as USB) */

static rk_dma_done_fn done_fn[RK_DMA_CHANNELS];      /* (no context argument: the channel says enough, and the
                                                         player's data region is nearly full) */

void rk_dma_on_done(unsigned ch, rk_dma_done_fn fn)
{
    if (ch >= RK_DMA_CHANNELS)
        return;
    uint32_t c = port_crit_enter();
    done_fn[ch] = fn;
    rk_dma_irq(ch, fn != 0);
    if (fn) {
        REG8(NVIC_IPR_BYTE(RK_DMA_IRQ)) = PRIO_DMA;
        REG32(NVIC_ISER(0)) = 1u << RK_DMA_IRQ;
    }
    port_crit_exit(c);
}

static rk_dma_block_fn block_fn[RK_DMA_CHANNELS];

void rk_dma_on_block(unsigned ch, rk_dma_block_fn fn)
{
    if (ch >= RK_DMA_CHANNELS)
        return;
    uint32_t c = port_crit_enter();
    block_fn[ch] = fn;
    DMAC_REG(B, DMAC_CLEAR_BLOCK) = 1u << ch;   /* only blocks from now on */
    DMAC_REG(B, DMAC_MASK_BLOCK) = (0x100u << ch) | (fn ? 1u << ch : 0u);
    if (fn) {
        REG8(NVIC_IPR_BYTE(RK_DMA_IRQ)) = PRIO_DMA;
        REG32(NVIC_ISER(0)) = 1u << RK_DMA_IRQ;
    }
    cpu_dsb();
    port_crit_exit(c);
}

void rk_irq6_handler(void)
{
    uint32_t blk = DMAC_REG(B, DMAC_STATUS_BLOCK) & 0xFFu;   /* (only channels with a block hook are unmasked) */
    if (blk) {
        DMAC_REG(B, DMAC_CLEAR_BLOCK) = blk;
        cpu_dsb();
        for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++)
            if (((blk >> ch) & 1u) && block_fn[ch])
                block_fn[ch](ch);
    }
    uint32_t s = rk_dma_take();
    for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++) {
        uint32_t done = (s >> ch) & 1u, err = (s >> (8u + ch)) & 1u;
        if ((done | err) && done_fn[ch])
            done_fn[ch](ch, (int)err);
    }
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
}
