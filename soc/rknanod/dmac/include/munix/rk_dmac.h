/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * DMAC1 driver: memory-to-peripheral and peripheral-to-memory transfers with linked-list chaining
 * (MUNIX specs platform.md § DMA controllers, display_input.md § DMAC1;
 * RKNanoD TRM V1.0 ch8).
 *
 * One transfer = items of `width` bytes from incrementing memory to a fixed
 * peripheral FIFO register, flow control by the DMAC, the peripheral's
 * hardware handshake on `request`. Transfers longer than one block
 * (RK_DMA_BLOCK_MAX items) are chained through caller-provided LLIs.
 * Completion: poll rk_dma_busy() / rk_dma_wait_poll(), or register a
 * completion hook with rk_dma_on_done(): the driver's IRQ 6 handler calls it
 * for its channel (design review D8).
 */
#ifndef MUNIX_RK_DMAC_H
#define MUNIX_RK_DMAC_H

#include <stdint.h>
#include "rknanod/dmac.h"

#define RK_DMA_CHANNELS   6u
#define RK_DMA_BLOCK_MAX  4080u          /* items per block: a whole number of 16-item bursts */
#define RK_DMA_IRQ        6u

#define RK_DMA_W8   0u
#define RK_DMA_W16  1u
#define RK_DMA_W32  2u

#define RK_DMA_OK        0
#define RK_DMA_EBUSY    (-1)
#define RK_DMA_EINVAL   (-2)
#define RK_DMA_ETIMEOUT (-3)
#define RK_DMA_EERROR   (-4)

/* Linked-list item as the DMAC reads it (no status write-back). */
struct rk_dma_lli {
    uint32_t sar, dar, llp, ctl_lo, ctl_hi;
};

struct rk_dma_m2p {
    uintptr_t dst;        /* peripheral FIFO register */
    unsigned request;     /* handshake line 0..14 (14 = VOP) */
    unsigned width;       /* RK_DMA_W8/16/32 on both sides */
    unsigned msize;       /* burst code: 0 = 1, 1 = 4, 2 = 8, 3 = 16 items */
    unsigned swap_masters; /* 0: memory on AHB master 2, peripheral on master 1 (VOP, as stock);
                              1: memory on master 1, peripheral on master 2 (I2S1, as stock) */
};

struct rk_dma_p2m {
    uintptr_t src;        /* peripheral FIFO register */
    unsigned request;     /* handshake line 0..14 (12 = SDMMC, 13 = eMMC) */
    unsigned width;       /* RK_DMA_W8/16/32 on both sides */
    unsigned msize;       /* burst code: 0 = 1, 1 = 4, 2 = 8, 3 = 16 items */
};

/* Clock on, reset pulse, controller enabled, all channel interrupts masked. */
void rk_dmac1_init(void);

/* Start a transfer. `lli` must hold ceil(items / RK_DMA_BLOCK_MAX) entries
 * when items > RK_DMA_BLOCK_MAX (may be NULL otherwise) and stay untouched
 * until the transfer is done. */
int rk_dma_m2p_start(unsigned ch, const struct rk_dma_m2p *p, const void *src, uint32_t items,
                     struct rk_dma_lli *lli, unsigned lli_max);

/* Memory-to-peripheral gather: rows blocks of row_items items, each starting stride_bytes after the last (a rectangle
   of a frame buffer to the VOP), one LLI per row (rows <= lli_max, row_items <= RK_DMA_BLOCK_MAX). */
int rk_dma_m2p_rows(unsigned ch, const struct rk_dma_m2p *p, const void *src, uint32_t row_items,
                    uint32_t stride_bytes, uint32_t rows, struct rk_dma_lli *lli, unsigned lli_max);
/* Peripheral-to-memory, same rules as rk_dma_m2p_start (destination increments). */
int rk_dma_p2m_start(unsigned ch, const struct rk_dma_p2m *p, void *dst, uint32_t items,
                     struct rk_dma_lli *lli, unsigned lli_max);
/* Memory to memory, one block (items <= RK_DMA_BLOCK_MAX), both sides incrementing. src_master / dst_master:
 * 0 = AHB master 1, 1 = AHB master 2. Completion: rk_dma_wait_poll(). Used by the DMA reach test (DC-5).
   Between two RAMs use two different masters: 2 bus cycles a word instead of 3 (M3b on the device: 4 KiB SYSRAM0 to
   PMU-SRAM in 47-49 us, 63-67 with one master for both). Within one RAM it is 3 either way. */
int rk_dma_m2m_start(unsigned ch, void *dst, const void *src, uint32_t items, unsigned width,
                     unsigned src_master, unsigned dst_master);

/* Memory-to-peripheral ring: `items` split into `nblk` equal blocks (items / nblk <= RK_DMA_BLOCK_MAX, divisible),
 * one LLI per block, the last LLI pointing back to the first, so the channel loops over the buffer until
 * rk_dma_abort(). Every finished block sets the channel's raw block bit (rk_dma_block_take). `lli` must hold
 * nblk entries and stay untouched while the ring runs. */
int rk_dma_m2p_ring(unsigned ch, const struct rk_dma_m2p *p, const void *buf, uint32_t items,
                    struct rk_dma_lli *lli, unsigned nblk);
/* 1 if the channel finished a block since the last call (raw block status, cleared) */
int rk_dma_block_take(unsigned ch);
/* current source address of a running channel (where the DMAC reads now) */
uint32_t rk_dma_src_now(unsigned ch);

int rk_dma_busy(unsigned ch);
/* 1 if a channel that is on, running or held, writes into lo..hi-1 now or with a later block of its chain */
int rk_dma_writes(uintptr_t lo, uintptr_t hi);
/* Busy-wait until done: RK_DMA_OK, RK_DMA_ETIMEOUT (channel aborted) or
 * RK_DMA_EERROR. Timeout in TIMER ch1 ticks. */
int rk_dma_wait_poll(unsigned ch, uint32_t timeout);
/* Transfer-complete and error interrupts of one channel on / off. */
void rk_dma_irq(unsigned ch, int on);
/* Completed channels in bits 7:0, errored channels in bits 15:8 (only
 * channels with their interrupt on); both cleared. Used by the driver's
 * IRQ 6 handler. */
uint32_t rk_dma_take(void);
/* Completion hook of one channel, called from the IRQ 6 handler (interrupt
 * context, kernel-aware band: k_signal() only) once its transfer is complete
 * (err 0) or has failed (err 1). Turns the channel's interrupt on, and IRQ 6 at
 * the first hook; fn = 0 removes the hook and turns the channel's off. */
typedef void (*rk_dma_done_fn)(unsigned ch, int err);
void rk_dma_on_done(unsigned ch, rk_dma_done_fn fn);
/* Block hook of a ring channel (rk_dma_m2p_ring): called from the IRQ 6 handler once per finished block
 * (interrupt context, kernel-aware band: k_signal() and plain stores only), e.g. to publish how far an audio ring
 * has played without waiting for a task. Unmasks the channel's block interrupt, and IRQ 6 at the first hook; fn = 0
 * masks it again. While a hook is set the block bit is the handler's: rk_dma_block_take() sees nothing. */
typedef void (*rk_dma_block_fn)(unsigned ch);
void rk_dma_on_block(unsigned ch, rk_dma_block_fn fn);
/* Suspend (on = 1) or resume a running channel; it keeps its position (pause of an audio ring). */
void rk_dma_pause(unsigned ch, int on);
/* Stop a channel (suspend, wait for its FIFO to empty, disable). One that doesn't stop within 1 ms stays suspended and busy:
   nothing starts on it until another rk_dma_abort() has stopped it. */
void rk_dma_abort(unsigned ch);

#endif
