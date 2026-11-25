/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* PMU. Source: RKNanoD TRM V1.0 ch5.4. */
#ifndef MUNIX_RKNANOD_PMU_H
#define MUNIX_RKNANOD_PMU_H

#include "armv7m.h"
#include "rknanod/memmap.h"

#define PMU_WAKEUP_CFG0     0x00u
#define PMU_WAKEUP_CFG1     0x04u
#define PMU_WAKEUP_CFG2     0x08u
#define PMU_PWRDN_CON       0x0Cu
#define PMU_PWRDN_ST        0x10u
#define PMU_PWRMODE_CON     0x14u
#define PMU_OSC_CNT         0x1Cu
#define PMU_CORE_PWRDWN_CNT 0x20u
#define PMU_CORE_PWRUP_CNT  0x24u
#define PMU_SOFT_CON        0x28u
#define PMU_PLLLOCK_CNT     0x2Cu
#define PMU_INT_CON         0x30u
#define PMU_INT_ST          0x34u
#define PMU_GPIO_POS_INT_ST 0x38u
#define PMU_GPIO_NEG_INT_ST 0x3Cu
#define PMU_SYS_REG(n)      (0x40u + 4u * (n)) /* REG3 = loader boot marker */

/* Boot marker values (low half of PMU_SYS_REG3), MUNIX specs platform.md */
#define PMU_MARK_FW1        0x18DFu
#define PMU_MARK_FW2        0x18CFu
#define PMU_MARK_LOADER_REQ 0x18AFu

#define PMU_REG(off)        REG32(RK_PMU_BASE + (off))

#endif
