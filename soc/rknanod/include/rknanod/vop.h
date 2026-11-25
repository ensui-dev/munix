/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* VOP (MCU-LCD controller, i8080 bus). Source: RKNanoD TRM V1.0 ch15.4. */
#ifndef MUNIX_RKNANOD_VOP_H
#define MUNIX_RKNANOD_VOP_H

#include "armv7m.h"
#include "rknanod/memmap.h"

#define VOP_MCU_CON         0x00u
#define VOP_MCU_VERSION     0x04u
#define VOP_MCU_TIMING      0x08u
#define VOP_MCU_LCD_SIZE    0x0Cu
#define VOP_MCU_FIFO_WM     0x10u
#define VOP_MCU_SRT         0x14u
#define VOP_MCU_INT_EN      0x18u
#define VOP_MCU_INT_CLEAR   0x1Cu
#define VOP_MCU_INT_STATUS  0x20u
#define VOP_MCU_STATUS      0x24u /* bit 0 = working */
#define VOP_MCU_CMD         0x28u
#define VOP_MCU_DATA        0x2Cu
#define VOP_MCU_START       0x30u

/* VOP_MCU_CON */
#define VOP_CON_WDATA_BYPASS (1u << 11)
#define VOP_CON_BYTE_SWAP    (1u << 5)
#define VOP_CON_HW_SWAP      (1u << 4)
#define VOP_CON_BITS16       (1u << 3)
#define VOP_CON_SPLIT(n)     ((uint32_t)(n) << 1) /* 0 none, 1 two, 2 three, 3 four phases */

/* VOP_MCU_TIMING fields, in "processor clock" cycles (0 acts as 1) */
#define VOP_TIMING(csrw, rwpw, rwcs) \
    ((((uint32_t)(csrw) & 0xFu) << 12) | (((uint32_t)(rwpw) & 0x3Fu) << 5) | ((uint32_t)(rwcs) & 0x1Fu))

#define VOP_REG(off)        REG32(RK_VOP_BASE + (off))

#endif
