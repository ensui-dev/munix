/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* VOP driver. Registers: RKNanoD TRM V1.0 ch15.4; order and stock values:
 * MUNIX specs display_input.md § VOP, § Display bring-up. */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/port.h"
#include "munix/rk_vop.h"

/* VOP clock: hclk, 48 MHz under the loader's clock setup (measured in M4 R1:
 * each strobe-width step adds 20.8 ns per byte). */
#define VOP_CLK_MHZ   48u
/* Assumed FIFO depth in 32-bit words, rounded up from the ~44 us four-phase
 * drain seen at 2/8/2 (44 words). The drain bound uses it. */
#define VOP_FIFO_WORDS 64u

static uint32_t s_cycles = 12u;                  /* csrw + rwpw + rwcs, bus clocks per byte */
static int s_mode = -1;

void rk_vop_init(void)
{
    /* GPIO0_B7 (CSN), GPIO0_C0..C7 (D0..D7), GPIO0_D0/D1 (WRN, RS): function 1 */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0xC000u, 0x4000u);
    GRF_REG(GRF_IOMUX(0, 2)) = RK_MASKED(0xFFFFu, 0x5555u);
    GRF_REG(GRF_IOMUX(0, 3)) = RK_MASKED(0x000Fu, 0x0005u);
    cru_gate(CLK_HCLK_VOP, 0);
    cru_reset(RST_LCDC, 1);
    for (volatile int i = 0; i < 100; i++) {
    }
    cru_reset(RST_LCDC, 0);
    cpu_dsb();
    s_mode = -1;
    rk_vop_timing(2, 8, 2);                     /* conservative until measured (DI-4) */
    rk_vop_mode(RK_VOP_BYTE);
}

/* Measured on the AP30 (M4 runs R1-R5, 2026-11-25; munix docs/m4.md):
 *  - the STATUS busy bit never reads 1 during CPU writes; the FIFO keeps
 *    sending after the last store (up to ~44 us four-phase at 2/8/2; the
 *    STATUS line field 24:16 moves in four-phase mode only);
 *  - a CON write (mode change) while words are still queued corrupts what
 *    follows (lost windows, glyphs in the wrong window: R5), and so did a VOP
 *    read straight after a command (R3/R4);
 *  - in a split mode a CMD store sends more than one command cycle, so
 *    commands need byte mode (R6).
 * So rk_vop_mode() drains the FIFO before every real mode change; the drain
 * waits at least the time a full FIFO of the current mode's entries takes. */
static uint32_t drain_bound_ticks(void)
{
    /* worst case: a full FIFO of the current mode's entries, plus 10 us */
    uint32_t bytes = s_mode == RK_VOP_BYTE ? 1u : s_mode == RK_VOP_PIX16 ? 2u : 4u;
    return (VOP_FIFO_WORDS * bytes * s_cycles / VOP_CLK_MHZ + 10u) * 24u;
}

void rk_vop_timing(uint32_t csrw, uint32_t rwpw, uint32_t rwcs)
{
    rk_vop_drain(24000u);
    VOP_REG(VOP_MCU_TIMING) = VOP_TIMING(csrw, rwpw, rwcs);
    s_cycles = (csrw ? csrw : 1u) + (rwpw ? rwpw : 1u) + (rwcs ? rwcs : 1u);
}

static k_time_t s_since;                         /* rk_vop_fifo_since(): the last entry's time, or 0 */

void rk_vop_fifo_since(uint64_t t) { s_since = t; }

int rk_vop_drain(uint32_t timeout)
{
    k_time_t t0 = port_now(), same = t0;
    uint32_t bound = drain_bound_ticks();
    if (s_since && s_since <= t0) {
        k_time_t ago = t0 - s_since;            /* the bound counts from the last entry (D10) */
        bound = ago >= bound ? 0u : bound - (uint32_t)ago;
    }
    s_since = 0;
    uint32_t st = VOP_REG(VOP_MCU_STATUS);
    for (;;) {
        k_time_t now = port_now();
        uint32_t v = VOP_REG(VOP_MCU_STATUS);
        if (v != st) {
            st = v;
            same = now;
        } else if (now - same > 48u && now - t0 >= bound) {
            return 0;                           /* stable 2 us and past the bound */
        }
        if (now - t0 > timeout)
            return -1;
    }
}

static const uint32_t mode_con[] = {
    [RK_VOP_BYTE] = VOP_CON_WDATA_BYPASS,       /* stock 0x800 */
    [RK_VOP_PIX16] = VOP_CON_SPLIT(1),          /* stock 0x002 */
    [RK_VOP_PIX32] = VOP_CON_SPLIT(3),
    [RK_VOP_PIX32_HWS] = VOP_CON_SPLIT(3) | VOP_CON_HW_SWAP,
};

void rk_vop_mode_drained(enum rk_vop_mode m)
{
    VOP_REG(VOP_MCU_CON) = mode_con[m];
    s_mode = (int)m;
}

void rk_vop_mode(enum rk_vop_mode m)
{
    if ((int)m == s_mode)
        return;
    if (s_mode >= 0)
        rk_vop_drain(24000u);
    VOP_REG(VOP_MCU_CON) = mode_con[m];
    s_mode = (int)m;
}

void rk_vop_cmd(uint8_t c)
{
    VOP_REG(VOP_MCU_CMD) = c;
}
