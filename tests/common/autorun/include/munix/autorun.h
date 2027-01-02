/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The frame of a test that needs nobody (docs/autorun.md). It starts by itself, saves its log and goes into the USB boot loader, so
 * that the computer can read the log and install the next one. A test that hangs, faults or takes too long ends there too.
 *
 *   munix_entry:   int on = autorun_open("T38", 60000u);    instead of tl_open: 1 = the test's own restart, 0 = a new run
 *                  ... clocks, timers, k_init ...
 *                  if (!autorun_start()) k_task_create(&t_test, &test_def);      (1: only the end of a hung run is left to do)
 *                  rk_kport_wd_start(9u);
 *   the test:      autorun_begin();                         its first entry: battery, charging
 *                  autorun_planned();                       before every restart it makes itself
 *                  autorun_end(ok, "ALL AS EXPECTED");      returns only when there is no USB power
 *   fault handler: autorun_fail(AR_FAULT, pc);
 */
#ifndef MUNIX_AUTORUN_H
#define MUNIX_AUTORUN_H
#include <stdint.h>

enum { AR_RESET, AR_TIME, AR_WATCHDOG, AR_FAULT, AR_SAVE, AR_REASONS };   /* why a run ended before its end */

/* limit_ms: for each start, so a test that restarts itself gets it anew each time */
int autorun_open(const char *image, uint32_t limit_ms);
int autorun_start(void);
void autorun_begin(void);
void autorun_step(uint32_t n);                   /* where it is: a hung run's log names it */
void autorun_planned(void);
void autorun_end(int ok, const char *what);
void __attribute__((noreturn)) autorun_fail(uint32_t why, uint32_t where);

/* ---- what a start does, from what the last one left; no hardware, host-tested ------------------------------------------ */
enum { AR_NONE, AR_RUN, AR_PLANNED, AR_FAILED, AR_ENDING, AR_SAVING_FAILED, AR_SENT, AR_STATES };
enum { AR_DO_NEW, AR_DO_GO_ON, AR_DO_REPORT, AR_DO_LEAVE };
static inline int autorun_decide(uint32_t state, uint32_t *why)
{
    switch (state) {
    case AR_PLANNED: return AR_DO_GO_ON;
    case AR_RUN: *why = AR_RESET; return AR_DO_REPORT;       /* a reset that nobody had announced */
    case AR_FAILED: return AR_DO_REPORT;
    case AR_ENDING: *why = AR_SAVE; return AR_DO_REPORT;     /* stuck while it saved: once more, from a clean start */
    case AR_SAVING_FAILED: return AR_DO_LEAVE;               /* stuck again: without the log */
    default: return AR_DO_NEW;                               /* nothing of ours, or a run that had ended */
    }
}
#endif
