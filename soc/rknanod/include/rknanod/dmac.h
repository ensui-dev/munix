/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* DMAC1 / DMAC2 (DesignWare AHB DMAC layout). Source: RKNanoD TRM V1.0 ch8.3. */
#ifndef MUNIX_RKNANOD_DMAC_H
#define MUNIX_RKNANOD_DMAC_H

#include "armv7m.h"
#include "rknanod/memmap.h"

/* per-channel block, stride 0x58 */
#define DMAC_CH(x)          (0x58u * (x))
#define DMAC_SAR            0x00u
#define DMAC_DAR            0x08u
#define DMAC_LLP            0x10u /* 31:2 next LLI address, 1:0 LMS (0 master 1, 1 master 2) */
#define DMAC_CTL_LO         0x18u
#define DMAC_CTL_HI         0x1Cu
#define DMAC_CFG_LO         0x40u
#define DMAC_CFG_HI         0x44u

/* interrupt groups: bits 7:0 one per channel; mask registers have write
 * enables in bits 15:8 (mask bit 1 = interrupt enabled) */
#define DMAC_RAW_TFR        0x2C0u
#define DMAC_RAW_BLOCK      0x2C8u
#define DMAC_RAW_ERR        0x2E0u
#define DMAC_STATUS_TFR     0x2E8u
#define DMAC_STATUS_BLOCK   0x2F0u
#define DMAC_STATUS_ERR     0x308u
#define DMAC_MASK_TFR       0x310u
#define DMAC_MASK_BLOCK     0x318u
#define DMAC_MASK_SRCTRAN   0x320u
#define DMAC_MASK_DSTTRAN   0x328u
#define DMAC_MASK_ERR       0x330u
#define DMAC_CLEAR_TFR      0x338u
#define DMAC_CLEAR_BLOCK    0x340u
#define DMAC_CLEAR_SRCTRAN  0x348u
#define DMAC_CLEAR_DSTTRAN  0x350u
#define DMAC_CLEAR_ERR      0x358u
#define DMAC_STATUS_INT     0x360u
#define DMAC_CFG_REG        0x398u /* bit 0 DMA_EN */
#define DMAC_CHEN_REG       0x3A0u /* 7:0 enable, 15:8 write enables */

/* CTL low word */
#define DMAC_CTL_INT_EN         (1u << 0)
#define DMAC_CTL_DST_WIDTH(w)   ((uint32_t)(w) << 1)  /* 0 8 bit, 1 16, 2 32 */
#define DMAC_CTL_SRC_WIDTH(w)   ((uint32_t)(w) << 4)
#define DMAC_CTL_DINC_FIXED     (2u << 7)
#define DMAC_CTL_SINC_FIXED     (2u << 9)
#define DMAC_CTL_DST_MSIZE(m)   ((uint32_t)(m) << 11) /* 0 1, 1 4, 2 8, 3 16 items */
#define DMAC_CTL_SRC_MSIZE(m)   ((uint32_t)(m) << 14)
#define DMAC_CTL_SCATTER        (1u << 18)            /* destination scatter */
#define DMAC_CTL_TT_PER_FC      (1u << 22)            /* the peripheral ends a block, not BLOCK_TS */
#define DMAC_CTL_TT_M2P         (1u << 20)            /* memory to peripheral, DMAC flow control */
#define DMAC_CTL_TT_M2M         (0u << 20)
#define DMAC_CTL_TT_P2M         (2u << 20)            /* peripheral to memory, DMAC flow control */
#define DMAC_CTL_DMS(m)         ((uint32_t)(m) << 23) /* 0 master 1, 1 master 2 */
#define DMAC_CTL_SMS(m)         ((uint32_t)(m) << 25)
#define DMAC_CTL_LLP_DST_EN     (1u << 27)
#define DMAC_CTL_LLP_SRC_EN     (1u << 28)
/* CTL high word */
#define DMAC_CTL_HI_BLOCK_TS(n) ((uint32_t)(n) & 0xFFFu)
#define DMAC_CTL_HI_DONE        (1u << 12)

/* CFG low word */
#define DMAC_CFG_CH_PRIOR(p)    ((uint32_t)(p) << 5) /* 7 highest, 0 lowest; reset value = the channel number */
#define DMAC_CFG_CH_SUSP        (1u << 8)
#define DMAC_CFG_FIFO_EMPTY     (1u << 9)
#define DMAC_CFG_HS_SEL_DST     (1u << 10) /* 1 = software handshake */
#define DMAC_CFG_HS_SEL_SRC     (1u << 11)
#define DMAC_CFG_RELOAD_DST     (1u << 31)
/* CFG high word */
#define DMAC_CFG_HI_FCMODE      (1u << 0)
#define DMAC_CFG_HI_FIFO_MODE   (1u << 1)
#define DMAC_CFG_HI_PROTCTL(p)  ((uint32_t)(p) << 2)
#define DMAC_CFG_HI_SRC_PER(r)  ((uint32_t)(r) << 7)
#define DMAC_CFG_HI_DEST_PER(r) ((uint32_t)(r) << 11)

#define DMAC_REG(base, off)     REG32((base) + (off))

#endif
