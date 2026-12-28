/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include <stdio.h>
#include <string.h>
#include "munix/hooks.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)
static char order[32];
static int ticks[3], stops, busy_left;
static uint32_t seen;
static void tick(void *c, uint32_t t) { ticks[(int)(intptr_t)c]++; seen = t; }
static void st(void *c) { strcat(order, c ? "b" : "a"); }
static void stop(void *c) { (void)c; stops++; }
static int offs, set_n;
static uint16_t set_key;
static int keep_n;
static void keep(void *c) { (void)c; keep_n++; }
static int card_n, card_in = -1;
static void card(void *c, int in) { (void)c; card_n++; card_in = in; }
static void setting(void *c, uint16_t k) { (void)c; set_n++; set_key = k; }
static void off(void *c) { (void)c; offs++; }
static int busy(void *c) { (void)c; return busy_left > 0 && busy_left--; }

int main(void)
{
    hooks_run(5); hooks_status(); CHECK(!hooks_busy());             /* nothing added */
    static struct svc_hook a = { .tick = tick, .status = st, .ctx = (void *)0, .every_ms = 500 };
    static struct svc_hook b = { .tick = tick, .status = st, .stopping = stop, .busy = busy, .off = off, .setting = setting, .card = card, .keep = keep, .ctx = (void *)1 };
    static struct svc_hook n = { .every_ms = 1 };                   /* no functions at all */
    a.last_ms = 0xFFFFFF00u;                                        /* the clock wraps between two ticks */
    hooks_add(&a); hooks_add(&n); hooks_add(&b); hooks_add(&a); hooks_add(&b);
    hooks_run(0xFFFFFFF0u); CHECK(ticks[0] == 0 && ticks[1] == 1);
    hooks_run(0xFFFFFF00u + 499u); CHECK(ticks[0] == 0 && ticks[1] == 2);
    hooks_run(0xFFFFFF00u + 500u); CHECK(ticks[0] == 1 && ticks[1] == 3 && seen == 0xFFFFFF00u + 500u);
    hooks_run(0xFFFFFF00u + 999u); CHECK(ticks[0] == 1);
    hooks_run(0xFFFFFF00u + 1000u); CHECK(ticks[0] == 2);
    hooks_status(); CHECK(!strcmp(order, "ab"));                    /* in order, each once */
    busy_left = 2;
    hooks_stopping(); hooks_stopping(); CHECK(stops == 1);
    CHECK(hooks_busy() && hooks_busy() && !hooks_busy());
    int t1 = ticks[1]; hooks_run(5000); CHECK(ticks[1] == t1);      /* no tick once it stops */
    CHECK(!set_n); hooks_setting(0x0123); CHECK(set_n == 1 && set_key == 0x0123);
    CHECK(!keep_n); hooks_keep(); CHECK(keep_n == 1);
    CHECK(!card_n); hooks_card(1); CHECK(card_n == 1 && card_in == 1); hooks_card(0); CHECK(card_n == 2 && !card_in);
    CHECK(!offs); hooks_off(); CHECK(offs == 1);
    printf(fails ? "HOOKS FAIL %d\n" : "HOOKS OK\n", fails);
    return fails != 0;
}
