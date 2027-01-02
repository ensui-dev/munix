/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The music library's task. See munix/library_task.h. */
#include "munix/library_task.h"
#include "munix/pace.h"
#include "munix/port.h"
#include "config.h"

#define STACK 0x970u                             /* then struct libapp_view, both in the component's buffer */
#define RAM   ((uint8_t *)CFG_BUF_LIBRARY_RAM_BASE)
_Static_assert(STACK + sizeof(struct libapp_view) <= CFG_BUF_LIBRARY_RAM_SIZE, "the library's buffer");

static struct library *lib;                      /* (struct libapp_ops has no context: one per firmware) */

static void *take(volatile uint8_t *stop) { return lend_take(lib->conf->work, stop); }
static void give(void) { lend_back(lib->conf->work); }
static void nap(uint32_t ms) { k_sleep(ms * K_TICKS_PER_MS); }
static uint32_t now_ms(void) { return (uint32_t)(k_now() / K_TICKS_PER_MS); }
static int computer(void) { return lib->conf->computer(); }
static int may_create(void) { return !computer() && !lib->conf->playing() ? LIBAPP_GO : LIBAPP_NO; }
static struct pace *turn;                        /* between may_write's LIBAPP_GO and written() */
static int may_write(void)
{
    if (computer()) return LIBAPP_NO;
    struct pace *p = lib->conf->pace ? lib->conf->pace(lib->app.f.v) : 0;
    if ((!p || (lib->app.at_card && !CFG_LIBRARY_TASK_CARD_BESIDE_MUSIC)) && lib->conf->playing()) return LIBAPP_NO;
    int r = p ? pace_try(p, lib, PACE_WRITE, now_ms()) : PACE_GO;
    if (r != PACE_GO) return r == PACE_NEVER ? LIBAPP_NO : LIBAPP_SOON;
    turn = p;
    return LIBAPP_GO;
}
static void written(void)
{
    if (turn) pace_done(turn, lib);
    turn = 0;
}
/* a file being made or removed can't be left half done: a write that waits for its turn longer than this goes ahead */
#define EACH_MS 1000u
static void each(void *w, int begin)
{
    static const struct pace_time tm = { now_ms, nap, 0 };
    static struct pace_steps s = { .t = &tm, .most_ms = EACH_MS };
    if (begin) s.p = lib->conf->pace ? lib->conf->pace(((const struct fsw *)w)->v) : 0;
    if (s.p) pace_step(&s, begin);
}
static int may_change(const struct k_task *t) { return lib->conf->may_change(t); }
static int cant(unsigned format, uint32_t rate, unsigned ch) { return lib->conf->cant ? lib->conf->cant(format, rate, ch) : 0; }
static int trouble(void) { return lib->conf->trouble ? lib->conf->trouble() : 0; }
static void checker(struct fsw_checker *c, void *room, uint32_t n) { if (lib->conf->checker) lib->conf->checker(c, room, n); }
static void changed(void) { appsrv_signal(lib->conf->srv, APP_EV_LIBRARY); }
static void also(void) { if (lib->also) lib->also(); }

#if CFG_LIBRARY_TASK_TIMES
static struct library_times times;
static uint32_t wrote, sorting;                  /* this turn's: writes; when the first one after the last song came */
static int write(void *ctx, uint32_t lba, uint32_t n, const void *buf)
{
    const struct lib_vol *v = &lib->app.st.vol[0];
    uint32_t t = now_ms();
    if (!sorting && v->to_read && v->read == v->to_read) sorting = t;
    int e = (lib->app.at_card ? lib->conf->card_write : lib->conf->write)(ctx, lba, n, buf);
    t = now_ms() - t;
    if (t > times.write_ms) times.write_ms = t;
    wrote++;
    return e;
}
static uint32_t work(struct library *l)
{
    int idle = l->app.done && !l->app.again;
    uint32_t t = now_ms();
    wrote = sorting = 0;
    uint32_t ms = libapp_work(&l->app);
    if (idle || !l->app.done || l->app.again) return ms;
    uint32_t end = now_ms(), k = port_crit_enter();
    if (wrote) { times.read_ms = end - t; times.sort_ms = sorting ? end - sorting : 0; } else times.look_ms = end - t;
    times.songs = l->app.st.vol[0].songs;
    times.ended++;
    port_crit_exit(k);
    return ms;
}
void library_times(struct library_times *t)
{
    uint32_t k = port_crit_enter();
    *t = times;
    port_crit_exit(k);
    t->stack = lib ? k_stack_unused(&lib->task) : 0;
}
#define WRITE (c->write ? write : 0)
#define CARD_WRITE write
#else
#define work(l) libapp_work(&(l)->app)
#define WRITE c->write
#define CARD_WRITE c->card_write
#endif
static const struct libapp_ops ops = { take, give, nap, computer, may_create, each, may_write, written, may_change, cant, changed, also, trouble, checker };

static void entry(void *arg)
{
    struct library *l = arg;
    for (;;) {
        uint32_t ms = work(l);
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
    libapp_init(&l->app, c->card, c->home, WRITE, (struct libapp_view *)(void *)(RAM + STACK), l->sect, &ops);
    if (c->card_write) libapp_card(&l->app, CARD_WRITE);
    return k_task_create(&l->task, &def) ? 0 : -1;
}

int32_t library_serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct library *l = ctx;
    if (m->w[0] >= LIB_STATUS && m->w[0] <= LIB_SEARCH) return libapp_serve(&l->app, c, m);
    return l->next ? l->next(l->next_ctx, c, m) : SYS_ENOSYS;
}
