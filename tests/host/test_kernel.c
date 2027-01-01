/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host unit tests for the kernel core (kernel/src) on the fake port.
 * Built and run by tools/tests/test_kernel_host.py; exit status 0 = all pass.
 */
#include <stdio.h>
#include <string.h>
#include "fake_port.h"
#include "munix/ksys.h"
#include "munix/kguard.h"
#include <setjmp.h>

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

/* k_park / k_unpark (D9): a driver's wait apart from the notification bits */
static void test_park(void)
{
    reset();
    struct k_task *a = mk(0, "a", 4), *b = mk(1, "b", 6);
    CHECK(fake_switch() == b);
    k_park(K_FOREVER);
    CHECK(b->state == K_PARKED && b->ret == 1);
    CHECK(fake_switch() == a);
    k_signal(b, 0xFFFFFFFFu);                   /* notification bits do not end a park */
    CHECK(b->state == K_PARKED);
    k_unpark(b);                                /* from a or an ISR */
    CHECK(b->state == K_READY && b->ret == K_OK && !b->park);
    CHECK(fake_switch() == b);
    CHECK(k_wait(0xFFFFFFFFu, K_NOWAIT, 0) == K_OK);   /* the bits stayed pending */
    /* an unpark before the park is kept, once */
    k_unpark(b);
    CHECK(b->park == 1);
    CHECK(k_park(K_FOREVER) == K_OK && b->state == K_READY && !b->park);
    CHECK(k_park(K_NOWAIT) == K_ETIMEOUT);
    /* the timeout */
    k_park(100);
    CHECK(b->state == K_PARKED && fake_deadline == 100);
    CHECK(fake_switch() == a);
    fake_advance(100);
    CHECK(b->state == K_READY && b->ret == K_ETIMEOUT);
    /* an unpark wakes before the timeout and cancels its timer */
    CHECK(fake_switch() == b);
    k_park(1000);
    fake_switch();
    k_unpark(b);
    CHECK(b->ret == K_OK && !b->timeout.active && fake_deadline == K_TIME_NEVER);
    /* an ended task is not marked */
    k_task_end(a, K_DEATH_KILLED, 0, 0);
    k_unpark(a);
    CHECK(!a->park);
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

/* The hardware deadline follows the list's first entry with one clock read per kernel entry (design review K8):
 * an insert uses the time its caller read, the timer interrupt sets the deadline once, after all its work. */
static void test_timer_reprogram(void)
{
    reset();
    struct k_task *a = mk(0, "a", 4), *t = mk(1, "t", 8);
    struct k_timer x = {0}, y = {0}, z = {0};
    CHECK(fake_switch() == t);
    fake_time = 100;
    k_timer_start(&x, t, 1, 10, 0);             /* x first: 110 */
    CHECK(fake_deadline == 110 && fake_deadline_now == 100);
    int sets = fake_deadline_sets, reads = fake_now_reads;
    k_timer_start(&y, t, 2, 20, 0);             /* y behind x: the deadline stays */
    CHECK(fake_deadline == 110 && fake_deadline_sets == sets && fake_now_reads == reads + 1);
    k_timer_start(&x, t, 1, 15, 0);             /* x again, still first, later: 115 */
    CHECK(fake_deadline == 115);
    k_timer_start(&x, t, 1, 30, 0);             /* x moves behind y: y's 120 */
    CHECK(fake_deadline == 120);
    sets = fake_deadline_sets; reads = fake_now_reads;
    k_timer_stop(&x);                           /* not first: nothing to set, no clock read */
    CHECK(fake_deadline == 120 && fake_deadline_sets == sets && fake_now_reads == reads);
    k_timer_start(&x, t, 1, 30, 0);
    fake_time = 105;
    k_timer_stop(&y);                           /* the first: set from a fresh read */
    CHECK(fake_deadline == 130 && fake_deadline_now == 105 && fake_now_reads == reads + 2);
    /* the interrupt: x (one-shot) and z (periodic) due, z re-armed ahead of y, so the first entry changes
       inside the interrupt; still one read and one set */
    k_timer_start(&y, t, 2, 40, 0);             /* 145 */
    k_timer_start(&x, t, 1, 19, 0);             /* 124 */
    k_timer_start(&z, t, 4, 20, 5);             /* 125, then every 5 */
    uint32_t got = 0;
    k_wait(7, K_FOREVER, &got);
    CHECK(fake_switch() == a);
    fake_time = 131;
    sets = fake_deadline_sets; reads = fake_now_reads;
    k_timer_isr();
    CHECK(fake_now_reads == reads + 1 && fake_deadline_sets == sets + 1 && fake_deadline_now == 131);
    CHECK(fake_deadline == 136 && z.active && z.deadline == 136 && !x.active && y.active);
    CHECK(t->state == K_READY && ((got | t->notify_pending) & 5) == 5);
    k_timer_stop(&z);
    k_timer_stop(&y);
    CHECK(fake_deadline == K_TIME_NEVER);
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
    CHECK(k_caller(tok) == cli);                            /* the server can see who asks */
    CHECK(k_caller(tok + 0x100) == 0);                      /* wrong generation */
    CHECK(k_caller((tok & ~0xFFu) | 2u) == 0);              /* another task, not waiting on srv */
    k_cur = mid;
    CHECK(k_caller(tok) == 0);                              /* only the serving task gets an answer */
    k_cur = srv;
    rep.w[0] = 0xBEEF;
    CHECK(k_reply(tok + 0x100, &rep) == K_EINVAL);          /* wrong generation */
    CHECK(k_reply(tok, &rep) == K_OK);
    CHECK(cli->state == K_READY && cli->ret == K_OK && out.w[0] == 0xBEEF);
    CHECK(srv->prio == 5);                                  /* back to base */
    CHECK(fake_switch_pending);
    CHECK(fake_switch() == cli);
    CHECK(k_reply(tok, &rep) == K_EINVAL);                  /* not a server of cli */
    k_cur = srv;
    CHECK(k_caller(tok) == 0);                              /* answered: no longer waiting */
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

/* a server's check-in counts for whoever waits for its answer, received or queued, also through another server; not for
   anyone else, and a server that doesn't check in keeps nobody alive */
static void test_watchdog_callers(void)
{
    reset();
    struct k_endpoint ep, dev;
    k_ep_init(&ep); k_ep_init(&dev);
    struct k_task *disk = mk(0, "disk", 12), *fs = mk(1, "fs", 8), *base = mk(2, "base", 5), *ui = mk(3, "ui", 4), *other = mk(4, "other", 3);
    k_msg_t m = {{1}}, in, o1, o2, o3;
    uint32_t tok;
    k_wd_register(base, 100); k_wd_register(ui, 100);
    fs->ep = &ep; ep.owner = fs; disk->ep = &dev; dev.owner = disk;
    k_cur = base; k_call(&ep, &m, &o1);
    k_cur = fs; CHECK(k_recv(&ep, &in, &tok) == K_OK && base->state == K_WAIT_REPLY);
    k_call(&dev, &m, &o2);                      /* base waits for fs, fs waits for disk */
    k_cur = ui; k_call(&dev, &m, &o3);          /* queued at disk */
    fake_time = 90;
    k_cur = disk; CHECK(k_recv(&dev, &in, &tok) == K_OK);
    k_wd_checkin();
    CHECK(base->wd_last == 90 && ui->wd_last == 90 && fs->wd_last == 90 && other->wd_last == 0);
    fake_time = 180; CHECK(k_wd_all_ok(fake_time));
    fake_time = 191; CHECK(!k_wd_all_ok(fake_time));          /* disk hangs: nothing hides it */
    k_wd_checkin(); CHECK(k_wd_all_ok(fake_time));
    k_wd_register(other, 100);
    fake_time = 292; k_wd_checkin(); CHECK(!k_wd_all_ok(fake_time));   /* one that doesn't wait here is late on its own */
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

/* ---- user tasks (M10) ---- */
static struct k_task *mk_user(int i, const char *name, uint8_t prio, struct k_task *owner, uint32_t bits)
{
    struct k_task_def d = { .name = name, .entry = dummy, .stack = stacks[i], .stack_words = 64, .prio = prio };
    struct k_user_def u = { .region_base = (uintptr_t)stacks[i], .region_size = sizeof stacks[i], .owner = owner,
                            .owner_bits = bits };
    return k_task_create_user(&tk[i], &d, &u);
}

static void test_user_create(void)
{
    reset();
    struct k_task_def d = { .name = "u", .entry = dummy, .stack = stacks[0], .stack_words = 64, .prio = 3 };
    struct k_user_def ud = { .region_base = (uintptr_t)stacks[1], .region_size = 64, .owner = 0, .owner_bits = 0 };
    CHECK(k_task_create_user(&tk[0], &d, &ud) == 0);        /* stack outside its region */
    ud.region_size = 0;
    CHECK(k_task_create_user(&tk[0], &d, &ud) == 0);        /* no region */
    CHECK(k_task_create_user(&tk[0], &d, 0) == 0);
    struct k_task *u = mk_user(0, "u", 3, 0, 0);
    CHECK(u && u->ctrl == 1u && (u->flags & K_TASK_USER));
    struct k_task *s = mk(1, "s", 4);
    CHECK(s && s->ctrl == 0u);
    CHECK(k_task_create_user(u, &d, &ud) == 0);             /* running: no second create */
}

static void test_task_end(void)
{
    reset();
    struct k_task *sup = mk(0, "sup", 2);
    struct k_task *u = mk_user(1, "u", 6, sup, 0x40);
    struct k_task *v = mk(2, "v", 9);
    /* a sleeping task: its timeout goes, the owner hears of it */
    k_cur = u;
    k_sleep(1000);
    CHECK(u->state == K_SLEEP && fake_deadline == 1000);
    k_cur = v;
    CHECK(k_task_kill(v) == K_EINVAL);                      /* not itself */
    CHECK(k_task_kill(u) == K_OK);
    CHECK(u->state == K_EXITED && u->death == K_DEATH_KILLED && !u->timeout.active);
    CHECK(sup->notify_pending & 0x40);
    CHECK(k_task_kill(u) == K_ESTATE);
    /* the same struct starts again in the same slot, with a new generation */
    uint8_t id = u->id;
    uint16_t gen = u->gen;
    CHECK(mk_user(1, "u2", 6, sup, 0x40) == u);
    CHECK(u->id == id && u->gen == (uint16_t)(gen + 1u) && u->state == K_READY && u->death == K_DEATH_NONE);
    /* killed while a server holds its call: the server forgets it and drops the inherited priority */
    struct k_endpoint ep;
    k_ep_init(&ep);
    k_msg_t in, req = {{7}}, out;
    uint32_t tok = 0;
    k_cur = sup;
    k_recv(&ep, &in, &tok);
    k_cur = u;
    k_call(&ep, &req, &out);
    CHECK(u->state == K_WAIT_REPLY && sup->served == u && sup->prio == 6);
    k_cur = v;
    CHECK(k_task_kill(u) == K_OK);
    CHECK(sup->served == 0 && sup->prio == 2);
    k_cur = sup;
    CHECK(k_reply(tok, &in) == K_EINVAL);
    /* a server ends with a caller it received: the caller gets K_ESTATE instead of waiting forever */
    CHECK(mk_user(1, "u3", 3, 0, 0) == u);                  /* u serves now */
    k_cur = u;
    k_recv(&ep, &in, &tok);
    k_cur = v;
    k_call(&ep, &req, &out);
    CHECK(v->state == K_WAIT_REPLY && u->served == v);
    k_task_end(u, K_DEATH_FAULT, 0x1234, 0x100);
    CHECK(v->state == K_READY && v->ret == K_ESTATE);
    CHECK(u->death == K_DEATH_FAULT && u->fault_pc == 0x1234 && u->fault_info == 0x100);
    CHECK(ep.server == 0 && ep.owner == 0);
}

static void test_stack_canary(void)
{
    reset();
    struct k_task *s = mk(0, "s", 2);
    struct k_task *u = mk_user(1, "u", 5, s, 1);
    CHECK(fake_switch() == u);
    stacks[1][0] = 0;                                       /* the overrun reached the lowest word */
    CHECK(fake_switch() == s);
    CHECK(u->state == K_EXITED && u->death == K_DEATH_STACK && (s->notify_pending & 1u));
    /* a frame that stepped over the lowest word but wrote inside the 16-word zone */
    CHECK(mk_user(1, "u", 5, s, 1) == u);
    CHECK(fake_switch() == u);
    stacks[1][11] = 0x1234;
    CHECK(fake_switch() == s);
    CHECK(u->death == K_DEATH_STACK);
    /* the 17th word belongs to the stack proper */
    CHECK(mk_user(1, "u", 5, s, 1) == u);
    CHECK(fake_switch() == u);
    stacks[1][16] = 0x1234;
    CHECK(fake_switch() == u);
}

static void test_stack_unused(void)
{
    reset();
    struct k_task *s = mk(0, "s", 2);
    CHECK(k_stack_unused(s) == 64u * 4u);                  /* the fake port leaves the whole stack untouched */
    stacks[0][63] = 1;                                      /* the top word used */
    CHECK(k_stack_unused(s) == 63u * 4u);
    stacks[0][40] = 2;                                      /* deeper: the lowest touched word counts */
    CHECK(k_stack_unused(s) == 40u * 4u);
    stacks[0][50] = 0x57AC57ACu;                            /* a used word that happens to hold the fill: no effect */
    CHECK(k_stack_unused(s) == 40u * 4u);
    stacks[0][0] = 3;
    CHECK(k_stack_unused(s) == 0u);
    reset();
    CHECK(mk(0, "s", 2) == s && k_stack_unused(s) == 64u * 4u);     /* creation refills */
}

static int log_calls;
static char log_text[16];
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    log_calls++;
    memcpy(log_text, text, len < 15 ? len : 15);
}

static int32_t r0of(uint64_t v) { return (int32_t)(uint32_t)v; }

static void test_syscalls(void)
{
    reset();
    struct k_task *s = mk(0, "s", 2);
    struct k_task *u = mk_user(1, "u", 5, 0, 0);
    k_cur = u;
    CHECK((uint32_t)k_syscall(0, 0, 0, 0, SYS_ABI) == SYS_ABI_VERSION);
    CHECK(r0of(k_syscall(0, 0, 0, 0, 99)) == K_ENOSYS);
    /* a log line from inside the region; outside or too long is refused */
    char *text = (char *)&stacks[1][10];
    memcpy(text, "HELLO", 5);
    CHECK(r0of(k_syscall((uintptr_t)text, 5, 0, 0, SYS_LOG)) == K_OK && log_calls == 1);
    CHECK(memcmp(log_text, "HELLO", 5) == 0);
    CHECK(r0of(k_syscall((uintptr_t)stacks[2], 5, 0, 0, SYS_LOG)) == K_EFAULT);
    CHECK(r0of(k_syscall((uintptr_t)&stacks[1][63], 8, 0, 0, SYS_LOG)) == K_EFAULT);   /* runs out */
    CHECK(r0of(k_syscall((uintptr_t)text, 129, 0, 0, SYS_LOG)) == K_EFAULT);
    CHECK(log_calls == 1);
    /* the port says where the stack pointer was: the stack below it is the call's own (M-113) */
    u->usr_sp = (uintptr_t)&stacks[1][8];
    CHECK(!k_user_range(u, (uintptr_t)&stacks[1][7], 4) && !k_user_range(u, (uintptr_t)&stacks[1][0], 4));
    CHECK(!k_user_range(u, (uintptr_t)&stacks[1][4], 40) && !k_user_range(u, (uintptr_t)&stacks[1][0], 256));
    CHECK(k_user_range(u, (uintptr_t)&stacks[1][8], 4) && k_user_range(u, (uintptr_t)&stacks[1][8], 56u * 4u));
    u->usr_sp = 0;
    /* time in microseconds */
    fake_time = 24u * 1500u;
    CHECK((uint32_t)k_syscall(0, 0, 0, 0, SYS_TIME) == 1500u);
    fake_time = 24u * 1000u * 7u;                           /* 7 ms (ABI 1.1) */
    CHECK((uint32_t)k_syscall(0, 0, 0, 0, SYS_TIME_MS) == 7u);
    /* wait: bits already there */
    u->notify_pending = 0x6;
    uint64_t w = k_syscall(0x2, 0, 0, 0, SYS_WAIT);
    CHECK(r0of(w) == K_OK && (uint32_t)(w >> 32) == 0x2 && u->notify_pending == 0x4);
    CHECK(r0of(k_syscall(0x1, 0, 0, 0, SYS_WAIT)) == K_ETIMEOUT);       /* timeout 0 = do not wait */
    /* call: only through a granted capability, messages inside the region */
    struct k_endpoint ep;
    k_ep_init(&ep);
    uintptr_t req = (uintptr_t)&stacks[1][20], rep = (uintptr_t)&stacks[1][30];
    CHECK(r0of(k_syscall(0, req, rep, 0, SYS_CALL)) == K_EINVAL);      /* nothing granted */
    CHECK(r0of(k_syscall(SYS_CAPS, req, rep, 0, SYS_CALL)) == K_EINVAL);
    CHECK(k_cap_grant(u, 0, &ep) == K_OK);
    CHECK(r0of(k_syscall(0, (uintptr_t)stacks[2], rep, 0, SYS_CALL)) == K_EFAULT);
    for (unsigned i = 1; i < 4u; i++)            /* messages are words */
        CHECK(r0of(k_syscall(0, req + i, rep, 0, SYS_CALL)) == K_EFAULT && r0of(k_syscall(0, req, rep + i, 0, SYS_CALL)) == K_EFAULT);
    CHECK(r0of(k_syscall(0, req, (uintptr_t)&stacks[1][60], 0, SYS_CALL)) == K_EFAULT);
    k_syscall(0, req, rep, 0, SYS_CALL);
    CHECK(u->state == K_WAIT_SEND && ep.callers == u);
    /* every call changes the reply-token generation (ipc.c); the grant must survive that (M10a granted against
       the generation, so only an app's first call got through). The fake port cannot run a syscall call to its
       reply (the request lives in k_syscall's frame), so take the queued call back and move the generation on. */
    k_cur = s;
    k_task_kill(u);
    CHECK(mk_user(1, "u", 5, 0, 0) == u && k_cap_grant(u, 0, &ep) == K_OK);
    k_cur = u;
    u->gen = (uint16_t)(u->gen + 7u);
    k_syscall(0, req, rep, 0, SYS_CALL);
    CHECK(u->state == K_WAIT_SEND && ep.callers == u);
    /* a restarted task does not inherit its earlier grants */
    k_cur = s;
    k_task_kill(u);
    CHECK(ep.callers == 0);
    CHECK(mk_user(1, "u", 5, 0, 0) == u);
    k_cur = u;
    CHECK(r0of(k_syscall(0, req, rep, 0, SYS_CALL)) == K_EINVAL);
    /* badges (ABI 1.3): the kernel stamps the slot's badge over bits 24-31 of word 0, whatever the app wrote */
    k_msg_t m = { { 0xAB000005u, 1, 2, 3, 4, 5 } };
    CHECK(k_cap_stamp(u, 1) == 0 && !u->stamp);                           /* slot 1 is empty */
    CHECK(k_cap_grant_badge(u, 1, &ep, 3) == K_OK && k_cap_grant(u, 2, &ep) == K_OK);
    k_msg_t got, answer;
    uint32_t tok;
    for (unsigned cap = 1; cap <= 2; cap++) {
        CHECK(k_cap_stamp(u, cap) == &ep);
        k_call(&ep, &m, &answer);                                         /* (the fake port comes back at once) */
        CHECK(u->state == K_WAIT_SEND && ep.callers == u);
        m.w[0] = 0xAB000007u;                                             /* changed while it waits: the badge stays the slot's */
        k_cur = s;
        CHECK(k_recv(&ep, &got, &tok) == K_OK && got.w[0] == (cap == 1 ? 0x03000007u : 0x00000007u) && got.w[1] == 1u && !u->stamp);
        CHECK(k_reply(tok, &got) == K_OK);
        k_cur = u;
    }
    m.w[0] = 0xAB000005u;                                                 /* the kernel's own calls keep word 0 as it is */
    k_call(&ep, &m, &answer);
    k_cur = s;
    CHECK(k_recv(&ep, &got, &tok) == K_OK && got.w[0] == 0xAB000005u && k_reply(tok, &got) == K_OK);
    k_cur = u;
    CHECK(k_cap_stamp(u, SYS_CAPS) == 0);
    k_cur = s;
    k_task_kill(u);
    CHECK(mk_user(1, "u", 5, 0, 0) == u && k_cap_stamp(u, 1) == 0 && !u->stamp);      /* gone with the task */
    k_cur = u;
    /* exit: the code is kept */
}

/* The watchdog timer kicks while every critical task is on time, also when the idle task never runs. */
static void test_wd_timer_kick(void)
{
    reset();
    struct k_task *a = mk(0, "a", 5);
    CHECK(fake_switch() == a);
    k_wd_register(a, 1000);
    k_wd_kick_interval(500);
    fake_advance(500);
    CHECK(fake_kicks == 1);
    fake_advance(500);
    CHECK(fake_kicks == 2);
    fake_advance(500);                          /* a is late now (1500 > 1000) */
    CHECK(fake_kicks == 2);
    k_cur = a;
    k_wd_checkin();
    fake_advance(500);
    CHECK(fake_kicks == 3);
    k_wd_kick_interval(0);
}

/* M11: guard zones end a user task that wrote next to its region; a changed task struct or a changed checked
   chunk calls k_corrupt() (here a hook that jumps back into the test). */
static jmp_buf corrupt_jmp;
static uint32_t corrupt_what;
static uintptr_t corrupt_where;
void k_corrupt_report(uint32_t what, uintptr_t where)
{
    corrupt_what = what;
    corrupt_where = where;
    longjmp(corrupt_jmp, 1);
}

static uint32_t garena[16 + 64 + 16];

static struct k_task *mk_guarded(int i)
{
    struct k_task_def d = { .name = "g", .entry = dummy, .stack = garena + 16 + 32, .stack_words = 32, .prio = 4 };
    struct k_user_def u = { .region_base = (uintptr_t)(garena + 16), .region_size = 64 * 4, .guard = 64 };
    return k_task_create_user(&tk[i], &d, &u);
}

static void test_guard_zones(void)
{
    reset();
    struct k_task *s = mk(0, "s", 2), *g = mk_guarded(1);
    CHECK(g && g->guard_words == 16);
    CHECK(garena[0] != 0 && garena[15] != garena[0] && garena[16 + 64] != 0);   /* filled, address-dependent */
    k_cur = g;
    CHECK(fake_switch() == g && g->state == K_READY);                          /* intact: keeps running */
    garena[15] ^= 1u;                                                           /* just below the region */
    k_cur = g;
    fake_switch();
    CHECK(g->state == K_EXITED && g->death == K_DEATH_GUARD);
    k_cur = s;
    CHECK(mk_guarded(1) == g && garena[15] != (garena[15] ^ 1u));              /* refilled on the next start */
    garena[16 + 64 + 15] = 0;                                                   /* the top of the upper zone */
    k_cur = g;
    fake_switch();
    CHECK(g->state == K_EXITED && g->death == K_DEATH_GUARD);
    /* refused: a guard that is not whole words, too big, or below the start of memory */
    struct k_task_def d = { .name = "x", .entry = dummy, .stack = garena + 16 + 32, .stack_words = 32, .prio = 4 };
    struct k_user_def u = { .region_base = (uintptr_t)(garena + 16), .region_size = 64 * 4, .guard = 6 };
    CHECK(k_task_create_user(&tk[2], &d, &u) == 0);
    u.guard = 260;
    CHECK(k_task_create_user(&tk[2], &d, &u) == 0);
}

static void test_seals_and_monitor(void)
{
    reset();
    struct k_task *a = mk(0, "a", 5), *b = mk(1, "b", 3);
    CHECK(k_task_seal_ok(a) && k_task_seal_ok(b));
    /* a kernel task's struct hit by a stray store: not checked as it leaves (design review K6) ... */
    b->stack_words++;
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0) {
        k_cur = b;
        fake_switch();
    }
    fake_crit_depth = 0;
    CHECK(corrupt_what == 0 && k_cur == a);
    /* ... but found before it runs again */
    k_sleep(100);                               /* a waits: b is next */
    if (setjmp(corrupt_jmp) == 0)
        fake_switch();
    fake_crit_depth = 0;
    CHECK(corrupt_what == K_CORRUPT_SEAL && corrupt_where == (uintptr_t)b);
    b->stack_words--;
    CHECK(k_task_seal_ok(b));
    /* a kernel task that waits below its stack: found as it leaves (the lowest words themselves may be untouched); at
       the very start of the stack it is still whole */
    uint32_t *sp = b->sp;
    k_cur = b;
    b->sp = b->stack_base;
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0)
        fake_switch();
    fake_crit_depth = 0;
    CHECK(corrupt_what == 0);
    k_cur = b;
    b->sp = b->stack_base - 1;
    if (setjmp(corrupt_jmp) == 0)
        fake_switch();
    fake_crit_depth = 0;
    CHECK(corrupt_what == K_CORRUPT_STACK && corrupt_where == (uintptr_t)b);
    b->sp = sp;
    /* a user task there ends, its canary untouched or not */
    struct k_task *d = mk_user(3, "d", 7, 0, 0);
    k_cur = d;
    d->sp = d->stack_base - 1;
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0)
        fake_switch();
    fake_crit_depth = 0;
    CHECK(corrupt_what == 0 && d->state == K_EXITED && d->death == K_DEATH_STACK);
    /* a user task's struct: found as it leaves, before the stack checks read its fields */
    struct k_task *c = mk_user(2, "c", 7, 0, 0);
    k_cur = c;
    c->region_end += 4;
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0)
        fake_switch();
    fake_crit_depth = 0;
    CHECK(corrupt_what == K_CORRUPT_SEAL && corrupt_where == (uintptr_t)c);
    c->region_end -= 4;
    CHECK(k_task_seal_ok(c));
    k_cur = b;
    CHECK(k_task_kill(c) == K_OK);
    /* ... and by the monitor, even for a task that is not switched */
    b->region_end = 4;
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0)
        (void)kg_step();
    fake_crit_depth = 0;
    CHECK(corrupt_what == K_CORRUPT_SEAL && corrupt_where == (uintptr_t)b);
    b->region_end = 0;
    /* the CRC (IEEE check value) and the chunks */
    CHECK(kg_crc32("123456789", 9) == 0xCBF43926u);
    static uint32_t mem[2500];                  /* 10000 bytes: chunks of 4096, 4096, 1808 */
    for (unsigned i = 0; i < 2500; i++) mem[i] = i * 2654435761u;
    CHECK(kg_add(mem, sizeof mem) == 0);
    unsigned passes0 = kg_stats.passes;
    int ended = 0;
    for (int i = 0; i < 8 && !ended; i++) ended = kg_step();
    CHECK(ended && kg_stats.passes == passes0 + 1);
    ((uint8_t *)mem)[8192 + 100] ^= 0x10;       /* one bit in the third chunk */
    corrupt_what = 0;
    if (setjmp(corrupt_jmp) == 0)
        for (int i = 0; i < 8; i++) (void)kg_step();
    fake_crit_depth = 0;
    CHECK(corrupt_what == K_CORRUPT_REGION && corrupt_where == (uintptr_t)mem + 8192);
    ((uint8_t *)mem)[8192 + 100] ^= 0x10;
    CHECK(kg_add(0, 4) < 0 && kg_add(mem, 0) < 0 && kg_add((uint8_t *)mem + 1, 4) < 0);
}

int main(void)
{
    test_scheduler();
    test_notify();
    test_wait_timeout_and_sleep();
    test_park();
    test_timers();
    test_timer_reprogram();
    test_ipc_rendezvous_and_inheritance();
    test_ipc_queue_order();
    test_watchdog();
    test_watchdog_callers();
    test_create_limits();
    test_wd_kick_interval();
    test_user_create();
    test_task_end();
    test_stack_canary();
    test_stack_unused();
    test_syscalls();
    test_wd_timer_kick();
    test_guard_zones();
    test_seals_and_monitor();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
