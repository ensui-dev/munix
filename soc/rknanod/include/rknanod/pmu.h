/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* PMU. Source: RKNanoD TRM V1.0 ch5.4. */
#ifndef MUNIX_RKNANOD_PMU_H
#define MUNIX_RKNANOD_PMU_H

#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"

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

/* Reboot with a loader marker (0 = leave REG3 as it is: the loader then boots the slot it marked). The specs' reboot
 * sequence (platform.md § 4): SysTick stopped, every NVIC line disabled and un-pended; then the clock tree, the clock
 * gates, the soft resets and the USB PHY's GRF controls go back to their TRM reset values, because a reset request
 * restarts the core but not the CRU or the GRF: whoever boots next (the boot loader, our own image) must find the
 * chip as after power-on. M13a R2 [AP30, 2026-12-22]: after rk_usbd_stop() (USB held in reset, clocks gated, the PHY
 * suspended under GRF control) a 0x18AF reboot left the loader invisible on USB. Pin muxes and pulls are left as they
 * are (their reset values are not in our notes; the loader sets the pins it uses).
 * Peripheral shutdown (backlight, USB, DMA, core B's work, a radio module: board_radio_off()) belongs to the caller, which knows what it started. The
 * loader serves USB while VBUS is present and stops for good once the cable is pulled [AP30 docs/loader.md]: no
 * re-plug. The panel keeps its last picture unless the backlight is off. */
static inline void rk_reboot_spin(unsigned n)
{
    for (volatile unsigned i = 0; i < n; i++)
        ;
}

static inline __attribute__((noreturn)) void rk_reboot(uint32_t marker)
{
    cpu_irq_disable();
    REG32(SYST_CSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    /* the system clock back to the 24 MHz crystal (the audio clock's choice, bit 5, stays), core divider 1, APB / 2;
     * no extra SRAM response cycles (TRM ch3.6, ch3.10, ch4 GRF_INTER_CON0) */
    CRU_REG(CRU_MODE_CON) = RK_MASKED(0x3F01u, 0u);
    cpu_dsb();
    rk_reboot_spin(100u);
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0x0007u, 0u);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, 1u << 8);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0xF140u, 0u);         /* (bit 8, noc_remap: the boot ROM at 0) */
    /* the USB PHY under its own control, not suspended from the GRF (reset values: UOC_CON1 / 2 = 0, USBPHY_CON6 bit 2
     * set; TRM ch4) */
    GRF_REG(GRF_UOC_CON(1)) = RK_MASKED(0xFFFFu, 0u);
    GRF_REG(GRF_UOC_CON(2)) = RK_MASKED(0xFFFFu, 0u);
    GRF_REG(GRF_USBPHY_CON(6)) = RK_MASKED(0xFFFFu, 1u << 2);
    /* every clock on, then every soft reset released except core B's (reset value 1, TRM ch3.7) */
    for (unsigned n = 0; n < 10u; n++)
        CRU_REG(CRU_CLKGATE_CON(n)) = RK_MASKED(0xFFFFu, 0u);
    cpu_dsb();
    rk_reboot_spin(100u);
    for (unsigned n = 0; n < 4u; n++)
        CRU_REG(CRU_SOFTRST_CON(n)) = RK_MASKED(0xFFFFu, n == 3u ? 1u << 2 : 0u);
    cpu_dsb();
    rk_reboot_spin(1000u);                         /* ~0.2 ms at 24 MHz: the PHY's clock settles */
    REG32(SCB_VTOR) = 0;
    if (marker)
        PMU_REG(PMU_SYS_REG(3)) = 0xFFFF0000u | (marker & 0xFFFFu);
    cpu_dsb();
    cpu_system_reset();
}

#endif
