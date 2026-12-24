/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The system settings for apps (app ABI 1.3, permission MAPP_P_SETTINGS, capability APP_CAP_SETTINGS; specs
 * services.md § 7). Keys 0x0100-0x0FFF are the system's (storage.md § Settings keys); a value is at most
 * SET_VALUE_MAX bytes. A put is stored by the settings service's write policy (quiet time, minimum gap), not at once.
 */
#ifndef MUNIX_SVC_SETTINGS_H
#define MUNIX_SVC_SETTINGS_H

#include <stdint.h>
#include "munix/app.h"

enum {
    SET_GET = 1,        /* w1 = key, w2 = buffer, w3 = its size -> w1 = the value's length (0: unset) */
    SET_PUT = 2,        /* w1 = key, w2 = value, w3 = length */
};
#define SET_VALUE_MAX 96u                /* the longest value: the EQ (4 + 10 x 9 bytes) */
#define SET_KEY_SYS_FIRST 0x0100u
#define SET_KEY_SYS_LAST  0x0FFFu

#if !defined(__wasm__)
static inline int32_t set_get(uint32_t key, void *buf, uint32_t size)
{
    sys_msg m = { { SET_GET, key, (uint32_t)(uintptr_t)buf, size, 0, 0 } };
    int32_t r = app_req(APP_CAP_SETTINGS, &m);
    return r != APP_OK ? r : (int32_t)m.w[1];
}
static inline int32_t set_put(uint32_t key, const void *val, uint32_t len)
{
    sys_msg m = { { SET_PUT, key, (uint32_t)(uintptr_t)val, len, 0, 0 } };
    return app_req(APP_CAP_SETTINGS, &m);
}
#endif
#endif
