/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* GRF: pin mux, pulls, SoC status. Source: RKNanoD TRM V1.0 ch4. */
#ifndef MUNIX_RKNANOD_GRF_H
#define MUNIX_RKNANOD_GRF_H

#include "armv7m.h"
#include "rknanod/memmap.h"

/* port: 0..3 = A..D. IOMUX: 2 bits per pin, mask 31:16. PULL: 1 bit per pin,
 * 0 = pull enabled (direction fixed by the pad), mask 23:16. */
#define GRF_IOMUX(bank, port) (0x20u * (bank) + 4u * (port))
#define GRF_PULL(bank, port)  (0x20u * (bank) + 0x10u + 4u * (port))
#define GRF_PVTM_CON0       0x60u
#define GRF_USBPHY_CON(n)   (0x80u + 4u * (n))
#define GRF_UOC_CON(n)      (0xB0u + 4u * (n))
#define   GRF_UOC2_ID_SENSE  (1u << 3) /* utmi_idpullup: the cable's ID line is read. The TRM says 0 after reset, the chip has 1 (T40) */
#define GRF_IOMUX_CON       0xBCu
#define GRF_INTER_CON0      0xC4u /* bit 0 force_jtag, bit 8 noc_remap: never written by T0 */
#define GRF_VREF_CON        0xCCu
#define GRF_SOC_STATUS0     0xE0u
#define GRF_SOC_STATUS1     0xE4u
#define GRF_SOC_USB_STATUS  0xE8u /* bit 1 = B-session valid ("VBUS") */
#define GRF_PRJ_ID          0xF8u
#define GRF_CPU_ID          0xFCu

#define GRF_REG(off)        REG32(RK_GRF_BASE + (off))

#endif
