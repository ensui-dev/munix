/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * CRU: clocks and resets. Source: RKNanoD TRM V1.0 ch3.7.
 * Every register except APLL_CON2 and the STCLK/GLB registers carries a
 * per-bit write mask in bits 31:16. Gates and resets are numbered
 * id = register index * 16 + bit (MUNIX specs, platform.md).
 */
#ifndef MUNIX_RKNANOD_CRU_H
#define MUNIX_RKNANOD_CRU_H

#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"

#define CRU_APLL_CON0       0x00u
#define CRU_APLL_CON1       0x04u
#define CRU_APLL_CON2       0x08u
#define CRU_MODE_CON        0x10u
#define CRU_CLKSEL_CON(n)   (0x14u + 4u * (n)) /* n = 0..12 */
#define CRU_FRACDIV_CON0    0x50u
#define CRU_FRACDIV_CON1    0x54u
#define CRU_CLKGATE_CON(n)  (0x80u + 4u * (n)) /* n = 0..9, 1 = clock off */
#define CRU_SOFTRST_CON(n)  (0xC0u + 4u * (n)) /* n = 0..3, 1 = in reset */
#define CRU_STCLK_CON0      0xE0u
#define CRU_STCLK_CON1      0xE4u
#define CRU_GLB_SRST_FST    0xF4u
#define CRU_GLB_CNT_TH      0xF8u

#define CRU_GLB_SRST_MAGIC  0xFDB9u

/* MODE_CON bit 5: clk_acodec_pll from the ACODEC PLL (1) or the 24 MHz oscillator (0) */
#define CRU_MODE_ACODEC_PLL (1u << 5)
/* CLKSEL3: I2S1 clock (TRM ch3.7) */
#define CRU_I2S1_PLL_ACODEC (1u << 15)    /* i2s1_pll_sel: ACODEC PLL */
#define CRU_I2S1_OUT_12M    (1u << 12)    /* i2s1_out_sel: 12 MHz on the CLK pin instead of clk_i2s1 */
#define CRU_I2S1_SRC(x)     ((uint32_t)(x) << 8) /* 0 PLL, 1 fractional divider, 2 12 MHz */
#define CRU_I2S1_DIV(n)     ((uint32_t)((n) - 1u) & 0x7Fu)
/* CLKSEL4: I2S0 clock, the same fields without the output select (TRM ch3.7) */
#define CRU_I2S0_PLL_ACODEC CRU_I2S1_PLL_ACODEC
#define CRU_I2S0_SRC(x)     CRU_I2S1_SRC(x)
#define CRU_I2S0_DIV(n)     CRU_I2S1_DIV(n)

#define CRU_REG(off)        REG32(RK_CRU_BASE + (off))
#define RK_MASKED(mask, val) (((uint32_t)(mask) << 16) | ((val) & (mask)))

/* Gate ids */
#define CLK_TIMER0          0x0Bu
#define CLK_TIMER1          0x0Cu
#define CLK_SARADC          0x0Au
#define CLK_UART1           0x1Du
#define CLK_PMU_RAM_IF      0x56u
#define CLK_PMU_RAM0        0x57u
#define CLK_PMU_RAM1        0x58u
#define CLK_PCLK_GPIO2      0x54u
#define CLK_HCLK_BOOTROM    0x79u
#define CLK_PCLK_UART1      0x89u
#define CLK_PCLK_TIMER      0x8Eu
#define CLK_PCLK_WDT        0x8Fu
#define CLK_PCLK_PWM0       0x90u
#define CLK_PCLK_SARADC     0x93u
#define CLK_PCLK_GPIO0      0x94u
#define CLK_PCLK_GPIO1      0x95u
#define CLK_IRAM(n)         (0x70u + (n)) /* SYSRAM0 bank gates, n = 0..7 */
/* core B and PD_HIGH (specs dualcore.md § Core B control; TRM ch3.7) */
#define CLK_HCLK_CAL_CORE   0x02u /* core B bus clock */
#define CLK_HDRAM(n)        (0x30u + (n)) /* HIGHRAM1 bank gates, n = 0..7 */
#define CLK_HDRAM_IF        0x38u
#define CLK_HIRAM(n)        (0x40u + (n)) /* HIGHRAM0 bank gates, n = 0..3 */
#define CLK_HIRAM_IF        0x48u
#define CLK_HCLK_HIGH       0x49u
#define CLK_HIGH_MATRIX     0x4Au
#define CLK_HCLK_HIGH_DMA   0x4Bu /* DMAC2 */
#define CLK_HIFI            0x39u /* HIFIACC (the stock core-B modules ungate id 0x39; specs dualcore.md) */
#define CLK_ASYNC_BRG       0x4Cu
#define CLK_PCLK_MAILBOX    0x92u
#define CLK_HCLK_VOP        0x7Fu /* TRM hclk_lcdc (CLKGATE7 bit 15) */
#define CLK_HCLK_DMA        0x7Du /* DMAC1 (CLKGATE7 bit 13) */
#define CLK_SDMMC           0x18u /* clk_sdmmc (CLKGATE1 bit 8) */
#define CLK_EMMC            0x19u /* clk_emmc (CLKGATE1 bit 9) */
#define CLK_HCLK_SDMMC      0x6Bu /* hclk_sdmmc (CLKGATE6 bit 11) */
#define CLK_HCLK_EMMC       0x6Cu /* hclk_emmc (CLKGATE6 bit 12) */
#define CLK_PCLK_I2C(n)     (0x83u + (n)) /* pclk_i2c0..2 (CLKGATE8 bits 3..5) */
#define CLK_USBPHY          0x07u /* clk_usbphy (CLKGATE0 bit 7) */
#define CLK_HCLK_USBC       0x6Au /* hclk_usbc, the OTG controller (CLKGATE6 bit 10) */
/* audio (specs audio.md § I2S controller; TRM ch3.7) */
#define CLK_ACODEC          0x0Eu /* clk_acodec */
#define CLK_I2S1_SRC        0x10u
#define CLK_I2S1_OUT        0x12u
#define CLK_I2S1            0x13u
#define CLK_PCLK_I2S1       0x82u
#define CLK_I2S0_SRC        0x14u /* G1_4 */
#define CLK_I2S0            0x16u /* G1_6 */
#define CLK_PCLK_I2S0       0x81u
#define CLK_PCLK_ACODEC     0x96u

/* Reset ids */
#define RST_UART1           0x08u
#define RST_BOOTROM         0x0Au
#define RST_TIMER0          0x14u
#define RST_TIMER1          0x15u
#define RST_SARADC          0x16u
#define RST_PWM0            0x17u
#define RST_WDT             0x1Fu
#define RST_MAILBOX         0x1Eu
#define RST_LCDC            0x0Du /* VOP */
#define RST_SYSDMA          0x10u /* DMAC1 */
#define RST_SFC             0x19u /* TRM CRU_SOFTRST1 bit 9; a bus master, not used */
#define RST_EBC             0x1Du /* bit 13; a bus master, not used */
#define RST_I2C(n)          (0x1Au + (n)) /* i2c0..2 (SOFTRST1 bits 10..12) */
#define RST_I2S1            0x04u
#define RST_I2S0            0x03u
#define RST_SDMMC           0x11u /* TRM sdmmc; the stock driver releases it for both hosts (storage.md) */
#define RST_HIGH_MATRIX     0x20u
#define RST_HIGHRAM1        0x21u
#define RST_HIGHRAM0        0x22u
#define RST_HIFI            0x23u
#define RST_CAL_CORE        0x32u /* core B; asserted after power-on */
#define RST_ASYNC_BRG       0x36u
#define RST_DMA2            0x37u
#define RST_USBOTG          0x00u /* usb otg ctrl (SOFTRST0 bit 0) */
#define RST_USBPHY          0x01u
#define RST_USBGLB          0x02u
#define RST_GPIO0           0x28u
#define RST_GPIO1           0x29u

static inline void cru_gate(unsigned id, int off)
{
    uint32_t bit = 1u << (id & 15u);
    CRU_REG(CRU_CLKGATE_CON(id >> 4)) = (bit << 16) | (off ? bit : 0u);
}
static inline int cru_gated(unsigned id)
{
    return (CRU_REG(CRU_CLKGATE_CON(id >> 4)) >> (id & 15u)) & 1u;
}
static inline void cru_reset(unsigned id, int assert)
{
    uint32_t bit = 1u << (id & 15u);
    CRU_REG(CRU_SOFTRST_CON(id >> 4)) = (bit << 16) | (assert ? bit : 0u);
}
static inline int cru_in_reset(unsigned id)
{
    return (CRU_REG(CRU_SOFTRST_CON(id >> 4)) >> (id & 15u)) & 1u;
}

#endif
