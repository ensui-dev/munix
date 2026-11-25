/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T0 probes (specs test_images.md § T0 steps 1-6; questions PL-1, PL-2, PL-8,
 * PL-10, MM-1, MM-3, MM-5, MM-6, MM-7, PW-4).
 *
 * probes_snapshot() runs before any register write of the image and only
 * reads. A block is read only if its bus clock is on (a read from a gated APB
 * block is not documented to be safe); otherwise it is reported as GATED.
 */
#include "t0.h"

#define G_NONE 0xFFu

struct reg_desc {
    const char *name;
    uint32_t addr;
    uint8_t gate;           /* clock gate id that must be open, or G_NONE */
};

#define CRU(n, off)  { "CRU_" n, RK_CRU_BASE + (off), G_NONE }
#define GRF(n, off)  { "GRF_" n, RK_GRF_BASE + (off), G_NONE }
#define PMU(n, off)  { "PMU_" n, RK_PMU_BASE + (off), G_NONE }

static const struct reg_desc regs[] = {
    /* CRU (TRM ch3.7): PLL, mode, selects, gates, resets, SysTick clocks */
    CRU("APLL_CON0", 0x00), CRU("APLL_CON1", 0x04), CRU("APLL_CON2", 0x08),
    CRU("MODE_CON", 0x10),
    CRU("CLKSEL0", 0x14), CRU("CLKSEL1", 0x18), CRU("CLKSEL2", 0x1C), CRU("CLKSEL3", 0x20),
    CRU("CLKSEL4", 0x24), CRU("CLKSEL5", 0x28), CRU("CLKSEL6", 0x2C), CRU("CLKSEL7", 0x30),
    CRU("CLKSEL8", 0x34), CRU("CLKSEL9", 0x38), CRU("CLKSEL10", 0x3C), CRU("CLKSEL11", 0x40),
    CRU("CLKSEL12", 0x44), CRU("FRACDIV0", 0x50), CRU("FRACDIV1", 0x54),
    CRU("CLKGATE0", 0x80), CRU("CLKGATE1", 0x84), CRU("CLKGATE2", 0x88), CRU("CLKGATE3", 0x8C),
    CRU("CLKGATE4", 0x90), CRU("CLKGATE5", 0x94), CRU("CLKGATE6", 0x98), CRU("CLKGATE7", 0x9C),
    CRU("CLKGATE8", 0xA0), CRU("CLKGATE9", 0xA4),
    CRU("SOFTRST0", 0xC0), CRU("SOFTRST1", 0xC4), CRU("SOFTRST2", 0xC8), CRU("SOFTRST3", 0xCC),
    CRU("STCLK_CON0", 0xE0), CRU("STCLK_CON1", 0xE4),
    CRU("GLB_SRST_FST", 0xF4), CRU("GLB_CNT_TH", 0xF8),
    /* GRF (TRM ch4): iomux and pulls of all banks, USB PHY, inter con, status */
    GRF("GPIO0A_IOMUX", 0x00), GRF("GPIO0B_IOMUX", 0x04), GRF("GPIO0C_IOMUX", 0x08), GRF("GPIO0D_IOMUX", 0x0C),
    GRF("GPIO0A_PULL", 0x10), GRF("GPIO0B_PULL", 0x14), GRF("GPIO0C_PULL", 0x18), GRF("GPIO0D_PULL", 0x1C),
    GRF("GPIO1A_IOMUX", 0x20), GRF("GPIO1B_IOMUX", 0x24), GRF("GPIO1C_IOMUX", 0x28), GRF("GPIO1D_IOMUX", 0x2C),
    GRF("GPIO1A_PULL", 0x30), GRF("GPIO1B_PULL", 0x34), GRF("GPIO1C_PULL", 0x38), GRF("GPIO1D_PULL", 0x3C),
    GRF("GPIO2A_IOMUX", 0x40), GRF("GPIO2B_IOMUX", 0x44), GRF("GPIO2C_IOMUX", 0x48), GRF("GPIO2D_IOMUX", 0x4C),
    GRF("GPIO2A_PULL", 0x50), GRF("GPIO2B_PULL", 0x54), GRF("GPIO2C_PULL", 0x58), GRF("GPIO2D_PULL", 0x5C),
    GRF("PVTM_CON0", 0x60), GRF("PVTM_CON1", 0x64), GRF("PVTM_CON2", 0x68),
    GRF("PVTM_STATUS0", 0x6C), GRF("PVTM_STATUS1", 0x70),
    GRF("USBPHY_CON0", 0x80), GRF("USBPHY_CON1", 0x84), GRF("USBPHY_CON2", 0x88), GRF("USBPHY_CON3", 0x8C),
    GRF("USBPHY_CON4", 0x90), GRF("USBPHY_CON5", 0x94), GRF("USBPHY_CON6", 0x98), GRF("USBPHY_CON7", 0x9C),
    GRF("USBPHY_CON8", 0xA0), GRF("USBPHY_CON9", 0xA4), GRF("USBPHY_CON10", 0xA8), GRF("USBPHY_CON11", 0xAC),
    GRF("UOC_CON0", 0xB0), GRF("UOC_CON1", 0xB4), GRF("UOC_CON2", 0xB8),
    GRF("IOMUX_CON", 0xBC), GRF("INTER_CON0", 0xC4), GRF("VREF_CON", 0xCC),
    GRF("SOC_STATUS0", 0xE0), GRF("SOC_STATUS1", 0xE4), GRF("SOC_USB_STATUS", 0xE8),
    GRF("PRJ_ID", 0xF8), GRF("CPU_ID", 0xFC),
    /* PMU (TRM ch5.4) */
    PMU("WAKEUP_CFG0", 0x00), PMU("WAKEUP_CFG1", 0x04), PMU("WAKEUP_CFG2", 0x08),
    PMU("PWRDN_CON", 0x0C), PMU("PWRDN_ST", 0x10), PMU("PWRMODE_CON", 0x14),
    PMU("OSC_CNT", 0x1C), PMU("CORE_PWRDWN_CNT", 0x20), PMU("CORE_PWRUP_CNT", 0x24),
    PMU("SOFT_CON", 0x28), PMU("PLLLOCK_CNT", 0x2C), PMU("INT_CON", 0x30), PMU("INT_ST", 0x34),
    PMU("GPIO_POS_INT_ST", 0x38), PMU("GPIO_NEG_INT_ST", 0x3C),
    PMU("SYS_REG0", 0x40), PMU("SYS_REG1", 0x44), PMU("SYS_REG2", 0x48), PMU("SYS_REG3", 0x4C),
    /* GPIO banks (TRM ch19) */
    { "GPIO0_DR", RK_GPIO0_BASE + GPIO_DR, CLK_PCLK_GPIO0 },
    { "GPIO0_DDR", RK_GPIO0_BASE + GPIO_DDR, CLK_PCLK_GPIO0 },
    { "GPIO0_EXT_PORT", RK_GPIO0_BASE + GPIO_EXT_PORT, CLK_PCLK_GPIO0 },
    { "GPIO1_DR", RK_GPIO1_BASE + GPIO_DR, CLK_PCLK_GPIO1 },
    { "GPIO1_DDR", RK_GPIO1_BASE + GPIO_DDR, CLK_PCLK_GPIO1 },
    { "GPIO1_EXT_PORT", RK_GPIO1_BASE + GPIO_EXT_PORT, CLK_PCLK_GPIO1 },
    { "GPIO2_DR", RK_GPIO2_BASE + GPIO_DR, CLK_PCLK_GPIO2 },
    { "GPIO2_DDR", RK_GPIO2_BASE + GPIO_DDR, CLK_PCLK_GPIO2 },
    { "GPIO2_EXT_PORT", RK_GPIO2_BASE + GPIO_EXT_PORT, CLK_PCLK_GPIO2 },
    /* SAR-ADC (TRM ch17), WDT (ch20), UART1 status */
    { "SARADC_DATA", RK_SARADC_BASE + SARADC_DATA, CLK_PCLK_SARADC },
    { "SARADC_STAS", RK_SARADC_BASE + SARADC_STAS, CLK_PCLK_SARADC },
    { "SARADC_CTRL", RK_SARADC_BASE + SARADC_CTRL, CLK_PCLK_SARADC },
    { "WDT_CR", RK_WDT_BASE + WDT_CR, CLK_PCLK_WDT },
    { "WDT_TORR", RK_WDT_BASE + WDT_TORR, CLK_PCLK_WDT },
    { "WDT_CCVR", RK_WDT_BASE + WDT_CCVR, CLK_PCLK_WDT },
    { "UART1_USR", RK_UART1_BASE + UART_USR, CLK_PCLK_UART1 },
    { "UART1_LSR", RK_UART1_BASE + UART_LSR, CLK_PCLK_UART1 },
    /* Core (ARMv7-M SCS) as found */
    { "SCB_VTOR", SCB_VTOR, G_NONE }, { "SCB_SHCSR", SCB_SHCSR, G_NONE },
    { "SCB_AIRCR", SCB_AIRCR, G_NONE }, { "SCB_CCR", SCB_CCR, G_NONE },
    { "SCB_ICSR", SCB_ICSR, G_NONE }, { "SCB_CFSR", SCB_CFSR, G_NONE },
    { "SCB_HFSR", SCB_HFSR, G_NONE }, { "SCB_ACTLR", SCS_ACTLR, G_NONE },
    { "SYST_CSR", SYST_CSR, G_NONE }, { "SYST_RVR", SYST_RVR, G_NONE },
    { "SYST_CALIB", SYST_CALIB, G_NONE }, { "MPU_CTRL", MPU_CTRL, G_NONE },
    { "NVIC_ISER0", NVIC_ISER(0), G_NONE }, { "NVIC_ISER1", NVIC_ISER(1), G_NONE },
    { "NVIC_ISPR0", NVIC_ISPR(0), G_NONE }, { "NVIC_ISPR1", NVIC_ISPR(1), G_NONE },
};
#define NREGS (sizeof regs / sizeof regs[0])

#define GATED_VALUE 0xFFFFFFFFu

static struct {
    struct rk_entry_state entry;
    uint32_t reg3, reg[3];
    uint32_t romw[3];
    uint32_t val[NREGS];
    uint8_t gated[NREGS];
    uint32_t persist[64];
    int persist_readable;
    uint32_t rom8c;
    int rom_state;          /* 0 read ok, 1 gated/reset, 2 faulted */
} snap;

static struct {
    uint32_t cpuid, ictr, mpu_type, ipr_rb, iser0, iser1, lines;
    uint32_t grf_cpu_id;
} cpu;

static struct {
    int valid;
    uint32_t prev_boots, last_action, last_step, wdt_ticks, pclk_est;
    uint32_t probe_faults, fault_count, fault_pc, fault_lr, fault_cfsr, fault_hfsr, fault_bfar, fault_ipsr;
    uint32_t b_result[8];
    int pattern_ok, reg0_kept, reg1_kept, reg2_kept, cru_mark, grf_mark;
    uint32_t reg0_action;
    uint32_t reg_readback[3];
} pers;

static struct {
    uint32_t pll_hz, core_hz, pclk_hz;
    uint32_t meas_core_hz, meas_stclk_hz;
} clk;

static struct {
    int done;
    uint32_t before, after, alias_read, cfsr, shcsr, probe_faults;
} bb;

static uint32_t snap_val(const char *name)
{
    for (unsigned i = 0; i < NREGS; i++) {
        const char *a = regs[i].name, *b = name;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (*a == 0 && *b == 0)
            return snap.val[i];
    }
    return 0;
}


/* Number of set bits (own helper: no compiler runtime library is linked). */
static uint32_t bitcount32(uint32_t v)
{
    uint32_t n = 0;
    while (v) {
        v &= v - 1u;
        n++;
    }
    return n;
}

/* --------------------------------------------------------------------------- */
void probes_snapshot(const struct rk_entry_state *st)
{
    snap.entry = *st;
    /* Handoff words first: PMU system registers and the boot ROM words the
     * loader saved at 0x03088000 (MM-1). */
    snap.reg[0] = PMU_REG(PMU_SYS_REG(0));
    snap.reg[1] = PMU_REG(PMU_SYS_REG(1));
    snap.reg[2] = PMU_REG(PMU_SYS_REG(2));
    snap.reg3 = PMU_REG(PMU_SYS_REG(3));
    for (unsigned i = 0; i < 3; i++)
        snap.romw[i] = REG32(RK_LOADER_ROMWORDS + 4u * i);
    for (unsigned i = 0; i < NREGS; i++) {
        if (regs[i].gate != G_NONE && cru_gated(regs[i].gate)) {
            snap.gated[i] = 1;
            snap.val[i] = GATED_VALUE;
        } else {
            snap.val[i] = REG32(regs[i].addr);
        }
    }
    /* PMU-SRAM: read only with its clocks on (the image ungates them later). */
    snap.persist_readable = !cru_gated(CLK_PMU_RAM_IF) && !cru_gated(CLK_PMU_RAM0);
    if (snap.persist_readable)
        for (unsigned i = 0; i < 64; i++)
            snap.persist[i] = REG32(CFG_BUF_T0_PERSIST_BASE + 4u * i);
    /* Boot ROM word 0x8C (the MaskROM USB entry pointer) when the ROM is
     * clocked and out of reset; a fault is absorbed by probe_read. */
    if (cru_gated(CLK_HCLK_BOOTROM) || cru_in_reset(RST_BOOTROM)) {
        snap.rom_state = 1;
    } else {
        snap.rom8c = probe_read(RK_BOOTROM_BASE + 0x8Cu);
        snap.rom_state = snap.rom8c == RK_PROBE_FAULT ? 2 : 0;
    }
}

/* --------------------------------------------------------------------------- */
void probes_persistence(void)
{
    if (!snap.persist_readable) {
        /* pmu_ram interface/bank gates were closed at entry: open them now */
        cru_gate(CLK_PMU_RAM_IF, 0);
        cru_gate(CLK_PMU_RAM0, 0);
        cru_gate(CLK_PMU_RAM1, 0);
        cpu_dsb();
    }
    const struct t0_persist *p = (const struct t0_persist *)(const void *)snap.persist;
    pers.valid = snap.persist_readable && p->magic == T0_MAGIC;
    if (pers.valid) {
        pers.prev_boots = p->boots;
        pers.last_action = p->last_action;
        pers.last_step = p->last_step;
        pers.wdt_ticks = p->wdt_ticks;
        /* watchdog period 2^16 pclk (TORR = 0): pclk = 65536 * 24 MHz / ticks */
        if (p->last_action == ACT_WDT_RESET && p->wdt_ticks)
            pers.pclk_est = (uint32_t)((65536ull * TIMER_HZ) / p->wdt_ticks);
        pers.probe_faults = p->probe_faults;
        pers.fault_count = p->fault_count;
        pers.fault_pc = p->fault_pc;
        pers.fault_lr = p->fault_lr;
        pers.fault_cfsr = p->fault_cfsr;
        pers.fault_hfsr = p->fault_hfsr;
        pers.fault_bfar = p->fault_bfar;
        pers.fault_ipsr = p->fault_ipsr;
        for (unsigned i = 0; i < 8; i++)
            pers.b_result[i] = p->b_result[i];
        pers.pattern_ok = 1;
        for (unsigned i = 0; i < T0_PATTERN_WORDS; i++)
            if (p->pattern[i] != t0_pattern_word(i))
                pers.pattern_ok = 0;
    }
    pers.reg0_kept = (snap.reg[0] & 0xFFFF0000u) == T0_REG0_TAG;
    pers.reg0_action = snap.reg[0] & 0xFFFFu;
    pers.reg1_kept = snap.reg[1] == T0_REG1_PAT;
    pers.reg2_kept = snap.reg[2] == T0_REG2_PAT;
    pers.cru_mark = (snap_val("CRU_CLKSEL11") & 0x1Fu) == T0_CRU_MARK;
    pers.grf_mark = (snap_val("GRF_GPIO1D_PULL") >> T0_GRF_MARK_BIT) & 1u;

    /* Fresh state for the next boot */
    volatile struct t0_persist *w = T0P;
    w->magic = T0_MAGIC;
    w->boots = pers.valid ? pers.prev_boots + 1u : 1u;
    w->last_action = ACT_NONE;
    w->last_step = 0;
    w->wdt_ticks = 0;
    w->probe_faults = 0;
    w->b_active = 0;
    w->fault_count = 0;
    w->fault_pc = w->fault_lr = w->fault_cfsr = w->fault_hfsr = w->fault_bfar = w->fault_ipsr = 0;
    for (unsigned i = 0; i < 8; i++)
        w->b_result[i] = 0;
    for (unsigned i = 0; i < T0_PATTERN_WORDS; i++)
        w->pattern[i] = t0_pattern_word(i);
    PMU_REG(PMU_SYS_REG(0)) = T0_REG0_TAG | ACT_NONE;
    PMU_REG(PMU_SYS_REG(1)) = T0_REG1_PAT;
    PMU_REG(PMU_SYS_REG(2)) = T0_REG2_PAT;
    /* Read back once: tells whether REG0-2 are plain 32-bit words or carry a
     * write mask in bits 31:16 like REG3's loader convention suggests. */
    for (unsigned i = 0; i < 3; i++)
        pers.reg_readback[i] = PMU_REG(PMU_SYS_REG(i));
    /* Markers back to their TRM reset values, so the next boot's reading
     * shows only what a key action set and a reset kept. */
    CRU_REG(CRU_CLKSEL_CON(11)) = RK_MASKED(0x1Fu, 0u);
    GRF_REG(GRF_PULL(1, 3)) = (1u << (16 + T0_GRF_MARK_BIT));
}

/* --------------------------------------------------------------------------- */
void probes_cpu(void)
{
    cpu.cpuid = REG32(SCB_CPUID);
    cpu.ictr = REG32(SCS_ICTR);
    cpu.mpu_type = REG32(MPU_TYPE);
    cpu.grf_cpu_id = GRF_REG(GRF_CPU_ID);
    /* PRIMASK is set for the whole run: enabling lines here cannot take an IRQ. */
    uint8_t old = REG8(NVIC_IPR_BYTE(0));
    REG8(NVIC_IPR_BYTE(0)) = 0xFF;
    cpu.ipr_rb = REG8(NVIC_IPR_BYTE(0));
    REG8(NVIC_IPR_BYTE(0)) = old;
    REG32(NVIC_ISER(0)) = 0xFFFFFFFFu;
    REG32(NVIC_ISER(1)) = 0xFFFFFFFFu;
    cpu.iser0 = REG32(NVIC_ISER(0));
    cpu.iser1 = REG32(NVIC_ISER(1));
    REG32(NVIC_ICER(0)) = 0xFFFFFFFFu;
    REG32(NVIC_ICER(1)) = 0xFFFFFFFFu;
    REG32(NVIC_ICPR(0)) = 0xFFFFFFFFu;
    REG32(NVIC_ICPR(1)) = 0xFFFFFFFFu;
    cpu_dsb();
    cpu.lines = bitcount32(cpu.iser0) + bitcount32(cpu.iser1);
}

/* --------------------------------------------------------------------------- */
/* PL-2 / PL-8: compute the clocks from the CRU snapshot (TRM ch3.6-3.7) and
 * measure the core clock with SysTick against TIMER ch1. */
static uint32_t systick_measure(uint32_t csr_src)
{
    const uint32_t window = 50u * TICKS_PER_MS;    /* 50 ms */
    REG32(SYST_CSR) = 0;
    REG32(SYST_RVR) = 0x00FFFFFFu;
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = csr_src | SYST_CSR_ENABLE;
    (void)REG32(SYST_CSR);                          /* clear COUNTFLAG */
    uint32_t s0 = REG32(SYST_CVR), wraps = 0;
    uint32_t t0 = tb_now();
    while (tb_now() - t0 < window)
        if (REG32(SYST_CSR) & SYST_CSR_COUNTFLAG)
            wraps++;
    uint32_t s1 = REG32(SYST_CVR);
    if (REG32(SYST_CSR) & SYST_CSR_COUNTFLAG)
        wraps++;
    REG32(SYST_CSR) = 0;
    uint64_t ticks = (uint64_t)wraps * 0x01000000u + s0 - s1;
    return (uint32_t)(ticks * 20u);                 /* per second (window = 1/20 s) */
}

void probes_clocks(void)
{
    uint32_t con0 = snap_val("CRU_APLL_CON0"), con1 = snap_val("CRU_APLL_CON1");
    uint32_t con2 = snap_val("CRU_APLL_CON2"), mode = snap_val("CRU_MODE_CON");
    uint32_t sel0 = snap_val("CRU_CLKSEL0"), sel1 = snap_val("CRU_CLKSEL1");
    uint32_t refdiv = con1 & 0x3Fu, pd2 = (con1 >> 6) & 7u, pd1 = (con0 >> 12) & 7u;
    uint32_t fbdiv = con0 & 0xFFFu;
    uint64_t vco = 0;
    if (refdiv && pd1 && pd2) {
        vco = (uint64_t)24000000u * fbdiv / refdiv;
        if (!(con1 & (1u << 12)))                   /* fractional mode */
            vco += ((uint64_t)24000000u * (con2 & 0xFFFFFFu) / refdiv) >> 24;
    }
    uint32_t pll = (con0 & (1u << 15)) ? 24000000u               /* bypass */
                 : (uint32_t)(vco / (pd1 ? pd1 : 1u) / (pd2 ? pd2 : 1u));
    uint32_t src = (mode & 1u) ? pll : 24000000u / (((mode >> 8) & 0x3Fu) + 1u);
    clk.pll_hz = src;
    if (sel0 & (1u << 3))
        clk.core_hz = 0;                            /* USB PHY 480 MHz source: not computed */
    else
        clk.core_hz = src / ((sel0 & 7u) + 1u);
    clk.pclk_hz = clk.core_hz >> ((sel1 >> 8) & 3u);
    clk.meas_core_hz = systick_measure(SYST_CSR_CLKSOURCE);
    clk.meas_stclk_hz = systick_measure(0);
}

/* --------------------------------------------------------------------------- */
/* MM-7: write TIMER ch0's load-low register (timer disabled) through the
 * peripheral bit-band alias and read it back at its normal address. */
void probes_bitband(void)
{
    const uint32_t reg = TIMER_CH(0) + TIMER_LOAD0;
    cru_gate(CLK_PCLK_TIMER, 0);
    cru_gate(CLK_TIMER0, 0);
    cru_reset(RST_TIMER0, 0);
    REG32(TIMER_CH(0) + TIMER_CTRL) = 0;
    REG32(reg) = 0;
    uint32_t pf0 = T0P->probe_faults;
    REG32(SCB_CFSR) = REG32(SCB_CFSR);              /* clear sticky fault status */
    bb.before = REG32(reg);
    REG32(RK_BITBAND(reg, 3u)) = 1u;                /* expect bit 3 -> 0x8 */
    cpu_dsb();
    cpu_isb();
    bb.after = probe_read(reg);
    bb.alias_read = probe_read(RK_BITBAND(reg, 3u));
    bb.cfsr = REG32(SCB_CFSR);
    bb.shcsr = REG32(SCB_SHCSR);
    bb.probe_faults = T0P->probe_faults - pf0;
    /* an imprecise bus fault stays pending while PRIMASK is set: drop it */
    REG32(SCB_SHCSR) = bb.shcsr & ~SHCSR_BUSFAULTPENDED;
    REG32(SCB_CFSR) = bb.cfsr;
    REG32(reg) = 0;
    bb.done = 1;
    con_kv("BB_LOAD0_BEFORE", bb.before);
    con_kv("BB_LOAD0_AFTER", bb.after);
    con_kv("BB_ALIAS_READ", bb.alias_read);
    con_kv("BB_CFSR", bb.cfsr);
    con_kv("BB_SHCSR", bb.shcsr);
    con_kv("BB_PROBE_FAULTS", bb.probe_faults);
    con_kv("BB_WIRED", bb.after == 0x8u);
}

/* --------------------------------------------------------------------------- */
static uint32_t core_mhz(void)
{
    uint32_t hz = clk.meas_core_hz ? clk.meas_core_hz : clk.core_hz;
    return (hz + 500000u) / 1000000u;
}

unsigned probes_verdicts(struct blink_value *out, unsigned max)
{
    const struct blink_value v[] = {
        { (cpu.mpu_type >> 8) & 0xFFu, 2 },   /* MPU DREGION: 00 = no MPU, 08 = 8 regions */
        { cpu.ictr & 0xFu, 1 },               /* ICTR INTLINESNUM */
        { cpu.ipr_rb & 0xFFu, 2 },            /* IPR read-back: F8 = 5 priority bits */
        { cpu.cpuid, 8 },                     /* CPUID */
        { snap.reg3 & 0xFFFFu, 4 },           /* boot slot marker: 18DF FW1, 18CF FW2 */
        { core_mhz() & 0xFFFu, 3 },           /* core clock, MHz (hex) */
    };
    unsigned n = sizeof v / sizeof v[0];
    if (n > max)
        n = max;
    for (unsigned i = 0; i < n; i++)
        out[i] = v[i];
    return n;
}

/* --------------------------------------------------------------------------- */
void probes_dump(void)
{
    con_reset_lines();
    con_kv_str("BEGIN", "munix-t0");
    /* step 1 / MM-1: handoff words */
    con_kv("ENTRY_MSP", snap.entry.msp);
    con_kv("ENTRY_PRIMASK", snap.entry.primask);
    con_kv("ENTRY_FAULTMASK", snap.entry.faultmask);
    con_kv("ENTRY_BASEPRI", snap.entry.basepri);
    con_kv("ENTRY_CONTROL", snap.entry.control);
    con_kv("REG0_AT_ENTRY", snap.reg[0]);
    con_kv("REG1_AT_ENTRY", snap.reg[1]);
    con_kv("REG2_AT_ENTRY", snap.reg[2]);
    con_kv("REG3_AT_ENTRY", snap.reg3);
    con_kv("BOOT_SLOT", (snap.reg3 & 0xFFFFu) == PMU_MARK_FW1 ? 1u
                      : (snap.reg3 & 0xFFFFu) == PMU_MARK_FW2 ? 2u : 0u);
    con_kv("ROMWORD0", snap.romw[0]);
    con_kv("ROMWORD1", snap.romw[1]);
    con_kv("ROMWORD2", snap.romw[2]);
    if (snap.rom_state == 0)
        con_kv("ROM_008C", snap.rom8c);
    else
        con_kv_str("ROM_008C", snap.rom_state == 1 ? "GATED" : "FAULT");
    /* step 2: persistence (MM-3, MM-5, MM-6, PL-3) */
    con_kv("PERSIST_READABLE_AT_ENTRY", (uint32_t)snap.persist_readable);
    con_kv("PERSIST_MAGIC_OK", (uint32_t)pers.valid);
    if (pers.valid) {
        con_kv("PERSIST_PATTERN_OK", (uint32_t)pers.pattern_ok);
        con_kv("PREV_BOOTS", pers.prev_boots);
        con_kv("PREV_LAST_ACTION", pers.last_action);
        con_kv("PREV_LAST_STEP", pers.last_step);
        con_kv("PREV_PROBE_FAULTS", pers.probe_faults);
        if (pers.last_action == ACT_WDT_RESET) {
            con_kv("PREV_WDT_TICKS", pers.wdt_ticks);
            con_kv("PCLK_HZ_FROM_WDT", pers.pclk_est);
        }
        if (pers.last_action == ACT_SYSRAM0_GATING)
            for (unsigned i = 0; i < 8; i++)
                con_kv_idx("B_RESULT_IRAM", i, pers.b_result[i]);
        con_kv("PREV_FAULT_COUNT", pers.fault_count);
        if (pers.fault_count) {
            con_kv("PREV_FAULT_PC", pers.fault_pc);
            con_kv("PREV_FAULT_LR", pers.fault_lr);
            con_kv("PREV_FAULT_CFSR", pers.fault_cfsr);
            con_kv("PREV_FAULT_HFSR", pers.fault_hfsr);
            con_kv("PREV_FAULT_BFAR", pers.fault_bfar);
            con_kv("PREV_FAULT_IPSR", pers.fault_ipsr);
        }
    }
    con_kv("REG0_KEPT", (uint32_t)pers.reg0_kept);
    con_kv("REG0_ACTION", pers.reg0_action);
    con_kv("REG1_KEPT", (uint32_t)pers.reg1_kept);
    con_kv("REG2_KEPT", (uint32_t)pers.reg2_kept);
    con_kv("CRU_MARK_KEPT", (uint32_t)pers.cru_mark);
    con_kv("GRF_MARK_KEPT", (uint32_t)pers.grf_mark);
    con_kv("REG0_READBACK", pers.reg_readback[0]);
    con_kv("REG1_READBACK", pers.reg_readback[1]);
    con_kv("REG2_READBACK", pers.reg_readback[2]);
    /* step 3: CPU probes (PL-1) */
    con_kv("CPUID", cpu.cpuid);
    con_kv("ICTR", cpu.ictr);
    con_kv("MPU_TYPE", cpu.mpu_type);
    con_kv("MPU_DREGION", (cpu.mpu_type >> 8) & 0xFFu);
    con_kv("NVIC_IPR_READBACK", cpu.ipr_rb);
    con_kv("NVIC_ISER0_READBACK", cpu.iser0);
    con_kv("NVIC_ISER1_READBACK", cpu.iser1);
    con_kv("NVIC_LINES", cpu.lines);
    con_kv("CPU_ID_LIVE", cpu.grf_cpu_id);
    /* step 4: handoff dump (PL-10 state) */
    for (unsigned i = 0; i < NREGS; i++) {
        if (snap.gated[i])
            con_kv_str(regs[i].name, "GATED");
        else
            con_kv(regs[i].name, snap.val[i]);
    }
    /* step 5: clocks (PL-2, PL-8) */
    con_kv("CALC_PLL_HZ", clk.pll_hz);
    con_kv("CALC_CORE_HZ", clk.core_hz);
    con_kv("CALC_PCLK_HZ", clk.pclk_hz);
    con_kv("MEAS_CORE_HZ", clk.meas_core_hz);
    con_kv("MEAS_STCLK_HZ", clk.meas_stclk_hz);
    con_kv("CORE_MHZ", core_mhz());
    /* step 6: MM-7 (key SELECT) */
    if (bb.done) {
        con_kv("BB_LOAD0_AFTER", bb.after);
        con_kv("BB_WIRED", bb.after == 0x8u);
    }
    con_kv("UPTIME_MS", tb_uptime_ms());
    con_kv("KEYS_ADC_OK", (uint32_t)keys_adc_ok());
    unsigned n = con_lines();
    {
        char line[32] = "T0 END n=";
        unsigned i = 9, d = 1000;
        while (d) {
            line[i++] = (char)('0' + n / d % 10u);
            d /= 10;
        }
        line[i] = 0;
        con_line(line);
    }
}
