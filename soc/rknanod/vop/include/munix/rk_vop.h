/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * VOP on the i8080 bus (specs display_input.md § VOP, Interfaces).
 *
 * Modes:  RK_VOP_BYTE      every DATA write = one bus byte (panel commands)
 *         RK_VOP_PIX16     two-phase split: a 16-bit write = one RGB565 pixel
 *         RK_VOP_PIX32     four-phase split: a 32-bit write = two pixels
 *         RK_VOP_PIX32_HWS four-phase with the half-word swap bit
 * The drawing path is plain stores, never a VOP read (see vop.c).
 * Which half of a 32-bit word goes out first in the four-phase modes is the
 * spec question DI-5; the M4 image answers it.
 */
#ifndef MUNIX_RK_VOP_H
#define MUNIX_RK_VOP_H

#include <stdint.h>
#include "rknanod/vop.h"

enum rk_vop_mode { RK_VOP_BYTE, RK_VOP_PIX16, RK_VOP_PIX32, RK_VOP_PIX32_HWS };

/* Pins to the LCD function, reset released, clock on, conservative timing,
 * byte mode. */
void rk_vop_init(void);
void rk_vop_timing(uint32_t csrw, uint32_t rwpw, uint32_t rwcs);
/* Wait until the FIFO has drained: STATUS stable for 2 us and at least the
 * time a full FIFO takes at the current timing. 0 = drained, -1 = timeout
 * (TIMER ch1 ticks). rk_vop_mode() and rk_vop_timing() call it themselves. */
int rk_vop_drain(uint32_t timeout);
/* No-op if already in mode m; otherwise drains first. */
void rk_vop_mode(enum rk_vop_mode m);
/* The same without the drain, for a caller that knows the FIFO is empty: a
 * drain (rk_vop_drain() or a mode change) has finished and nothing has been
 * written since, by the CPU or a DMA. Each drain waits a whole FIFO's time
 * (26 us at 1/1/1 in a 32-bit mode), so the display service saves one per
 * rectangle with it (design review D8). */
void rk_vop_mode_drained(enum rk_vop_mode m);
/* The FIFO's last entry went in at time t (TIMER ch1 ticks), e.g. a DMA's end as its interrupt saw it: the next
 * drain counts its bound from t rather than from its own start, so the time it took to wake the caller is not
 * waited again (design review D10). Only for the last write: any later write to the FIFO, by the CPU or a DMA, must
 * come after that drain, or after another call with its own time. */
void rk_vop_fifo_since(uint64_t t);
void rk_vop_cmd(uint8_t c);

static inline void rk_vop_data(uint32_t v) { VOP_REG(VOP_MCU_DATA) = v; }

#endif
