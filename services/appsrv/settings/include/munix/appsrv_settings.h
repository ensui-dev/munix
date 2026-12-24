/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The system settings for apps (APP_CAP_SETTINGS; munix/svc_settings.h, specs services.md § 7) over
 * services/settings: a key's stored bytes, read and written with the settings service's own checks. The settings'
 * owner still polls and flushes; give the settings lock hooks (struct settings) when it runs in another task.
 */
#ifndef MUNIX_APPSRV_SETTINGS_H
#define MUNIX_APPSRV_SETTINGS_H

#include "munix/appsrv.h"
#include "munix/settings.h"

struct setapp {
    struct appsrv *srv;
    struct settings *set;
    uint32_t (*now_ms)(void);
    void (*changed)(void *ctx, uint16_t key);    /* after a put: apply it outside the store (may be NULL) */
    void *ctx;
};

void setapp_init(struct setapp *a, struct appsrv *srv, struct settings *set, uint32_t (*now_ms)(void),
                 void (*changed)(void *ctx, uint16_t key), void *ctx);

#endif
