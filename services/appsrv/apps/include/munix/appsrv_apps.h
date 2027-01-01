/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Apps from files for apps (munix/svc_apps.h), and the change-over between the home app and one of them. The requests are
 * served on the folder browser's task, over its volumes and buffers (brapp_more). The change-over is the base's: the task
 * that owns the app's end (munix/apprun.h) asks what comes next, so that the product decides what is shown between.
 *
 *   appsapp_tick(&a, now)              now and then: a home app that was told to leave and doesn't is ended
 *   switch (appsapp_ended(&a, now)) {  after conf.owner_bits
 *   case APPS_NEXT_FILE: if (appsapp_start(&a) == 0) break;    (else home again: it hears APPS_END_NOT_STARTED)
 *   case APPS_NEXT_HOME: apprun_start(run); break;             asked for: not a crash, nothing to say
 *   case APPS_NEXT_AGAIN: ...; apprun_start(run); break;       the home app failed
 *   case APPS_NEXT_STOP: ... }                                 for the third time within a minute
 */
#ifndef MUNIX_APPSRV_APPS_H
#define MUNIX_APPSRV_APPS_H

#include "munix/appsrv_browser.h"
#include "munix/apprun.h"
#include "munix/svc_apps.h"

struct appsapp {
    struct brapp *b;
    struct apprun *run;
    uint32_t allow;                              /* MAPP_P_* an app from a file may ask for */
    uint32_t (*ms)(void);
    appsrv_fn next;                              /* requests that aren't ours */
    void *next_ctx;
    struct app_item item;                        /* the one to start, that runs, or that ran last */
    uint32_t listed[APPS_MAX];                   /* where the last list's files begin: only those are opened */
    uint32_t nlisted;
    uint32_t t_open;
    volatile uint8_t want;                       /* the home app has been told to leave for it */
    uint8_t file;                                /* the app that runs is a file's */
    uint8_t end;                                 /* APPS_END_*, until it is asked for */
    int32_t code;
};

/* after brapp_init and every brapp_more that doesn't pass requests on (the theme files'); *a is cleared. allow without
   MAPP_P_PLAYER, _SETTINGS, _SYSTEM: those are the system's own apps' (munix/mapp.h) */
void appsapp_init(struct appsapp *a, struct brapp *b, struct apprun *run, uint32_t allow, uint32_t (*ms)(void));

enum { APPS_NEXT_HOME, APPS_NEXT_FILE, APPS_NEXT_AGAIN, APPS_NEXT_STOP };
int appsapp_ended(struct appsapp *a, uint32_t t_ms);
int appsapp_start(struct appsapp *a);            /* 0 = the file's app runs */
void appsapp_tick(struct appsapp *a, uint32_t t_ms);
int appsapp_leave(struct appsapp *a);            /* the system's key for home: 1 = a file's app runs and is being ended */

#endif
