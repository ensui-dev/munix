/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The system for apps (APP_CAP_SYSTEM; munix/svc_system.h, specs services.md § 8-9): the status page the system
 * rewrites (sysapp_update) with battery, USB and screen state, the power-off and screen-policy requests (handed to
 * the system's callbacks), and the kept state: up to SYSI_STATE_MAX bytes an app leaves for its next start (the UI
 * app restarted after a crash lands where it was). The state is kept per app id, one app at a time, in RAM.
 */
#ifndef MUNIX_APPSRV_SYSTEM_H
#define MUNIX_APPSRV_SYSTEM_H

#include "munix/appsrv.h"
#include "munix/svc_system.h"

struct sysapp_now { uint16_t battery_mv; uint8_t battery_pct, charging, low, usb, screen_on; uint32_t uptime_s;
                    uint32_t read_errs; uint8_t resume_in_s; };

struct sysapp {
    struct appsrv *srv;
    struct sys_status page;
    struct sysapp_now last;
    void (*power_off)(void *ctx, int loader);    /* loader: 1 = SYSI_LOADER */
    void (*policy)(void *ctx, uint32_t screen_off_s, uint32_t backlight_pct);
    void (*stay_paused)(void *ctx);              /* NULL or set after sysapp_init (SYSI_STAY_PAUSED) */
    void (*light_try)(void *ctx, uint32_t backlight_pct, uint32_t ms, int keep);   /* the same (SYSI_LIGHT_TRY).
                                                    ms 0: no more; keep: to be saved, -1 nothing */
    int32_t (*more)(const struct appsrv_caller *c, k_msg_t *m);    /* NULL or set after sysapp_init: requests from 32 on,
                                                    a part's (munix/svc_bt.h) */
    void *ctx;
    uint32_t app_id;                             /* hash of the running app's id (sysapp_app) */
    uint32_t kept_id;
    uint16_t kept_len;
    uint8_t kept[SYSI_STATE_MAX];
};

void sysapp_init(struct sysapp *a, struct appsrv *srv, void (*power_off)(void *ctx, int loader),
                 void (*policy)(void *ctx, uint32_t screen_off_s, uint32_t backlight_pct), void *ctx);
/* the launcher: the app now running (its MAPP id); its kept state is offered to it, another's
   isn't, and waits until that app is back */
void sysapp_app(struct sysapp *a, const char *id, unsigned idlen);
void sysapp_update(struct sysapp *a, const struct sysapp_now *now);
/* a part of the image says that it is there (SYSI_CAN_*): after sysapp_init, before the first app starts */
void sysapp_can(struct sysapp *a, uint32_t can);
/* for the page, once, after sysapp_init: the kernel's version, the product's name ("" or 0: none), its version and its variation (the same) */
void sysapp_versions(struct sysapp *a, const char *kernel, const char *name, const char *product, const char *variation);

#endif
