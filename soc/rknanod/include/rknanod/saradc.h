/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* SAR-ADC, 10 bit, 8 channels. Source: RKNanoD TRM V1.0 ch17.
 * CTRL (TRM layout, confirmed by the specs, PW-5 resolved): bits 2:0 channel,
 * bit 3 power-up, bit 4 start (self-clearing), bit 5 IRQ enable, bit 6 status. */
#ifndef MUNIX_RKNANOD_SARADC_H
#define MUNIX_RKNANOD_SARADC_H

#define SARADC_DATA         0x00u
#define SARADC_STAS         0x04u /* bit 0 = conversion in progress */
#define SARADC_CTRL         0x08u
#define SARADC_CTRL_CH(n)   ((n) & 7u)
#define SARADC_CTRL_POWER   (1u << 3)
#define SARADC_CTRL_START   (1u << 4)
#define SARADC_CTRL_INT_EN  (1u << 5)
#define SARADC_CTRL_INT_ST  (1u << 6)

#endif
