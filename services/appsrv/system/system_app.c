/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The system for apps. See munix/appsrv_system.h. */
#include <stdint.h>
#include "munix/appsrv_system.h"

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct sysapp *a = ctx;
    switch (m->w[0]) {
    case SYSI_STATUS:
        m->w[1] = (uint32_t)(uintptr_t)&a->page;
        m->w[2] = sizeof a->page;
        m->w[3] = SYSI_STATUS_VERSION;
        return APP_OK;
    case SYSI_POWER_OFF:
        if (!a->power_off) return SYS_ENOSYS;
        a->power_off(a->ctx, 0);
        return APP_OK;
    case SYSI_LOADER:
        if (!(a->page.can & SYSI_CAN_LOADER)) return SYS_ENOSYS;
        if (a->page.usb != SYSI_USB_PC) return SYS_EINVAL;
        a->power_off(a->ctx, 1);
        return APP_OK;
    case SYSI_POLICY:
        if (!m->w[2] || m->w[2] > 100u) return SYS_EINVAL;  /* it is saved: never 0 */
        if (!a->policy) return SYS_ENOSYS;
        a->policy(a->ctx, m->w[1], m->w[2]);
        return APP_OK;
    case SYSI_LIGHT_TRY:
        if (m->w[1] > 100u || m->w[2] > SYSI_TRY_MAX || m->w[3] > 101u || m->w[3] == 1u) return SYS_EINVAL;
        if (!a->light_try) return SYS_ENOSYS;
        a->light_try(a->ctx, m->w[1], m->w[2], (int)m->w[3] - 1);
        return APP_OK;
    case SYSI_STAY_PAUSED:
        if (!a->stay_paused) return SYS_ENOSYS;
        a->stay_paused(a->ctx);
        return APP_OK;
    case SYSI_STATE_SAVE: {
        uint32_t n = m->w[2];
        if (n > SYSI_STATE_MAX) return SYS_EINVAL;
        if (!appsrv_range(c, m->w[1], n)) return SYS_EFAULT;
        const uint8_t *s = (const uint8_t *)(uintptr_t)m->w[1];
        for (uint32_t i = 0; i < n; i++) a->kept[i] = s[i];
        a->kept_len = (uint16_t)n;
        a->kept_id = a->app_id;
        return APP_OK;
    }
    case SYSI_STATE_LOAD: {
        uint32_t n = a->kept_id == a->app_id ? a->kept_len : 0u;
        if (n > m->w[2]) return SYS_EINVAL;
        if (!appsrv_range(c, m->w[1], m->w[2])) return SYS_EFAULT;
        uint8_t *d = (uint8_t *)(uintptr_t)m->w[1];
        for (uint32_t i = 0; i < n; i++) d[i] = a->kept[i];
        m->w[1] = n;
        return APP_OK;
    }
    default:
        return m->w[0] >= 32u && a->more ? a->more(c, m) : SYS_EINVAL;
    }
}

void sysapp_init(struct sysapp *a, struct appsrv *srv, void (*power_off)(void *ctx, int loader),
                 void (*policy)(void *ctx, uint32_t screen_off_s, uint32_t backlight_pct), void *ctx)
{
    uint8_t *p = (uint8_t *)a;
    for (unsigned i = 0; i < sizeof *a; i++) p[i] = 0;
    a->srv = srv;
    a->power_off = power_off;
    a->policy = policy;
    a->ctx = ctx;
    a->page.size = (uint16_t)sizeof a->page;
    a->page.version = SYSI_STATUS_VERSION;
    a->page.can = power_off ? SYSI_CAN_POWER_OFF : 0u;
    appsrv_add(srv, APP_CAP_SYSTEM, serve, a);
}

void sysapp_can(struct sysapp *a, uint32_t can) { a->page.can |= can; }

void sysapp_app(struct sysapp *a, const char *id, unsigned idlen)
{
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < idlen && id[i]; i++) h = (h ^ (uint8_t)id[i]) * 16777619u;
    a->app_id = h ? h : 1u;
}

static void text(char *d, unsigned n, const char *s)
{
    unsigned i = 0;
    for (; s && s[i] && i < n - 1u; i++) d[i] = s[i];
    d[i] = 0;
}
void sysapp_versions(struct sysapp *a, const char *kernel, const char *name, const char *product, const char *variation)
{
    text(a->page.kernel, sizeof a->page.kernel, kernel);
    text(a->page.name, sizeof a->page.name, name);
    text(a->page.product, sizeof a->page.product, product);
    text(a->page.kernel_version, sizeof a->page.kernel_version, kernel);
    text(a->page.product_version, sizeof a->page.product_version, product);
    text(a->page.variation, sizeof a->page.variation, variation);
}

void sysapp_update(struct sysapp *a, const struct sysapp_now *n)
{
    struct sys_status *g = &a->page;
    const struct sysapp_now *o = &a->last;
    int news = 0;
    g->seq++;
    __asm volatile("" ::: "memory");
    if (n->battery_pct != o->battery_pct || n->charging != o->charging) { g->c_battery++; news = 1; }
    if (n->usb != o->usb || n->resume_in_s != o->resume_in_s) { g->c_usb++; news = 1; }
    if (n->screen_on != o->screen_on) { g->c_screen++; news = 1; }
    if (n->low != o->low) { g->c_low++; news = 1; }
    g->battery_mv = n->battery_mv;
    g->battery_pct = n->battery_pct;
    g->charging = n->charging;
    g->low = n->low;
    g->usb = n->usb;
    g->screen_on = n->screen_on;
    g->uptime_s = n->uptime_s;
    g->read_errs = n->read_errs;
    g->resume_in_s = n->resume_in_s;
    __asm volatile("" ::: "memory");
    g->seq++;
    a->last = *n;
    if (news) appsrv_signal(a->srv, APP_EV_SYSTEM);
}
