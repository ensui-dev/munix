/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Tasks and the scheduler: fixed priority, pre-emptive, O(1).
 * One circular doubly linked ready list per priority plus a 32-bit bitmap;
 * the running task stays at the head of its list while it runs.
 * Design: specs architecture.md § 2.3, § 2.4.
 */
#include "kpriv.h"

struct k_task *k_cur;
struct k_task *k_tasks[K_MAX_TASKS];
volatile uint32_t k_switch_count;

static struct k_task *rq[K_PRIO_LEVELS];
static uint32_t rq_bitmap;
static unsigned ntasks;

static struct k_task idle_task;
static uint32_t idle_stack[128] __attribute__((aligned(8)));

uint8_t sched_top_prio(void)
{
    return rq_bitmap ? (uint8_t)(31u - (unsigned)__builtin_clz(rq_bitmap)) : 0u;
}

/* Insert t into its priority's ready list: at the tail, or at the head (the
 * running task keeps running when its priority changes). */
static void rq_insert(struct k_task *t, int at_head)
{
    struct k_task **head = &rq[t->prio];
    if (!*head) {
        t->next = t->prev = t;
        *head = t;
        rq_bitmap |= 1u << t->prio;
    } else {
        struct k_task *h = *head;
        t->next = h;
        t->prev = h->prev;
        h->prev->next = t;
        h->prev = t;
        if (at_head)
            *head = t;
    }
}

void sched_ready(struct k_task *t)
{
    rq_insert(t, 0);
    t->state = K_READY;
}

void sched_unready(struct k_task *t)
{
    struct k_task **head = &rq[t->prio];
    if (t->next == t) {
        *head = 0;
        rq_bitmap &= ~(1u << t->prio);
    } else {
        t->prev->next = t->next;
        t->next->prev = t->prev;
        if (*head == t)
            *head = t->next;
    }
    t->next = t->prev = 0;
}

/* A higher-priority task is ready: switch at the end of the critical section. */
void sched_preempt_check(void)
{
    if (k_cur && rq_bitmap && sched_top_prio() > k_cur->prio)
        port_switch_request();
    else if (k_cur && k_cur->state != K_READY)
        port_switch_request();
}

void sched_set_prio(struct k_task *t, uint8_t prio)
{
    if (t->prio == prio)
        return;
    if (t->state == K_READY) {
        sched_unready(t);
        t->prio = prio;
        rq_insert(t, t == k_cur);
        t->state = K_READY;
    } else {
        t->prio = prio;
    }
    sched_preempt_check();
}

/* Block the running task. timeout = K_FOREVER for none. */
void sched_block(uint8_t state, uint32_t timeout)
{
    struct k_task *t = k_cur;
    sched_unready(t);
    t->state = state;
    t->ret = K_RET_PENDING;
    if (timeout != K_FOREVER) {
        t->timeout.task = t;
        t->timeout.bits = 0;                    /* 0 bits = a timeout, not a notification */
        t->timeout.period = 0;
        k_time_t now = port_now();
        t->timeout.deadline = now + timeout;
        timer_insert(&t->timeout, now);
    }
    port_switch_request();
}

void sched_wake(struct k_task *t, int32_t ret)
{
    if (t->timeout.active)
        timer_remove(&t->timeout);
    t->ret = ret;
    sched_ready(t);
    sched_preempt_check();
}

#define STACK_FILL 0x57AC57ACu
#define CANARY_WORDS K_CANARY_WORDS

/* A frame writes only some of its words (a local array it does not fill), so one canary word can be stepped over;
 * a 64-byte zone cannot, by a frame of ordinary size. A stack pointer moved far past the bottom in one step is
 * beyond any canary: the port's SVC entry compares the stack pointer itself with the zone on every system call
 * (port_svc), which also catches a task that never leaves the CPU; between system calls without an MPU nothing
 * catches it (specs architecture.md § 4.6). */
static int canary_ok(const struct k_task *t)
{
    for (unsigned i = 0; i < CANARY_WORDS; i++)
        if (t->stack_base[i] != STACK_FILL)
            return 0;
    return 1;
}

uint32_t k_stack_unused(const struct k_task *t)
{
    uint32_t n = 0;
    while (n < t->stack_words && t->stack_base[n] == STACK_FILL)
        n++;
    return n * 4u;
}

/* Guard zones (M11): the words just below and just above a user task's region hold a pattern that depends on each
 * word's address, so neither a stray store nor a block copy of the zone from elsewhere leaves them intact. */
#define GUARD_PAT 0x6A4B3C2Du
static uint32_t guard_word(const uint32_t *p) { return GUARD_PAT ^ (uint32_t)(uintptr_t)p; }
static void guard_fill(const struct k_task *t)
{
    uint32_t *lo = (uint32_t *)t->region_base - t->guard_words, *hi = (uint32_t *)t->region_end;
    for (uint32_t i = 0; i < t->guard_words; i++) {
        lo[i] = guard_word(&lo[i]);
        hi[i] = guard_word(&hi[i]);
    }
}
static int guard_ok(const struct k_task *t)
{
    const uint32_t *lo = (const uint32_t *)t->region_base - t->guard_words, *hi = (const uint32_t *)t->region_end;
    for (uint32_t i = 0; i < t->guard_words; i++)
        if (lo[i] != guard_word(&lo[i]) || hi[i] != guard_word(&hi[i]))
            return 0;
    return 1;
}

/* The seal (M11): a hash of what is fixed when the task is created, and of the struct's own address. A store that
 * hits a task struct changes it in most cases; checked at every switch (k_switch), and by kernel/guard. */
static uint32_t seal_of(const struct k_task *t)
{
    /* FNV-1a over whole words, then a final mix: every step is a bijection of the changed word, so a change in any
       single word always changes the seal; a change in several escapes with ~2^-32. One multiply per word instead
       of one per byte (design review K1), each field mixed in as it is loaded, with no copy on the stack (K6): the
       seal is checked at every switch */
    uint32_t h = 2166136261u;
#define SEAL_MIX(w) (h = (h ^ (uint32_t)(w)) * 16777619u)
    SEAL_MIX((uintptr_t)t);
    SEAL_MIX((uint32_t)t->id | (uint32_t)t->base_prio << 8 | (uint32_t)t->flags << 16);
    SEAL_MIX((uintptr_t)t->stack_base);
    SEAL_MIX(t->stack_words);
    SEAL_MIX(t->region_base);
    SEAL_MIX(t->region_end);
    SEAL_MIX((uintptr_t)t->owner);
    SEAL_MIX(t->owner_bits);
    SEAL_MIX(t->life);
    SEAL_MIX(t->guard_words);
    SEAL_MIX(0x4D554E58u);
#undef SEAL_MIX
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h;
}
int k_task_seal_ok(const struct k_task *t) { return t->seal == seal_of(t); }
struct k_task *k_task_at(unsigned i) { return i < ntasks ? k_tasks[i] : 0; }

__attribute__((weak)) void k_corrupt_report(uint32_t what, uintptr_t where) { (void)what; (void)where; }
void k_corrupt(uint32_t what, uintptr_t where)
{
    (void)port_crit_enter();
    k_corrupt_report(what, where);
    for (;;)
        ;                                       /* the hardware watchdog resets */
}

/* Called by the port's context switch, with the critical section held. A user task leaving the CPU with its
 * stack canary or a guard zone overwritten has overrun its memory: it ends here. A kernel task has no zone, and what
 * it writes below its stack is somebody else's: its saved stack pointer is compared with the stack's start, which
 * finds every overrun that waits for something while it is down there. A task struct whose seal no longer
 * matches means kernel state is corrupted: k_corrupt(). The seal is checked for the task switched in, before it
 * runs on its fields, and for a user task leaving, whose stack and region fields the checks below read; a kernel
 * task leaving is checked when it comes back, and every task by kernel/guard's scan (design review K6). */
struct k_task *k_switch(struct k_task *cur)
{
    struct k_task *checked = 0;
    if (cur && (cur->flags & K_TASK_USER) && cur->state != K_EXITED) {
        if (cur->seal != seal_of(cur))
            k_corrupt(K_CORRUPT_SEAL, (uintptr_t)cur);
        checked = cur;
        if (cur->sp < cur->stack_base || !canary_ok(cur))
            k_task_end(cur, K_DEATH_STACK, 0, 0);
        else if (!guard_ok(cur))
            k_task_end(cur, K_DEATH_GUARD, 0, 0);
    } else if (cur && cur->sp < cur->stack_base && cur->state != K_EXITED)
        k_corrupt(K_CORRUPT_STACK, (uintptr_t)cur);
    struct k_task *next = rq[sched_top_prio()];
    if (next != checked && next->seal != seal_of(next))
        k_corrupt(K_CORRUPT_SEAL, (uintptr_t)next);
    if (next != k_cur)
        k_switch_count++;
    k_cur = next;
    return next;
}

static void task_name(struct k_task *t, const char *n)
{
    unsigned i = 0;
    for (; n && n[i] && i < K_NAME_LEN - 1; i++)
        t->name[i] = n[i];
    for (; i < K_NAME_LEN; i++)
        t->name[i] = 0;
}

void k_init(void)
{
    for (unsigned i = 0; i < K_PRIO_LEVELS; i++)
        rq[i] = 0;
    for (unsigned i = 0; i < K_MAX_TASKS; i++)
        k_tasks[i] = 0;
    rq_bitmap = 0;
    ntasks = 0;
    k_cur = 0;
    k_switch_count = 0;
    timer_reset_all();
}

static struct k_task *create(struct k_task *t, const struct k_task_def *def, const struct k_user_def *u)
{
    if (!t || !def || !def->entry || !def->stack || def->stack_words < 32 || def->prio >= K_PRIO_LEVELS)
        return 0;
    /* a task that has ended may be started again in the same struct and slot */
    int slot = -1;
    for (unsigned i = 0; i < ntasks; i++)
        if (k_tasks[i] == t)
            slot = (int)i;
    if (slot >= 0 && t->state != K_EXITED)
        return 0;
    if (slot < 0 && ntasks >= K_MAX_TASKS)
        return 0;
    if (u) {
        uintptr_t lo = (uintptr_t)def->stack, hi = lo + def->stack_words * 4u;
        if (!u->region_size || u->region_base + u->region_size < u->region_base ||
            (u->confined ? lo < u->region_base + u->region_size : lo < u->region_base || hi > u->region_base + u->region_size))
            return 0;                           /* a user task's stack lies inside its region, a confined one's behind it */
        if ((u->guard & 3u) || u->guard > 256u || ((u->region_base | u->region_size) & 3u) ||
            u->region_base < u->guard)
            return 0;
    }
    uint16_t gen = t->gen, life = t->life;      /* reply tokens and capabilities of an earlier life stay invalid */
    uint8_t *p = (uint8_t *)t;
    for (size_t i = 0; i < sizeof *t; i++)
        p[i] = 0;
    if (slot < 0) {
        slot = (int)ntasks;
        k_tasks[ntasks++] = t;
    }
    t->id = (uint8_t)slot;
    t->gen = (uint16_t)(gen + 1u);
    t->life = (uint16_t)(life + 1u);
    task_name(t, def->name);
    t->base_prio = t->prio = def->prio;
    t->stack_base = def->stack;
    t->stack_words = def->stack_words;
    if (u) {
        t->flags = (uint8_t)(K_TASK_USER | (u->confined ? K_TASK_CONFINED : 0u));
        t->ctrl = 1u;                           /* port: unprivileged thread mode */
        t->region_base = u->region_base;
        t->region_end = u->region_base + u->region_size;
        t->owner = u->owner;
        t->owner_bits = u->owner_bits;
        t->guard_words = u->guard / 4u;
        guard_fill(t);
    }
    t->seal = seal_of(t);
    for (uint32_t i = 0; i < def->stack_words; i++)
        def->stack[i] = STACK_FILL;             /* stack watermark; the lowest word is the canary */
    port_task_init(t, def->entry, def->arg);
    uint32_t c = port_crit_enter();
    sched_ready(t);
    port_crit_exit(c);
    return t;
}

struct k_task *k_task_create(struct k_task *t, const struct k_task_def *def)
{
    return create(t, def, 0);
}

struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *def, const struct k_user_def *u)
{
    return u ? create(t, def, u) : 0;
}

static struct k_timer wd_wake;                  /* no task: wakes WFI and kicks the watchdog (k_wd_timer_kick) */

static void idle_entry(void *arg)
{
    (void)arg;
    uint32_t last = 0;
    for (;;) {
        /* the watchdog needs a kick every few hundred ms, not at every wake-up: check the tasks at most every
           50 ms (design review K2: at 11,000 wake-ups a second the check was 4 % of core A's busy time). While
           wd_wake runs, the timer interrupt reads the clock at least every period, so the time it last read
           paces the check and a wake-up costs no clock read (design review K8); the check itself reads it. */
        uint32_t seen = wd_wake.active ? timer_isr_ticks : (uint32_t)port_now();
        if (seen - last >= 50u * K_TICKS_PER_MS) {
            last = seen;
            uint32_t c = port_crit_enter();
            int ok = k_wd_all_ok(port_now());
            port_crit_exit(c);
            if (ok)
                port_wd_kick();
        }
        port_idle_wait();
    }
}

void k_start(void)
{
    static const struct k_task_def idle_def = {
        .name = "idle", .entry = idle_entry, .stack = idle_stack,
        .stack_words = sizeof idle_stack / sizeof idle_stack[0], .prio = K_PRIO_IDLE,
    };
    k_task_create(&idle_task, &idle_def);
    port_start(rq[sched_top_prio()]);
}

struct k_task *k_self(void) { return k_cur; }
struct k_task *k_current(void) { return k_cur; }

void k_yield(void)
{
    uint32_t c = port_crit_enter();
    struct k_task *t = k_cur;
    if (rq[t->prio] == t && t->next != t) {
        rq[t->prio] = t->next;                  /* rotate: t moves to the tail */
        port_switch_request();
    }
    port_crit_exit(c);
}

void k_exit(void)
{
    k_task_end(k_cur, K_DEATH_EXIT, 0, 0);
    for (;;)
        ;
}

/* Undo whatever t is waiting for or serving, take it off the CPU for good, tell its owner. */
void k_task_end(struct k_task *t, uint8_t why, uint32_t pc, uint32_t info)
{
    uint32_t c = port_crit_enter();
    if (t->state == K_EXITED || t->state == K_UNUSED) {
        port_crit_exit(c);
        return;
    }
    if (t->timeout.active)
        timer_remove(&t->timeout);
    switch (t->state) {
    case K_READY:
        sched_unready(t);
        break;
    case K_WAIT_SEND:
    case K_WAIT_RECV:
        ipc_cancel(t);
        break;
    case K_WAIT_REPLY:                          /* a server holds its call: forget it there */
        for (unsigned i = 0; i < ntasks; i++) {
            struct k_task *s = k_tasks[i];
            for (struct k_task **pp = s ? &s->served : 0; pp && *pp; pp = &(*pp)->served_next)
                if (*pp == t) {
                    *pp = t->served_next;
                    t->served_next = 0;
                    ipc_reprio(s);
                    break;
                }
        }
        break;
    default:
        break;
    }
    /* callers it had received and not answered: they get an error instead of waiting forever */
    while (t->served) {
        struct k_task *cl = t->served;
        t->served = cl->served_next;
        cl->served_next = 0;
        cl->ep = 0;
        sched_wake(cl, K_ESTATE);
    }
    if (t->ep) {
        if (t->ep->server == t)
            t->ep->server = 0;
        if (t->ep->owner == t)
            t->ep->owner = 0;
    }
    t->state = K_EXITED;
    t->death = why;
    t->fault_pc = pc;
    t->fault_info = info;
    if (t->owner && t->owner_bits)
        notify_post(t->owner, t->owner_bits);
    if (t == k_cur)
        port_switch_request();
    else
        sched_preempt_check();
    port_crit_exit(c);
}

int k_task_kill(struct k_task *t)
{
    if (!t || t == k_cur)
        return K_EINVAL;
    if (t->state == K_EXITED || t->state == K_UNUSED)
        return K_ESTATE;
    k_task_end(t, K_DEATH_KILLED, 0, 0);
    return K_OK;
}

void k_sleep(uint32_t ticks)
{
    if (ticks == 0) {
        k_yield();
        return;
    }
    uint32_t c = port_crit_enter();
    sched_block(K_SLEEP, ticks == K_FOREVER ? K_FOREVER - 1u : ticks);
    port_crit_exit(c);
}

k_time_t k_now(void) { return port_now(); }

/* ---- notifications -------------------------------------------------------- */

void notify_post(struct k_task *t, uint32_t bits)
{
    t->notify_pending |= bits;
    if (t->state == K_WAIT_NOTIFY && (t->notify_pending & t->notify_mask)) {
        uint32_t got = t->notify_pending & t->notify_mask;
        t->notify_pending &= ~got;
        if (t->notify_out)
            *t->notify_out = got;
        sched_wake(t, K_OK);
    }
}

void k_signal(struct k_task *t, uint32_t bits)
{
    if (!t || !bits)
        return;
    uint32_t c = port_crit_enter();
    notify_post(t, bits);
    port_crit_exit(c);
}

int k_wait(uint32_t mask, uint32_t timeout, uint32_t *got)
{
    if (!mask)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    struct k_task *t = k_cur;
    uint32_t have = t->notify_pending & mask;
    if (have) {
        t->notify_pending &= ~have;
        if (got)
            *got = have;
        port_crit_exit(c);
        return K_OK;
    }
    if (timeout == K_NOWAIT) {
        port_crit_exit(c);
        return K_ETIMEOUT;
    }
    t->notify_mask = mask;
    t->notify_out = got;
    sched_block(K_WAIT_NOTIFY, timeout);
    port_crit_exit(c);
    return t->ret;                              /* resumes here once woken */
}

int k_park(uint32_t timeout)
{
    uint32_t c = port_crit_enter();
    struct k_task *t = k_cur;
    if (t->park) {
        t->park = 0;
        port_crit_exit(c);
        return K_OK;
    }
    if (timeout == K_NOWAIT) {
        port_crit_exit(c);
        return K_ETIMEOUT;
    }
    sched_block(K_PARKED, timeout);
    port_crit_exit(c);
    return t->ret;                              /* resumes here once woken */
}

void k_unpark(struct k_task *t)
{
    if (!t)
        return;
    uint32_t c = port_crit_enter();
    if (t->state == K_PARKED)
        sched_wake(t, K_OK);
    else if (t->state != K_EXITED && t->state != K_UNUSED)
        t->park = 1;
    port_crit_exit(c);
}

/* ---- watchdog -------------------------------------------------------------- */

void k_wd_register(struct k_task *t, uint32_t period)
{
    uint32_t c = port_crit_enter();
    t->wd_period = period;
    t->wd_last = port_now();
    port_crit_exit(c);
}

/* t is on time, and so is whoever waits for its answer, over any number of servers: they can't check in themselves */
static int wd_pass_on(struct k_task *t, k_time_t now)
{
    int more = 0;
    for (struct k_task *c = t->served; c; c = c->served_next)
        if (c->wd_last != now) { c->wd_last = now; more = 1; }
    if (t->ep && t->ep->owner == t)
        for (struct k_task *c = t->ep->callers; c; c = c->next)
            if (c->wd_last != now) { c->wd_last = now; more = 1; }
    return more;
}

void k_wd_checkin(void)
{
    uint32_t c = port_crit_enter();
    k_time_t now = port_now();
    k_cur->wd_last = now;
    for (int more = wd_pass_on(k_cur, now); more;) {
        more = 0;
        for (unsigned i = 0; i < ntasks; i++)
            if (k_tasks[i] && k_tasks[i]->wd_last == now)
                more |= wd_pass_on(k_tasks[i], now);
    }
    port_crit_exit(c);
}

/* The hardware watchdog is kicked by the idle task and by wd_wake's expiry, each time only while every critical
 * task is on time: a user task that keeps the CPU busy (a game, a hang) starves the idle task but must not reset
 * the device while the system tasks are fine. */
void k_wd_timer_kick(void)
{
    if (k_wd_all_ok(port_now()))
        port_wd_kick();
}

void k_wd_kick_interval(uint32_t ticks)
{
    uint32_t c = port_crit_enter();
    timer_remove(&wd_wake);
    if (ticks) {
        wd_wake.task = 0;
        wd_wake.bits = 1;                       /* marks the watchdog timer for expire() */
        wd_wake.period = ticks;
        k_time_t now = port_now();
        wd_wake.deadline = now + ticks;
        timer_insert(&wd_wake, now);
    }
    port_crit_exit(c);
}

int k_wd_all_ok(k_time_t now)
{
    for (unsigned i = 0; i < ntasks; i++) {
        struct k_task *t = k_tasks[i];
        if (t && t->wd_period && t->state != K_EXITED && now - t->wd_last > t->wd_period)
            return 0;
    }
    return 1;
}
