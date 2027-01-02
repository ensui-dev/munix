/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A run that ends badly always takes the same way: note why, restart, and let the fresh start save the log and go into the loader.
 * So nothing is saved with the chip in an unknown state. When not even that works (interrupts off, a bus that stands still), the
 * watchdog resets the chip and the start finds "running".
 * The loader is only ever entered through rk_reboot(): it puts the USB PHY back, which outlives every reset (T40, M-205).
 */
#include "config.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "munix/autorun.h"
#include "munix/input.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/testlog.h"

#define MAGIC 0x314E5241u                        /* "ARN1" */
#define MS    (1000u * K_TICKS_PER_US)
#define REPORT_MS 15000u
struct persist { uint32_t magic, state, check, why, where, step; };
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_AUTORUN_BASE;
_Static_assert(sizeof(struct persist) <= CFG_BUF_AUTORUN_SIZE, "persist");

static uint32_t limit;
static int what;

static void state(uint32_t s)
{
    pers->state = s;
    pers->check = ~s;
    cpu_dsb();
}
static int usb_power(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }
static void __attribute__((noreturn)) leave(void)
{
    gpio_write(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    state(AR_SENT);
    rk_reboot(PMU_MARK_LOADER_REQ);
}

int autorun_open(const char *image, uint32_t limit_ms)
{
    limit = limit_ms;
    tl_memory();                                 /* (pers is in it too) */
    int ours = pers->magic == MAGIC && pers->check == ~pers->state && pers->state < AR_STATES;
    if (ours && pers->state == AR_ENDING) tl_unfinish();         /* never saved: its entries and its result stay */
    (void)tl_open(image);
    uint32_t why = ours ? pers->why : 0;
    what = autorun_decide(ours ? pers->state : AR_NONE, &why);
    if (what == AR_DO_LEAVE && usb_power()) leave();
    if (what == AR_DO_LEAVE) what = AR_DO_NEW;
    if (what == AR_DO_REPORT) {
        pers->why = why;
        state(AR_SAVING_FAILED);
        return 0;
    }
    if (what == AR_DO_NEW) {
        if (tl_get()->n) { tl_clear(); (void)tl_open(image); }       /* (a log of a run that never ended) */
        pers->magic = MAGIC;
        pers->why = pers->where = pers->step = 0;
    }
    state(AR_RUN);
    return what == AR_DO_GO_ON;
}

void __attribute__((noreturn)) autorun_fail(uint32_t why, uint32_t where)
{
    cpu_irq_disable();
    if (pers->state != AR_SAVING_FAILED) {       /* (then: this start already is the one that reports; the next only leaves) */
        pers->why = why;
        pers->where = where;
        state(AR_FAILED);
    }
    rk_reboot(0);
}

/* the watchdog's warning: its reset comes one period later. The log names the instruction it found the processor at */
void autorun_warned(const uint32_t *frame);
void __attribute__((used)) autorun_warned(const uint32_t *frame) { autorun_fail(AR_WATCHDOG, frame[6]); }
void __attribute__((naked)) rk_irq8_handler(void)
{
    __asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b autorun_warned\n");
}

void autorun_step(uint32_t n) { pers->step = n; cpu_dsb(); }
void autorun_planned(void) { state(AR_PLANNED); }

void autorun_begin(void)
{
    for (unsigned i = 0; i < 30u && !input_battery_mv(); i++) k_sleep(50u * MS);
    tl_line("BATTERY "); tl_dec(input_battery_mv()); tl_str(" MV, CHARGE PIN "); tl_dec((uint32_t)gpio_read(BOARD_PIN_CHARGER_STAT));
    tl_str(usb_power() ? ", USB POWER" : ", NO USB POWER"); tl_end();
}

void autorun_end(int ok, const char *text)
{
    state(AR_ENDING);
    tl_result(ok, text);
    (void)tl_save();
    if (usb_power()) leave();
    state(AR_SENT);                              /* without USB the loader would only switch off: the pages stay instead */
}

static struct k_task t_run;
static void report(void)
{
    static const char *const name[AR_REASONS] = { "A RESET NOBODY ASKED FOR", "TIME IS UP", "THE WATCHDOG WARNED", "A FAULT", "STUCK WHILE SAVING" };
    autorun_begin();
    tl_line("HUNG AT STEP "); tl_dec(pers->step); tl_str(": "); tl_str(pers->why < AR_REASONS ? name[pers->why] : "?"); tl_end();
    tl_line("   AT "); tl_hex(pers->where, 8); tl_end();
    if (pers->why == AR_SAVE) {
        tl_line("   ITS RESULT WAS "); tl_str(tl_get()->ok ? "PASS" : "FAIL"); tl_end();
        tl_line("   "); tl_str(tl_get()->result); tl_end();
    }
#ifdef AUTORUN_TEST_STUCK
    for (;;) k_sleep(1000u * MS);
#endif
    (void)tl_save();                             /* without a result: the saved header says "not finished" */
    if (usb_power()) leave();
    state(AR_SENT);
    k_wd_register(&t_run, 0);
}

static uint32_t s_run[1024] __attribute__((aligned(8)));
static void run_entry(void *arg)
{
    (void)arg;
    if (what == AR_DO_REPORT) report();
    else {
        for (uint32_t t = limit, n; t; t -= n) { n = t < 100000u ? t : 100000u; k_sleep(n * MS); }        /* (rarely: it must not disturb the test) */
        if (pers->state == AR_RUN) autorun_fail(AR_TIME, 0);
        k_sleep(5000u * MS);                     /* (it was saving, or about to restart) */
        if (pers->state != AR_SENT) autorun_fail(pers->state == AR_ENDING ? AR_SAVE : AR_TIME, 0);
    }
    for (;;) k_sleep(1000u * MS);
}
static const struct k_task_def run_def = { "autorun", run_entry, 0, s_run, 1024, K_PRIO_LEVELS - 1u };

int autorun_start(void)
{
    k_task_create(&t_run, &run_def);
    if (what == AR_DO_REPORT) k_wd_register(&t_run, REPORT_MS * MS);      /* it never checks in: the watchdog ends a report that hangs */
    rk_kport_wd_start(9u);                       /* before its interrupt is on: it ends a warning left from before the restart */
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;              /* above everything that only masks up to the kernel's level */
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    return what == AR_DO_REPORT;
}
