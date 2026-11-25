/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Key-triggered actions (specs test_images.md § T0 step 8). Each reset action
 * first records its code in the PMU-SRAM block and in PMU_SYS_REG0, and sets
 * two harmless markers (CRU_CLKSEL11 test-out divider, GRF pull bit of the
 * unbonded pin GPIO1_D7), so the next boot shows what the reset cleared.
 *
 * Never written here: PMU_SYS_REG3 (except key A when the loader_reboot
 * option is on), GRF_INTER_CON0 (force_jtag, noc_remap), GPIO0/GPIO1, any
 * storage controller.
 */
#include "t0.h"

static void mark(uint32_t action, uint32_t step)
{
    T0P->last_action = action;
    T0P->last_step = step;
    PMU_REG(PMU_SYS_REG(0)) = T0_REG0_TAG | action;
    cpu_dsb();
}

static void set_reset_markers(void)
{
    CRU_REG(CRU_CLKSEL_CON(11)) = RK_MASKED(0x1Fu, T0_CRU_MARK);
    GRF_REG(GRF_PULL(1, 3)) = (1u << (16 + T0_GRF_MARK_BIT)) | (1u << T0_GRF_MARK_BIT);
    cpu_dsb();
}

/* Quiet the core before a reset request (specs platform.md § 4). */
static void pre_reset(void)
{
    REG32(SYST_CSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();
}

static void announce(const char *what, uint32_t code)
{
    con_kv_str("ACTION", what);
    con_kv("ACTION_CODE", code);
    con_flush(300);
}

/* ---- DOWN: watchdog reset, measures pclk (PW-4) --------------------------- */
static void action_wdt(void)
{
    announce("WDT_RESET", ACT_WDT_RESET);
    mark(ACT_WDT_RESET, 0);
    set_reset_markers();
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    cpu_dsb();
    REG32(RK_WDT_BASE + WDT_TORR) = 0;                      /* 2^16 pclk */
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(2) | WDT_CR_EN; /* reset directly */
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;                /* load the period */
    uint32_t t0 = tb_now();
    /* Record the elapsed time continuously (finer than the spec's 1 ms). */
    while (tb_now() - t0 < 5000u * TICKS_PER_MS)
        T0P->wdt_ticks = tb_now() - t0;
    mark(ACT_NONE, 0);
    con_kv("WDT_NO_RESET_AFTER_5S", REG32(RK_WDT_BASE + WDT_CR));
}

/* ---- B: SYSRAM0 gating map (MM-2) ------------------------------------------
 * Runs on a PMU-SRAM stack with VTOR on the copy of the vector table at the
 * start of section 0 code, because stack, table, .data and .bss live in
 * SYSRAM0. b_body() touches only PMU-SRAM, MMIO and registers. A watchdog is
 * armed around every step, so a bus stall ends in a WDT reset whose
 * last_step names the gate bit. It always ends in a reset: SYSRAM0 (our .data
 * and .bss) is overwritten, and the watchdog cannot be stopped. */
#define B_BLOCKS   10u
#define B_BLOCK_SZ 0x8000u
static const uint32_t b_offs[3] = { 0x100u, 0x4000u, 0x7F00u };

static uint32_t b_pat(unsigned n, unsigned blk, unsigned k)
{
    return 0xB0000000u | (n << 16) | (blk << 8) | k;
}

static void b_kick(void) { REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK; }

static void __attribute__((noreturn)) b_body(void)
{
    volatile struct t0_persist *p = T0P;
    REG32(RK_WDT_BASE + WDT_TORR) = 8u;                     /* 2^24 pclk: ~0.7 s at 24 MHz */
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(2) | WDT_CR_EN;
    b_kick();
    for (unsigned n = 0; n < 8u; n++) {
        uint32_t fault = 0, diff = 0, lost = 0;
        p->last_step = n * 4u;
        PMU_REG(PMU_SYS_REG(1)) = 0x4D420000u | (n * 4u);
        for (unsigned blk = 0; blk < B_BLOCKS; blk++)
            for (unsigned k = 0; k < 3u; k++)
                REG32(RK_SYSRAM0_BASE + blk * B_BLOCK_SZ + b_offs[k]) = b_pat(n, blk, k);
        cpu_dsb();
        b_kick();
        p->last_step = n * 4u + 1u;
        PMU_REG(PMU_SYS_REG(1)) = 0x4D420000u | (n * 4u + 1u);
        cru_gate(CLK_IRAM(n), 1);
        cpu_dsb();
        for (unsigned blk = 0; blk < B_BLOCKS; blk++)
            for (unsigned k = 0; k < 3u; k++) {
                uint32_t v = probe_read(RK_SYSRAM0_BASE + blk * B_BLOCK_SZ + b_offs[k]);
                if (v == RK_PROBE_FAULT)
                    fault |= 1u << blk;
                else if (v != b_pat(n, blk, k))
                    diff |= 1u << blk;
            }
        b_kick();
        p->last_step = n * 4u + 2u;
        PMU_REG(PMU_SYS_REG(1)) = 0x4D420000u | (n * 4u + 2u);
        cru_gate(CLK_IRAM(n), 0);
        cpu_dsb();
        tb_delay_us(10);
        for (unsigned blk = 0; blk < B_BLOCKS; blk++)
            for (unsigned k = 0; k < 3u; k++)
                if (probe_read(RK_SYSRAM0_BASE + blk * B_BLOCK_SZ + b_offs[k]) != b_pat(n, blk, k))
                    lost |= 1u << blk;
        p->b_result[n] = fault | (diff << 10) | (lost << 20) | (1u << 31);
        b_kick();
    }
    p->last_step = 0xFFu;
    p->b_active = 0;
    PMU_REG(PMU_SYS_REG(1)) = 0x4D4200FFu;
    pre_reset();
    cpu_system_reset();
}

static void action_sysram0_gating(void)
{
    announce("SYSRAM0_GATING", ACT_SYSRAM0_GATING);
    mark(ACT_SYSRAM0_GATING, 0);
    set_reset_markers();
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    T0P->b_active = 1;
    cpu_dsb();
    REG32(SCB_VTOR) = (uint32_t)(uintptr_t)rk_code_vectors;
    cpu_dsb();
    cpu_isb();
    call_on_stack((void (*)(void))b_body, T0_B_STACK_TOP);
}

/* ---- START: boot ROM hex dump over UART (optional item of step 4) ---------- */
static void action_rom_dump(void)
{
    if (!CFG_T0_ROM_DUMP || !con_enabled()) {
        con_kv("ROM_DUMP_DISABLED", 1);
        return;
    }
    if (cru_gated(CLK_HCLK_BOOTROM) || cru_in_reset(RST_BOOTROM)) {
        con_kv_str("ROM_DUMP", "GATED");
        return;
    }
    announce("ROM_DUMP", ACT_ROM_DUMP);
    static const char hx[] = "0123456789ABCDEF";
    char line[64];
    for (uint32_t a = 0; a < RK_BOOTROM_SIZE; a += 16u) {
        unsigned i = 0;
        const char *pre = "T0 ROM ";
        while (*pre)
            line[i++] = *pre++;
        for (int s = 12; s >= 0; s -= 4)
            line[i++] = hx[(a >> s) & 15u];
        line[i++] = ':';
        for (uint32_t w = 0; w < 16u; w += 4u) {
            uint32_t v = probe_read(RK_BOOTROM_BASE + a + w);
            line[i++] = ' ';
            for (int s = 28; s >= 0; s -= 4)
                line[i++] = hx[(v >> s) & 15u];
        }
        line[i] = 0;
        con_line(line);
        con_poll();
    }
    con_kv("ROM_DUMP_END", RK_BOOTROM_SIZE);
}

/* --------------------------------------------------------------------------- */
void action_run(int key)
{
    switch (key) {
    case KEY_UP:                                    /* SYSRESETREQ (MM-5, PL-3) */
        announce("SYSRESETREQ", ACT_SYSRESETREQ);
        mark(ACT_SYSRESETREQ, 0);
        set_reset_markers();
        pre_reset();
        cpu_system_reset();
    case KEY_DOWN:
        action_wdt();
        break;
    case KEY_LEFT:                                  /* CRU global soft reset (MM-3) */
        announce("GLB_SRST", ACT_GLB_SRST);
        mark(ACT_GLB_SRST, 0);
        set_reset_markers();
        pre_reset();
        CRU_REG(CRU_GLB_SRST_FST) = CRU_GLB_SRST_MAGIC;
        tb_delay_us(1000000u);
        mark(ACT_NONE, 0);
        con_kv("GLB_SRST_NO_RESET_AFTER_1S", 1);
        break;
    case KEY_B:
        action_sysram0_gating();
        break;
    case KEY_A:
        if (!CFG_T0_LOADER_REBOOT) {
            con_kv("LOADER_REBOOT_DISABLED", 1);
            break;
        }
        announce("LOADER_REBOOT", ACT_LOADER_REBOOT);
        mark(ACT_LOADER_REBOOT, 0);
        pre_reset();
        PMU_REG(PMU_SYS_REG(3)) = 0xFFFF0000u | PMU_MARK_LOADER_REQ;
        cpu_system_reset();
    case KEY_SELECT:                                /* MM-7, moved from boot to a key */
        mark(ACT_BITBAND, 0);
        probes_bitband();
        mark(ACT_NONE, 0);
        break;
    case KEY_START:
        action_rom_dump();
        break;
    default:
        break;
    }
}
