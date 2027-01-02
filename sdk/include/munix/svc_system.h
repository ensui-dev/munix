/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The system service for apps (since app ABI 1.3, permission MAPP_P_SYSTEM, capability APP_CAP_SYSTEM; specs services.md
 * § 8): battery, USB and screen state on a status page, the power-off path, the screen policy, and a small state blob
 * the base keeps across the app's restarts (the UI app's screen and selection after a crash).
 */
#ifndef MUNIX_SVC_SYSTEM_H
#define MUNIX_SVC_SYSTEM_H

#include <stddef.h>
#include <stdint.h>
#include "munix/app.h"

enum {
    SYSI_STATUS = 1,    /* -> w1 = status page, w2 = its size, w3 = SYSI_STATUS_VERSION */
    SYSI_POWER_OFF = 2, /* settings flushed, the player's resume point saved, then off (no reply); SYS_ENOSYS without
                           SYSI_CAN_POWER_OFF in the page's can */
    SYSI_POLICY = 3,    /* w1 = screen off after (s, 0 = never), w2 = backlight (1-100 %; not 0, SYS_EINVAL: no dark
                           screen is ever saved): applied and saved */
    SYSI_STATE_SAVE = 4,/* w1 = data, w2 = length (<= SYSI_STATE_MAX): kept in RAM for this app id's next start */
    SYSI_STATE_LOAD = 5,/* w1 = buffer, w2 = its size -> w1 = the length kept (0: none) */
    SYSI_STAY_PAUSED = 6,/* ends the pause that would go on by itself (resume_in_s): the music stays paused. Nothing to end:
                           APP_OK. An older system: SYS_EINVAL */
    SYSI_LIGHT_TRY = 7, /* w1 = backlight (0-100 %, 0 is dark), w2 = ms, SYSI_TRY_MAX at most: shown for that long and
                           not saved, then the saved one comes back by itself, also when the app is gone or the screen was
                           switched off meanwhile. For a value its user may not be able to read: ask, and keep it with
                           SYSI_POLICY, which ends the try. w2 = 0: ends it now. Asked again: the new value and time.
                           w3 = 0, or percent (1-100) + 1: that is what comes back, saved in the same step (its light
                           doesn't show in between). An older system: SYS_EINVAL */
    SYSI_LOADER = 8,    /* as SYSI_POWER_OFF, but the player restarts into its boot loader, for a computer that installs something
                           (no reply). Only while a computer uses the player (usb == SYSI_USB_PC in the page), else SYS_EINVAL; the
                           cable gone by then: a plain restart. SYS_ENOSYS without SYSI_CAN_LOADER in the page's can */
};
#define SYSI_TRY_MAX 60000u
#define SYSI_STATE_MAX 256u
enum { SYSI_USB_NONE = 0, SYSI_USB_CHARGER, SYSI_USB_PC };
#define SYSI_STATUS_VERSION 1u
#define SYSI_CAN_POWER_OFF 1u
#define SYSI_CAN_EQ        2u           /* the image has the EQ; without it (or on an older system): show nothing of it */
#define SYSI_CAN_APPS      8u           /* apps from the card can be listed and opened (munix/svc_apps.h) */
#define SYSI_CAN_BT        16u          /* music can be heard over Bluetooth (munix/svc_bt.h) */
#define SYSI_CAN_LOADER    32u          /* SYSI_LOADER */
#define SYSI_CAN_FAVS      4u           /* the image has favourites, whether or not they can be kept in this run */
struct sys_status {
    volatile uint32_t seq;              /* odd while the system writes the page */
    uint16_t size, version;
    uint16_t c_battery, c_usb, c_screen, c_low;   /* change counters */
    uint16_t battery_mv;
    uint8_t battery_pct, charging, low, usb, screen_on, pad;
    uint32_t uptime_s;
    /* appended 2026-12-24 (still version 1: fields are only ever appended; size says which are there) */
    char kernel[16], product[16];       /* the versions, NUL-terminated, cut after 15 characters: see kernel_version */
    uint32_t read_errs;                 /* storage read errors since boot (both devices) */
    uint32_t can;                       /* SYSI_CAN_*: what this image can do; fixed from the start (appended 2026-12-26) */
    uint8_t resume_in_s, pad3[3];       /* USB power arrived while music played: the output is silent for some seconds, so
                                           the system paused it and goes on by itself in this many seconds (0: no such
                                           pause). Play or another song in that time changes what plays then, not when.
                                           c_usb moves with it (appended 2026-12-27) */
    char name[16];                      /* the firmware's own name ([product] title), NUL-terminated; "" without one: show
                                           its version alone. The kernel's name is MUNIX (appended 2026-12-28) */
    uint8_t light, pad4[3];             /* the brightness that shows now, in percent: on trial or not, 0 dark (no event of
                                           its own; appended 2026-12-28) */
    char kernel_version[32], product_version[32];   /* the versions whole (SemVer, D-052), NUL-terminated (appended 2027-01-02) */
    char variation[16];                 /* what sets this image of the firmware apart from its others ([product] variation), such as "Japanese",
                                           NUL-terminated; "" for the usual one (appended 2027-01-02) */
};
#define SYSI_STATUS_HAS(page_size, field) ((page_size) >= offsetof(struct sys_status, field) + sizeof(((struct sys_status *)0)->field))

#if !defined(__wasm__)
static inline const volatile struct sys_status *sysi_status_page(void)
{
    sys_msg m = { { SYSI_STATUS, 0, 0, 0, 0, 0 } };
    if (app_req(APP_CAP_SYSTEM, &m) != APP_OK || m.w[3] != SYSI_STATUS_VERSION)
        return 0;
    return (const volatile struct sys_status *)(uintptr_t)m.w[1];
}
static inline int32_t sysi_stay_paused(void)
{
    sys_msg m = { { SYSI_STAY_PAUSED, 0, 0, 0, 0, 0 } };
    return app_req(APP_CAP_SYSTEM, &m);
}
static inline int32_t sysi_state_save(const void *d, uint32_t len)
{
    sys_msg m = { { SYSI_STATE_SAVE, (uint32_t)(uintptr_t)d, len, 0, 0, 0 } };
    return app_req(APP_CAP_SYSTEM, &m);
}
static inline int32_t sysi_state_load(void *buf, uint32_t size)
{
    sys_msg m = { { SYSI_STATE_LOAD, (uint32_t)(uintptr_t)buf, size, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_SYSTEM, &m);
    return r != APP_OK ? r : (int32_t)m.w[1];
}
#endif
#endif
