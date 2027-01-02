/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/pmu.h"
#include "munix/kernel.h"
#include "munix/prio.h"
#include "munix/port.h"
#include "munix/port_watch.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/board.h"
#include "munix/system.h"

#define MS K_TICKS_PER_MS
#define MAGIC 0x5359534Du                        /* "MSYS" */
struct record { uint32_t magic, boots, code, phase, where[3]; };   /* where: pc, lr, CFSR of a fault */
static volatile struct record *const rec = (volatile struct record *)CFG_BUF_SYSTEM_RECORD_BASE;
_Static_assert(CFG_BUF_SYSTEM_RECORD_SIZE >= sizeof(struct record), "record");
static struct system_last last;

static void note(uint32_t code) { rec->magic = MAGIC; rec->code = code; cpu_dsb(); }
/* The amplifier first: a restart keeps the pins, and the start code runs only after the boot loader. Until then the DAC,
   its clocks gone, would be heard */
static void __attribute__((noreturn)) end(uint32_t code)
{
    board_amp_off();
    note(code);
    rk_masters_stop();
    cpu_system_reset();
}
void system_phase(uint32_t phase) { rec->phase = phase; cpu_dsb(); }
const struct system_last *system_last(void) { return &last; }

void k_corrupt_report(uint32_t what, uintptr_t where)   /* the kernel found its own state changed: nothing here is safe */
{
    system_phase((uint32_t)where);
    end(SYS_END_CORRUPT | what);
}

volatile uint32_t system_hushed;
static void warned_back(void)                    /* kicked again in time: no end, and the next warning counts too */
{
    system_hushed++;                             /* (only now: with the amplifier on again earlier, the restart would be heard) */
    note(SYS_END_NONE);
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
}

void rk_irq8_handler(void)
{
    board_amp_off();                             /* as in end(): without a kick the chip restarts from here on its own */
    note(SYS_END_WATCHDOG);
    REG32(NVIC_ICER(0)) = 1u << 8;               /* asserted until the next kick */
    rk_kport_wd_warned(warned_back);
    cpu_dsb();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return;
    rec->where[2] = REG32(SCB_CFSR);
    /* a stack that ran out of RAM has no frame, and reading one there would lock the core up */
    if ((uintptr_t)frame - RK_SYSRAM0_BASE < RK_RAM_END - RK_SYSRAM0_BASE - 32u) {
        rec->where[0] = frame[6];
        rec->where[1] = frame[5];
    }
    end(SYS_END_FAULT | (ipsr & 15u));
}

void irq_unexpected(uint32_t ipsr)
{
    end(SYS_END_IRQ | ((ipsr - 16u) & 15u));
}

/* something always checks in, so the watchdog also covers a firmware that registers no task */
static struct k_task t_beat;
static uint32_t s_beat[128] __attribute__((aligned(8)));
static void beat_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 200u * MS);
    for (;;) { k_sleep(100u * MS); k_wd_checkin(); }
}
static const struct k_task_def beat_def = { "beat", beat_entry, 0, s_beat, 128, K_PRIO_ALIVE };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    /* watches of whatever ran before, off: a reset may leave them on. Only where the unit answers (an emulator may not
       have it) */
    REG32(SCB_DEMCR) = DEMCR_TRCENA;
    cpu_dsb();
    if (REG32(SCB_DEMCR) & DEMCR_TRCENA)
        for (unsigned n = REG32(DWT_CTRL) >> 28; n--;) REG32(DWT_FUNCTION(n)) = DWT_FN_OFF;
    REG32(FP_CTRL) = FP_CTRL_KEY;                /* and its breakpoints: the unit off. The chip has it (T34); ap30emu since v0.4.0 */
    cpu_dsb();
    cpu_isb();
    board_early_init();
    if (rec->magic == MAGIC) {
        last.code = rec->code;
        last.phase = rec->phase;
        for (int i = 0; i < 3; i++) last.where[i] = rec->where[i];
        last.boots = ++rec->boots;
    } else {
        last.boots = rec->boots = 1;
    }
    rec->magic = MAGIC;
    rec->code = rec->phase = 0;
    for (int i = 0; i < 3; i++) rec->where[i] = 0;
#if CFG_SOC_RKNANOD_SYSTEM_NULL_WATCH
    /* the chip ignores a store through a null pointer, it goes to the boot ROM (T31): the core has to look (D-049) */
    _Static_assert(RK_BOOTROM_BASE == 0u && RK_BOOTROM_SIZE == 1u << 14, "the watch covers the ROM");
    (void)port_watch_stores(0, RK_BOOTROM_BASE, 14);
#endif
    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    k_init();
    k_task_create(&t_beat, &beat_def);
    firmware_start(rk_clk_sys_hz());
    rk_kport_wd_start(9u);                       /* (first: it ends a warning left from before the restart) */
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    k_wd_kick_interval(500u * MS);
    k_start();
}

void system_power_off(int (*down)(void), void (*before_restart)(void))
{
    board_backlight(0);
    board_radio_off();
    board_power_drop();
    for (int up = 0;;) {
        k_sleep(50u * MS);
        k_wd_checkin();                          /* (the caller may be registered) */
        int d = down();
        if (up && d) {
            if (before_restart) before_restart();
            rk_reboot(0);
        }
        up |= !d;
    }
}
