/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What apps keep: munix/appsrv_data.h */
#include "munix/appsrv_data.h"
#include "munix/crc32.h"
#include "munix/piece.h"

#define WAIT_MS 2000u                            /* for the memory. With the card's own time it stays below what apprun waits for a service */
#define BARRIER() __asm volatile("" ::: "memory")       /* one core: the order of the writes is enough */
#define EACH_MS 200u                             /* a write waits for its turn beside the music at most this long */

static uint32_t ms(void) { return (uint32_t)(k_now() / K_TICKS_PER_MS); }
static void nap(uint32_t t) { k_sleep(t * K_TICKS_PER_MS); }

static int32_t said(int e)
{
    switch (e) {
    case AD_OK: return 0;
    case AD_NONE: return APP_DATA_ENONE;
    case AD_OTHER: return APP_DATA_EOTHER;
    case AD_FULL: case FSW_ENOSPC: case FSW_EPIECES: case FSW_EDIRFULL: return APP_DATA_EFULL;
    case FSW_EPARAM: return APP_DATA_ELARGE;
    default: return APP_DATA_ECARD;
    }
}

static int same(const struct appdata_who *a, const struct appdata_who *b) { return !__builtin_memcmp(a, b, sizeof *a); }

/* one load or save, up to wait_ms for the memory: 0 or bytes, or an APP_DATA_E*. held: what is saved is the held one */
static int32_t work(struct datasrv *d, int save, int held, const struct appdata_who *who, void *at, uint32_t n, uint32_t wait_ms)
{
    static const struct appdata_calls calls = APPDATA_CALLS;
    static const struct pace_time tm = { ms, nap, 0 };
    struct datasrv_held *h = d->held;
    uint32_t got = 0, t0 = ms();
    int32_t r = APP_DATA_ECARD;
    int e;
    volatile uint8_t stop;
    uint8_t *w;
    while (!(w = lend_take(d->work, &stop))) {
        if (ms() - t0 >= wait_ms) return APP_DATA_ELATER;
        lend_ask(d->work);
        nap(5);
    }
    struct appdata_work *k = (struct appdata_work *)(void *)w;
    const struct piece *p = piece_load(d->files, DATASRV_PIECE, w + (DATASRV_WORK - DATASRV_CODE), DATASRV_CODE, 2);
    if (p && (!held || h->n)) {
        struct pace_steps s = { .t = &tm, .most_ms = EACH_MS, .p = d->pace ? d->pace(d->card) : 0 };
        const struct appdata a = { &calls, d->card, d->write, k, held ? h->yes : d->yes };
        __builtin_memset(&k->w, 0, sizeof k->w);
        if (s.p) { k->w.turn = pace_step; k->w.turn_ctx = &s; }
        if (save) e = PIECE_FN(p, 1, int (*)(const struct appdata *, const struct appdata_who *, const void *, uint32_t))(&a, who, at, n);
        else e = PIECE_FN(p, 0, int (*)(const struct appdata *, const struct appdata_who *, void *, uint32_t, uint32_t *))(&a, who, at, n, &got);
        r = e == AD_OK ? (int32_t)got : said(e);
        if (save && h && h->n && (held || (!r && same(&h->who, who)))) h->n = 0;       /* written, or it can't be, or a newer one is there */
    }
    lend_back(d->work);
    return r;
}

/* the card can't be written to beside the music: a small record waits here */
static int32_t hold(struct datasrv *d, const void *at, uint32_t n)
{
    struct datasrv_held *h = d->held;
    if (!h || n > sizeof h->data || !n || h->busy || (h->n && !same(&h->who, d->who))) return APP_DATA_ELATER;
    h->n = 0;
    __builtin_memcpy(h->data, at, n);
    h->who = *d->who;
    h->serial = d->card->serial;
    h->yes = d->yes;
    BARRIER();
    h->n = n;
    return APP_DATA_HELD;
}

static int ready(const struct datasrv *d) { return !d->computer() && fs_state(d->card) == FS_READY; }

int datasrv_waits(const struct datasrv *d) { return d->held && d->held->n && ready(d) && d->card->serial == d->held->serial; }

void datasrv_flush(struct datasrv *d)
{
    if (!datasrv_waits(d) || (d->playing && d->playing())) return;
    struct datasrv_held *h = d->held;
    h->busy = 1;                                 /* (the record stays as it is from here on) */
    BARRIER();
    if (h->n) (void)work(d, 1, 1, &h->who, h->data, h->n, 0);
    h->busy = 0;
}

int32_t datasrv_serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct datasrv *d = ctx;
    const struct datasrv_held *h = d->held;
    uint32_t at = m->w[1], n = m->w[2];
    void *p = (void *)(uintptr_t)at;
    int save = m->w[0] == APP_DATA_SAVE;
    if (!save && m->w[0] != APP_DATA_LOAD) return SYS_ENOSYS;
    if (!save && n > APPDATA_MAX) n = APPDATA_MAX;
    if (n > APPDATA_MAX) { m->w[1] = (uint32_t)APP_DATA_ELARGE; return APP_OK; }
    if (!appsrv_range(c, at, n)) return SYS_EFAULT;
    if (!d->who->id[0]) return SYS_ESTATE;
    int32_t r = APP_DATA_ECARD;
    if (ready(d)) {
        uint32_t has = h ? h->n : 0;
        if (save) r = d->playing && d->playing() ? hold(d, p, n) : work(d, 1, 0, d->who, p, n, WAIT_MS);
        else if (has && h->serial == d->card->serial && same(&h->who, d->who)) {
            r = has > n ? APP_DATA_ELARGE : (int32_t)has;
            if (r > 0) __builtin_memcpy(p, h->data, has);
        } else r = work(d, 0, 0, d->who, p, n, WAIT_MS);
    }
    m->w[1] = (uint32_t)r;
    return APP_OK;
}
