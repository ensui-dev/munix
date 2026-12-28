/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The music library's task. See munix/library_task.h. */
#include "munix/library_task.h"
#include "config.h"

#define STACK 0x770u                             /* then struct libapp_view, both in the component's buffer */
#define RAM   ((uint8_t *)CFG_BUF_LIBRARY_RAM_BASE)
_Static_assert(STACK + sizeof(struct libapp_view) <= CFG_BUF_LIBRARY_RAM_SIZE, "the library's buffer");

static struct library *lib;                      /* (struct libapp_ops has no context: one per firmware) */

static void *take(volatile uint8_t *stop) { return lend_take(lib->conf->work, stop); }
static void give(void) { lend_back(lib->conf->work); }
static void nap(uint32_t ms) { k_sleep(ms * K_TICKS_PER_MS); }
static uint32_t now_ms(void) { return (uint32_t)(k_now() / K_TICKS_PER_MS); }
static int computer(void) { return lib->conf->computer(); }
static int playing(void) { return lib->conf->load() != LIBRARY_QUIET; }
static int may_write(int create)
{
    int load = lib->conf->load();
    return !computer() && (load == LIBRARY_QUIET || (load == LIBRARY_LIGHT && !create));
}
static int may_change(const struct k_task *t) { return lib->conf->may_change(t); }
static int cant(unsigned format, uint32_t rate, unsigned ch) { return lib->conf->cant ? lib->conf->cant(format, rate, ch) : 0; }
static void changed(void) { appsrv_signal(lib->conf->srv, APP_EV_LIBRARY); }
static void also(void) { if (lib->also) lib->also(); }
static const struct libapp_ops ops = { take, give, nap, now_ms, computer, may_write, playing, may_change, cant, changed, also };

static void entry(void *arg)
{
    struct library *l = arg;
    for (;;) {
        uint32_t ms = libapp_work(&l->app);
        also();
        nap(ms);
    }
}

int library_start(struct library *l, const struct library_conf *c)
{
    if (c->work->bytes < LIBAPP_WORK) return -1;
    const struct k_task_def def = { "lib", entry, l, (uint32_t *)(void *)RAM, STACK / 4u, c->prio };
    lib = l;
    l->conf = c;
    libapp_init(&l->app, c->card, c->home, c->write, (struct libapp_view *)(void *)(RAM + STACK), l->sect, &ops);
    return k_task_create(&l->task, &def) ? 0 : -1;
}

int32_t library_serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct library *l = ctx;
    if (m->w[0] >= LIB_STATUS && m->w[0] <= LIB_UPDATE) return libapp_serve(&l->app, c, m);
    return l->next ? l->next(l->next_ctx, c, m) : SYS_ENOSYS;
}
