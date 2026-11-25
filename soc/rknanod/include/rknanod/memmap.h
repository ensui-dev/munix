/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD address map, as seen by the system core (core A) with noc_remap = 0.
 * Source: RKNanoD TRM V1.0 ch2.1 fig 2-1, ch12.1; loader footprint from the
 * MUNIX specs (memory_map.md, "What the IDB loader occupies").
 */
#ifndef MUNIX_RKNANOD_MEMMAP_H
#define MUNIX_RKNANOD_MEMMAP_H

/* RAM */
#define RK_BOOTROM_BASE     0x00000000u /* 16 KiB */
#define RK_BOOTROM_SIZE     0x00004000u
#define RK_HIGHRAM0_BASE    0x01000000u /* 128 KiB, PD_HIGH */
#define RK_HIGHRAM1_BASE    0x01020000u /* 256 KiB, PD_HIGH */
#define RK_SYSRAM0_BASE     0x03000000u /* 320 KiB, 10 x 32 KiB blocks */
#define RK_SYSRAM0_SIZE     0x00050000u
#define RK_SYSRAM1_BASE     0x03050000u /* 256 KiB */
#define RK_SYSRAM1_SIZE     0x00040000u
#define RK_PMUSRAM_BASE     0x03090000u /* 64 KiB, always-on domain */
#define RK_PMUSRAM_SIZE     0x00010000u
#define RK_RAM_END          0x030A0000u

/* Owned by the IDB boot loader while it loads an image: never load here. */
#define RK_LOADER_CODE_BASE 0x0304A000u
#define RK_LOADER_CODE_END  0x03050000u
#define RK_LOADER_DATA_BASE 0x03088000u
#define RK_LOADER_DATA_END  0x03090000u
/* Three words the loader saved from 0x03050000 (left there by the boot ROM). */
#define RK_LOADER_ROMWORDS  0x03088000u

/* Image layout fixed by the loader */
#define RK_IMAGE_VECTORS    0x03004000u /* start of section 0 data */
#define RK_IMAGE_CODE       0x03050000u /* section 0 code, stage3 base */

/* APB peripherals, PD_LOGIC */
#define RK_I2S0_BASE        0x40020000u
#define RK_I2S1_BASE        0x40030000u
#define RK_I2C0_BASE        0x40040000u
#define RK_I2C1_BASE        0x40050000u
#define RK_I2C2_BASE        0x40060000u
#define RK_SPI0_BASE        0x40070000u
#define RK_SPI1_BASE        0x40080000u
#define RK_ACODEC_BASE      0x40090000u
#define RK_UART0_BASE       0x400A0000u
#define RK_UART1_BASE       0x400B0000u
#define RK_UART2_BASE       0x400C0000u
#define RK_SARADC_BASE      0x400D0000u
#define RK_TIMER_BASE       0x400E0000u
#define RK_PWM0_BASE        0x400F0000u
#define RK_PWM1_BASE        0x40100000u
#define RK_MAILBOX_BASE     0x40110000u
#define RK_WDT_BASE         0x40120000u
#define RK_UART3_BASE       0x40130000u
#define RK_UART4_BASE       0x40140000u
#define RK_UART5_BASE       0x40150000u
#define RK_GPIO0_BASE       0x40160000u
#define RK_GPIO1_BASE       0x40170000u
#define RK_CRU_BASE         0x40180000u
/* PD_PMU (always on) */
#define RK_GRF_BASE         0x50010000u
#define RK_PMU_BASE         0x50020000u
#define RK_GPIO2_BASE       0x50030000u
/* AHB peripherals (storage bases deliberately not listed here: images that
 * must not touch storage are checked for those literals by mkimage) */
#define RK_DMAC1_BASE       0x60000000u
#define RK_VOP_BASE         0x60070000u

/* Peripheral bit-band window (Cortex-M3): alias = 0x42000000 + off*32 + bit*4 */
#define RK_PERIPH_BB_BASE   0x40000000u
#define RK_PERIPH_BB_ALIAS  0x42000000u
#define RK_BITBAND(addr, bit) \
    (RK_PERIPH_BB_ALIAS + (((addr) - RK_PERIPH_BB_BASE) << 5) + ((bit) << 2))

#define RK_IRQ_LINES        41u

#endif
