/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The system settings for apps. See munix/appsrv_settings.h. */
#include <stdint.h>
#include "munix/appsrv_settings.h"
#include "munix/svc_settings.h"

_Static_assert(SET_VALUE_MAX >= SET_VALUE_BYTES, "the app's limit holds every value");

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct setapp *a = ctx;
    uint32_t key = m->w[1], len = m->w[3];
    uint8_t b[SET_VALUE_BYTES];
    if (key < SET_KEY_SYS_FIRST || key > SET_KEY_SYS_LAST) return SYS_EINVAL;
    if (!appsrv_range(c, m->w[2], len)) return SYS_EFAULT;
    if (m->w[0] == SET_GET) {
        int n = settings_get_key(a->set, (uint16_t)key, b, sizeof b);
        if (n == SET_EKEY) n = 0;                /* not a key of this system: unset */
        if (n < 0) return SYS_EINVAL;
        if ((uint32_t)n > len) return SYS_EINVAL;
        uint8_t *out = (uint8_t *)(uintptr_t)m->w[2];
        for (int i = 0; i < n; i++) out[i] = b[i];
        m->w[1] = (uint32_t)n;
        return APP_OK;
    }
    if (m->w[0] == SET_PUT) {
        if (len > sizeof b) return SYS_EINVAL;
        const uint8_t *in = (const uint8_t *)(uintptr_t)m->w[2];
        for (uint32_t i = 0; i < len; i++) b[i] = in[i];   /* copied first: the app may change it meanwhile */
        int r = settings_put_key(a->set, (uint16_t)key, b, len, a->now_ms ? a->now_ms() : 0u);
        if (r) return SYS_EINVAL;
        if (a->changed) a->changed(a->ctx, (uint16_t)key);
        return APP_OK;
    }
    return SYS_EINVAL;
}

void setapp_init(struct setapp *a, struct appsrv *srv, struct settings *set, uint32_t (*now_ms)(void),
                 void (*changed)(void *ctx, uint16_t key), void *ctx)
{
    a->srv = srv;
    a->set = set;
    a->now_ms = now_ms;
    a->changed = changed;
    a->ctx = ctx;
    appsrv_add(srv, APP_CAP_SETTINGS, serve, a);
}
