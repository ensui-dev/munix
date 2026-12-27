/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The first stage: the boot loader copies the image's records one sector per command and prints a line after each;
 * this program (some 30 sectors) reads the rest with 4 data lines, High Speed and DMA.
 *
 *  - It runs from RAM the main image loads nothing into (CODE_BASE, below), masks interrupts throughout, writes no
 *    storage (the driver is built without its write path) and never touches the backlight, the pins of others or
 *    PMU-SRAM.
 *  - The main image is two blobs in the slot's resource store, "main.code" and "main.data" (tools/mkimage.py
 *    --first-stage), each with a CRC-32. Its bss is cleared by its own startup code.
 *  - Three tries; then, with USB power, the reboot into the boot loader's USB mode, where a damaged slot can be
 *    written again (that mode ends nowhere else, so there is no boot loop). Without USB power that mode would leave
 *    the player on and stuck, so it is switched off instead; a cable plugged in while Power is still held counts.
 *  - The main image finds what the loader would have left: MSP and VTOR from its table at the start of its data,
 *    privileged thread mode, interrupts enabled, nothing pending, the slot marker in PMU_SYS_REG3, the card in idle.
 *    The clocks are higher than the loader's; every image sets its own.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/entry.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "rknanod/gpio.h"
#include "munix/part.h"
#include "munix/res.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"
#include "munix/rk_kport.h"
#include "munix/sdcard.h"

#define MAIN_CODE  0x03050000u                   /* unless the main image's vector table says otherwise */
#define CODE_WORD  7u                            /* ... in this word, which ARMv7-M reserves (tools/mkimage.py) */
#define CODE_END   0x03088000u
#define MAIN_DATA  0x03004000u
#define DATA_MAX   (0x03012000u - MAIN_DATA)     /* up to this program */
#define TRIES      3u
#define CHUNK      128u                          /* sectors a DMA read: within the driver's descriptor chain */

static struct sd_card card;
static uint32_t sect[128] __attribute__((aligned(8)));

static int rd(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    uint8_t *d = dst;
    while (n) {
        uint32_t k = n < CHUNK ? n : CHUNK;
        if (sd_read(&card, lba, k, d)) return -1;
        lba += k; n -= k; d += k * 512u;
    }
    return 0;
}

static int part(const struct res_store *s, const char *name, uint32_t at, uint32_t max)
{
    struct res_blob b;
    if (res_find(s, name, &b, sect) || !b.size) return -1;
    if (res_load(s, &b, (void *)(uintptr_t)at, max) < 0) return -1;
    return res_verify(&b, (const void *)(uintptr_t)at);
}

static int load(void)
{
    if (sd_identify(&card, MSHC_EMMC)) return -1;
    if (sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    static uint32_t idb[256] __attribute__((aligned(8)));
    static struct part_int0 ip;
    static struct res_store s;
    if (sd_read(&card, 64, 2, idb) ||
        !part_map_int0(&ip, (const uint8_t *)idb, (const uint8_t *)idb + 512, card.sectors)) return -1;
    uint32_t mark = PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu;
    if (res_open(&s, rd, 0, mark == PMU_MARK_FW2 ? ip.fw2 : ip.fw1, sect)) return -1;
    if (part(&s, "main.data", MAIN_DATA, DATA_MAX)) return -1;
    const uint32_t *v = (const uint32_t *)MAIN_DATA;
    uint32_t at = v[CODE_WORD] ? v[CODE_WORD] : MAIN_CODE;
    if (at < MAIN_CODE || at >= CODE_END || (at & 0xFFu) || part(&s, "main.code", at, CODE_END - at)) return -1;
    return (v[0] & 7u) || (v[0] >> 24) != 3u || !(v[1] & 1u) || v[1] < at || v[1] >= CODE_END;
}

static void irqs_off(void)
{
    REG32(SYST_CSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();
}

static void __attribute__((noreturn)) start_main(void)
{
    irqs_off();
    REG32(SCB_VTOR) = MAIN_DATA;
    cpu_dsb();
    cpu_isb();
    __asm volatile("ldmia %0, {r0, r1}\n\tmsr msp, r0\n\tisb\n\tcpsie i\n\tbx r1" :: "r"(MAIN_DATA) : "r0", "r1");
    __builtin_unreachable();
}

static void __attribute__((noreturn)) give_up(void)
{
    irqs_off();
    cru_gate(CLK_PCLK_GPIO2, 0);
    for (;;) {
        if ((GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u) {
            gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
            rk_reboot(PMU_MARK_LOADER_REQ);
        }
        gpio_set_output(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
    }
}

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    irqs_off();
    REG32(SCB_SHCSR) = 0;
    REG32(SCB_VTOR) = (uint32_t)(uintptr_t)rk_code_vectors;   /* the boot table is overwritten by the main image's */
    cpu_dsb();
    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    rk_dmac1_init();
    mshc_use_dma(0);
    for (unsigned t = 0; t < TRIES; t++) {
        int bad = load();
        sd_go_idle(&card);
        if (!bad) start_main();
    }
    give_up();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    give_up();
}
void irq_unexpected(uint32_t ipsr) { (void)ipsr; give_up(); }
