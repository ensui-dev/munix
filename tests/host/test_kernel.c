/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host unit tests for the kernel core (kernel/src) on the fake port.
 * Built and run by tools/tests/test_kernel_host.py; exit status 0 = all pass.
 */
#include <stdio.h>
#include <string.h>
#include "fake_port.h"

extern struct k_task *k_cur;            /* kernel-internal; the tests act as the CPU */

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint32_t stacks[8][64];
static struct k_task tk[8];

static void dummy(void *arg) { (void)arg; }

static struct k_task *mk(int i, const char *name, uint8_t prio)
{
    struct k_task_def d = { .name = name, .entry = dummy, .stack = stacks[i],
                            .stack_words = 64, .prio = prio };
    return k_task_create(&tk[i], &d);
}

static void reset(void)
{
    memset(tk, 0, sizeof tk);
    fake_time = 0;
    fake_deadline = K_TIME_NEVER;
    fake_switch_pending = 0;
    fake_kicks = 0;
    k_init();
}

static void test_scheduler(void)
{
    reset();
    struct k_task *a = mk(0, "a", 5), *b = mk(1, "b", 10), *c = mk(2, "c", 10);
    CHECK(fake_switch() == b);                  /* highest, first created at that level */
    k_yield();                                  /* b rotates behind c */
    CHECK(fake_switch_pending);
    CHECK(fake_switch() == c);
    k_yield();
    CHECK(fake_switch() == b);
    /* b and c block: a runs */
    k_sleep(100);
    CHECK(b->state == K_SLEEP);
    CHECK(fake_switch() == c);
    k_sleep(100);
    CHECK(fake_switch() == a);
    CHECK(k_switch_count >= 4);
    CHECK(strcmp(a->name, "a") == 0);
}

static void test_notify(void)
{
    reset();
    struct k_task *lo = mk(0, "lo", 3), *hi = mk(1, "hi", 9);
    CHECK(fake_switch() == hi);
    uint32_t got = 0xDEAD;
    k_wait(0x1, K_FOREVER, &got);
    CHECK(hi->state == K_WAIT_NOTIFY && hi->ret == 1);
    CHECK(fake_switch() == lo);
    k_signal(hi, 0x3);                          /* from lo (or an ISR) */
    CHECK(hi->state == K_READY && hi->ret == K_OK);
    CHECK(got == 0x1);
    CHECK(hi->notify_pending == 0x2);           /* unmasked bit stays pending */
    CHECK(fake_switch_pending);                 /* hi pre-empts lo */
    CHECK(fake_switch() == hi);
    /* bit already pending: no block */
    got = 0;
    CHECK(k_wait(0x2, K_FOREVER, &got) == K_OK && got == 0x2);
    CHECK(k_wait(0x8, K_NOWAIT, &got) == K_ETIMEOUT);
    CHECK(k_wait(0, K_FOREVER, &got) == K_EINVAL);
}

static void test_wait_timeout_and_sleep(void)
{
    reset();
    struct k_task *a = mk(0, "a", 4), *b = mk(1, "b", 6);
    CHECK(fake_switch() == b);
    uint32_t got = 7;
    k_wait(0x1, 100, &got);
    CHECK(fake_deadline == 100);
    CHECK(fake_switch() == a);
    fake_advance(99);
    CHECK(b->state == K_WAIT_NOTIFY);
    fake_advance(1);
    CHECK(b->state == K_READY && b->ret == K_ETIMEOUT && got == 0);
    CHECK(fake_deadline == K_TIME_NEVER);
    CHECK(fake_switch() == b);
    k_sleep(50);
    CHECK(fake_switch() == a);
    fake_advance(50);
    CHECK(b->state == K_READY && b->ret == K_OK);
    /* a signal before the timeout cancels the timeout timer */
    CHECK(fake_switch() == b);
    k_wait(0x4, 1000, &got);
    fake_switch();
    k_signal(b, 0x4);
    CHECK(b->ret == K_OK && got == 0x4 && !b->timeout.active);
    CHECK(fake_deadline == K_TIME_NEVER);
}

static void test_timers(void)
{
    reset();
    struct k_task *a = mk(0, "a", 4), *t = mk(1, "t", 8);
    struct k_timer per = {0}, once = {0};
    CHECK(fake_switch() == t);
    k_timer_start(&per, t, 0x10, 10, 10);
    k_timer_start(&once, t, 0x20, 25, 0);
    CHECK(fake_deadline == 10);
    uint32_t got = 0;
    k_wait(0x30, K_FOREVER, &got);
    CHECK(fake_switch() == a);
    fake_advance(10);
    CHECK(t->state == K_READY && got == 0x10);
    CHECK(fake_deadline == 20);
    fake_switch();
    k_wait(0x30, K_FOREVER, &got);
    fake_switch();
    fake_advance(10);                           /* t = 20: periodic again */
    CHECK(got == 0x10);
    fake_switch();
    k_wait(0x30, K_FOREVER, &got);
    fake_switch();
    fake_advance(5);                            /* t = 25: one-shot */
    CHECK(got == 0x20);
    CHECK(!once.active && per.active && fake_deadline == 30);
    k_timer_stop(&per);
    CHECK(fake_deadline == K_TIME_NEVER);
    /* a late deadline interrupt skips missed periods instead of bursting */
    k_timer_start(&per, t, 0x10, 10, 10);
    fake_time += 55;
    k_timer_isr();
    CHECK(t->notify_pending & 0x10);
    CHECK(per.deadline == fake_time + 10);
}

static void test_ipc_rendezvous_and_inheritance(void)
{
    reset();
    struct k_endpoint ep;
    k_ep_init(&ep);
    struct k_task *srv = mk(0, "srv", 5), *cli = mk(1, "cli", 20), *mid = mk(2, "mid", 12);
    /* server waits first */
    k_cur = srv; srv->state = K_READY;
    k_msg_t req = {{0}}, in = {{0}}, rep = {{0}}, out = {{0}};
    uint32_t tok = 0;
    k_recv(&ep, &in, &tok);
    CHECK(srv->state == K_WAIT_RECV && ep.server == srv);
    CHECK(fake_switch() == cli);
    req.w[0] = 0xCAFE; req.w[5] = 6;
    k_call(&ep, &req, &out);
    CHECK(cli->state == K_WAIT_REPLY);
    CHECK(srv->state == K_READY && srv->prio == 20);        /* inherited */
    CHECK(in.w[0] == 0xCAFE && in.w[5] == 6 && tok != 0);
    CHECK(fake_switch() == srv);                            /* 20 beats mid's 12 */
    rep.w[0] = 0xBEEF;
    CHECK(k_reply(tok + 0x100, &rep) == K_EINVAL);          /* wrong generation */
    CHECK(k_reply(tok, &rep) == K_OK);
    CHECK(cli->state == K_READY && cli->ret == K_OK && out.w[0] == 0xBEEF);
    CHECK(srv->prio == 5);                                  /* back to base */
    CHECK(fake_switch_pending);
    CHECK(fake_switch() == cli);
    CHECK(k_reply(tok, &rep) == K_EINVAL);                  /* not a server of cli */
    (void)mid;
}

static void test_ipc_queue_order(void)
{
    reset();
    struct k_endpoint ep;
    k_ep_init(&ep);
    struct k_task *srv = mk(0, "srv", 3), *c1 = mk(1, "c1", 8), *c2 = mk(2, "c2", 12);
    k_msg_t r1 = {{1}}, r2 = {{2}}, o1, o2, in;
    uint32_t tok;
    /* srv received once before, so it owns ep; it is busy (READY, not in recv) */
    ep.owner = srv; srv->ep = &ep;
    k_cur = c1;
    k_call(&ep, &r1, &o1);
    CHECK(c1->state == K_WAIT_SEND && srv->prio == 8);      /* queued caller lifts owner */
    k_cur = c2;
    k_call(&ep, &r2, &o2);
    CHECK(srv->prio == 12);
    k_cur = srv;
    CHECK(k_recv(&ep, &in, &tok) == K_OK);                  /* no block: callers queued */
    CHECK(in.w[0] == 2);                                    /* higher priority first */
    CHECK(k_reply(tok, &in) == K_OK && o2.w[0] == 2);
    CHECK(srv->prio == 8);                                  /* c1 still queued */
    CHECK(k_recv(&ep, &in, &tok) == K_OK && in.w[0] == 1);
    CHECK(k_reply(tok, &in) == K_OK && srv->prio == 3);
}

static void test_watchdog(void)
{
    reset();
    struct k_task *a = mk(0, "a", 4), *b = mk(1, "b", 6);
    k_wd_register(a, 100);
    CHECK(k_wd_all_ok(fake_time));
    fake_time = 101;
    CHECK(!k_wd_all_ok(fake_time));
    k_cur = a;
    k_wd_checkin();
    CHECK(k_wd_all_ok(fake_time));
    (void)b;
}

static void test_create_limits(void)
{
    reset();
    struct k_task_def d = { .name = "x", .entry = dummy, .stack = stacks[0], .stack_words = 8,
                            .prio = 1 };
    CHECK(k_task_create(&tk[0], &d) == 0);                  /* stack too small */
    d.stack_words = 64; d.prio = 32;
    CHECK(k_task_create(&tk[0], &d) == 0);                  /* bad priority */
    d.prio = 31;
    CHECK(k_task_create(&tk[0], &d) == &tk[0]);
    CHECK(stacks[0][0] == 0x57AC57ACu);
}

/* The wake-only timer bounds every sleep, keeps its period and touches no task. */
static void test_wd_kick_interval(void)
{
    reset();
    struct k_task *a = mk(0, "a", 5);
    CHECK(fake_switch() == a);
    k_wd_kick_interval(500);
    CHECK(fake_deadline == 500);
    fake_advance(500);
    CHECK(fake_deadline == 1000);
    CHECK(a->notify_pending == 0);
    CHECK(!fake_switch_pending);
    k_sleep(2000);                              /* a long sleep: the wake timer comes first */
    CHECK(fake_deadline == 1000);
    fake_advance(500);
    CHECK(fake_deadline == 1500);
    k_wd_kick_interval(0);
    CHECK(fake_deadline == 2500);               /* only a's sleep is left */
}

int main(void)
{
    test_scheduler();
    test_notify();
    test_wait_timeout_and_sleep();
    test_timers();
    test_ipc_rendezvous_and_inheritance();
    test_ipc_queue_order();
    test_watchdog();
    test_create_limits();
    test_wd_kick_interval();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
