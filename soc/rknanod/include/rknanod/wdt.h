/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Watchdog (DesignWare). Source: RKNanoD TRM V1.0 ch20. Counts pclk_logic.
 * Once enabled it cannot be stopped by software (only by a reset). */
#ifndef MUNIX_RKNANOD_WDT_H
#define MUNIX_RKNANOD_WDT_H

#define WDT_CR              0x00u /* 4:2 reset pulse 2^(n+1) pclk, 1 resp mode, 0 enable */
#define WDT_TORR            0x04u /* period 2^(16+n) pclk, applies at next restart */
#define WDT_CCVR            0x08u
#define WDT_CRR             0x0Cu
#define WDT_STAT            0x10u
#define WDT_EOI             0x14u
#define WDT_KICK            0x76u

#define WDT_CR_EN           (1u << 0)
#define WDT_CR_RMOD_IRQ     (1u << 1)
#define WDT_CR_PULSE(n)     ((n) << 2)

#endif
