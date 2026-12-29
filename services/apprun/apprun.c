/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* One app at a time from the slot's store or a file. See munix/apprun.h. */
#include "munix/apprun.h"
#include "munix/sysno.h"
#include "munix/ksys.h"

/* a line for the log: text, then numbers */
struct text { char s[50]; uint32_t n; };
static void put(struct text *l, const char *s) { while (*s && l->n < sizeof l->s - 1u) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void dec(struct text *l, uint32_t v)
{
    char b[11];
    int i = 10;
    b[10] = 0;
    do b[--i] = (char)('0' + v % 10u); while (v /= 10u);
    put(l, b + i);
}
static void hex(struct text *l, uint32_t v)
{
    char b[9];
    for (int i = 7; i >= 0; i--, v >>= 4) b[i] = "0123456789ABCDEF"[v & 15u];
    b[8] = 0;
    put(l, b);
}
static const char busy[] = "APP: A SERVICE STILL WORKS FOR THE LAST";
static int no(const struct apprun *r, const char *why) { r->conf->log(why); return -1; }

/* what lies in the arena (got bytes): checked, laid out, started */
static int go(struct apprun *r, k_time_t t0, uint32_t got, unsigned how, uint32_t allow, struct app_image *img)
{
    const struct apprun_conf *c = r->conf;
    int e = app_place_ex(c->arena, c->arena_size, got, SYS_ABI_VERSION, img, how | APP_PLACE_GUARD(c->guard));
    r->load_us = (uint32_t)((k_now() - t0) / K_TICKS_PER_US);
    struct text l = { .n = 0 };
    if (e != APP_LOAD_OK) {
        put(&l, "APP REFUSED: ");
        put(&l, app_load_error(e));
        return no(r, l.s);
    }
    if (img->h.perms & ~allow) return no(r, "APP REFUSED: ASKS FOR TOO MUCH");
    put(&l, "APP "); dec(&l, got); put(&l, " B READ + PLACED IN "); dec(&l, r->load_us); put(&l, " US");
    c->log(l.s);
    img->start->win_w = c->w;
    img->start->win_h = c->h;
    img->start->perms = img->h.perms;
    r->perms = img->h.perms;
    const struct k_task_def td = { .name = "app", .entry = (void (*)(void *))img->entry, .arg = img->start,
                                   .stack = img->stack, .stack_words = img->stack_words, .prio = c->prio };
    const struct k_user_def u = { .region_base = img->region_base, .region_size = img->region_size, .owner = c->owner,
                                  .owner_bits = c->owner_bits, .guard = c->guard };
    if (c->clear) c->clear();
    if (!k_task_create_user(&r->task, &td, &u)) return no(r, "APP: NO TASK");
    uint32_t g = c->started(img, &r->task);
    r->running = 1;
    l.n = 0;
    put(&l, "APP STARTED, GRANTED "); hex(&l, g);
    c->log(l.s);
    return 0;
}

int apprun_start(struct apprun *r)
{
    const struct apprun_conf *c = r->conf;
    k_time_t t0 = k_now();
    struct res_blob b;
    if (r->running) return no(r, "APP: RUNS ALREADY");
    if (c->served && c->served()) return no(r, busy);
    if (!c->files || res_find(c->files, c->name, &b, c->sect)) return no(r, "APP: NOT IN THE SLOT");
    int32_t got = res_load(c->files, &b, c->arena, c->arena_size);     /* straight into the arena: no other copy */
    if (got < 0) return no(r, got == RES_ESIZE ? "APP TOO BIG" : "APP: READ ERROR");
    const struct mapp_header *h = c->arena;
    unsigned how = 0;
    if (r->seen.ok && r->seen.lba == b.lba && r->seen.size == b.size && r->seen.crc == b.crc && (uint32_t)got >= sizeof *h &&
        !__builtin_memcmp(h->sha256, r->seen.sha, sizeof r->seen.sha)) {
        if (res_verify(&b, c->arena)) return no(r, "APP: CRC MISMATCH");
        how = APP_PLACE_TRUSTED;                 /* these bytes are the ones hashed at this boot's first start */
    }
    struct app_image img;
    img.start = 0;                               /* set when its bytes were found good */
    int e = go(r, t0, (uint32_t)got, how, 0xFFFFFFFFu, &img);
    if (!how && img.start) {
        r->seen.lba = b.lba;
        r->seen.size = b.size;
        r->seen.crc = b.crc;
        __builtin_memcpy(r->seen.sha, img.h.sha256, sizeof r->seen.sha);
        r->seen.ok = 1;
    }
    return e;
}

int apprun_start_from(struct apprun *r, const struct apprun_src *s)
{
    k_time_t t0 = k_now();
    struct app_image img;
    if (r->running) return no(r, "APP: RUNS ALREADY");
    if (r->conf->served && r->conf->served()) return no(r, busy);
    int32_t got = s->load(s->ctx, r->conf->arena, r->conf->arena_size);
    if (got < 0) return no(r, "APP: READ ERROR");
    return go(r, t0, (uint32_t)got, 0, s->allow, &img);
}

const char *apprun_why(const struct apprun *r)
{
    static const char *const n[] = { "-", "EXIT", "FAULT", "STACK", "KILLED", "SYSCALL", "GUARD" };
    return r->task.death < sizeof n / sizeof n[0] ? n[r->task.death] : "?";
}

void apprun_closed(struct apprun *r)
{
    r->running = 0;
    k_cap_revoke_all(&r->task);
    struct text l = { .n = 0 };
    put(&l, "APP END: ");
    put(&l, apprun_why(r));
    if (r->task.death == K_DEATH_FAULT) { put(&l, " PC "); hex(&l, (uint32_t)r->task.fault_pc); }
    r->conf->log(l.s);
    for (uint32_t i = 0; r->conf->served && r->conf->served() && i < APPRUN_SERVED_MS; i++) {
        k_wd_checkin();
        k_sleep(K_TICKS_PER_MS);
    }
}

int apprun_ended(struct apprun *r, uint32_t t)
{
    apprun_closed(r);
    r->ends[r->nends % 3u] = t;
    r->nends++;
    if (r->conf->served && r->conf->served()) { r->conf->log(busy); return APPRUN_STOP; }
    if (r->nends < 3u || t - r->ends[r->nends % 3u] >= 60000u) return APPRUN_AGAIN;
    r->conf->log("APP: 3 ENDS IN 60 S");
    return APPRUN_STOP;
}

int apprun_kill(struct apprun *r) { return r->running ? k_task_kill(&r->task) : K_OK; }
