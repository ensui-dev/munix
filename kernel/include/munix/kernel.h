/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * MUNIX kernel core API (milestone M2). Design: specs architecture.md § 2.3-2.7.
 *
 *  - Tasks: fixed priority 0..31 (31 = highest), pre-emptive, O(1) pick from a
 *    32-bit ready bitmap. Priority bands (§ 2.4) are a convention of the
 *    callers; the scheduler itself only knows numbers.
 *  - Notifications: a 32-bit event word per task; k_signal() never blocks and
 *    may be called from kernel-aware interrupt handlers.
 *  - Endpoints: synchronous call / recv / reply with messages of K_MSG_WORDS
 *    words. While a server serves (or has callers queued), it runs at least at
 *    the highest caller's priority (priority inheritance).
 *  - Timers: one-shot or periodic, delivered as notification bits; tickless.
 *  - Watchdog: critical tasks check in; the idle task kicks the hardware
 *    watchdog only while every critical task is on time.
 *
 * Every blocking call returns its result through storage the caller passed in
 * (filled in when the task is woken) plus the return value; this keeps the core
 * free of port details and lets the host tests drive it step by step.
 *
 * Calls are made from privileged task context; k_signal() and k_now() also from
 * interrupt handlers in the kernel-aware band. Apps (unprivileged, M5) will reach
 * the same functions through an SVC layer.
 */
#ifndef MUNIX_KERNEL_H
#define MUNIX_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#define K_PRIO_LEVELS   32u
#define K_PRIO_IDLE     0u
#define K_MSG_WORDS     6u
#define K_NAME_LEN      8u

typedef uint64_t k_time_t;              /* ticks of the monotonic clock */
#define K_TIME_NEVER    UINT64_MAX
#define K_TICKS_PER_US  24u             /* RKNanoD TIMER ch1 on the 24 MHz crystal */
#define K_TICKS_PER_MS  24000u

/* Relative timeouts in ticks */
#define K_NOWAIT        0u
#define K_FOREVER       0xFFFFFFFFu

enum {
    K_OK = 0,
    K_ETIMEOUT = -1,
    K_EINVAL = -2,
    K_ESTATE = -3,      /* operation not allowed in the current state */
};

typedef struct { uint32_t w[K_MSG_WORDS]; } k_msg_t;

enum k_state {
    K_UNUSED = 0,
    K_READY,            /* includes the running task */
    K_WAIT_NOTIFY,      /* in k_wait() */
    K_WAIT_SEND,        /* in k_call(), queued on an endpoint */
    K_WAIT_REPLY,       /* in k_call(), received by a server */
    K_WAIT_RECV,        /* in k_recv(), no caller yet */
    K_SLEEP,            /* in k_sleep() */
    K_EXITED,
};

struct k_task;
struct k_endpoint;

struct k_timer {
    struct k_timer *next;           /* active list, sorted by deadline */
    struct k_task *task;            /* notified task */
    uint32_t bits;                  /* notification bits on expiry */
    k_time_t deadline;
    uint32_t period;                /* 0 = one-shot */
    uint8_t active;
};

struct k_task {
    uint32_t *sp;                   /* saved stack pointer (port); first member */
    struct k_task *next, *prev;     /* ready list / endpoint queue */
    uint8_t base_prio, prio;        /* prio = max(base, inherited) */
    uint8_t state;                  /* enum k_state */
    uint8_t id;
    char name[K_NAME_LEN];
    int32_t ret;                    /* result of the last blocking call */
    /* notifications */
    uint32_t notify_pending, notify_mask;
    uint32_t *notify_out;
    /* IPC */
    struct k_endpoint *ep;          /* endpoint the task waits on or serves */
    const k_msg_t *msg_in;          /* caller: request; server: (unused) */
    k_msg_t *msg_out;               /* caller: reply buffer; server: request buffer */
    uint32_t *token_out;            /* server: where k_recv() stores the token */
    struct k_task *served;          /* server: callers received, not yet replied (stack) */
    struct k_task *served_next;
    uint16_t gen;                   /* reply token generation */
    /* timeouts */
    struct k_timer timeout;
    /* watchdog */
    uint32_t wd_period;             /* 0 = not critical */
    k_time_t wd_last;
    /* stack (for checks) */
    uint32_t *stack_base;
    uint32_t stack_words;
};

struct k_endpoint {
    struct k_task *server;          /* task blocked in k_recv(), or NULL */
    struct k_task *callers;         /* queued callers, highest priority first */
    struct k_task *owner;           /* last task that received on it (for inheritance) */
};

struct k_task_def {
    const char *name;
    void (*entry)(void *arg);
    void *arg;
    uint32_t *stack;
    uint32_t stack_words;
    uint8_t prio;
};

/* ---- setup -------------------------------------------------------------- */
void k_init(void);
struct k_task *k_task_create(struct k_task *t, const struct k_task_def *def);
/* Start scheduling (never returns). Creates the idle task. */
void k_start(void) __attribute__((noreturn));

/* ---- tasks -------------------------------------------------------------- */
struct k_task *k_self(void);
void k_yield(void);
void k_exit(void) __attribute__((noreturn));
void k_sleep(uint32_t ticks);
k_time_t k_now(void);

/* ---- notifications ------------------------------------------------------ */
void k_signal(struct k_task *t, uint32_t bits);
/* Waits until (pending & mask) != 0; *got = those bits (cleared). */
int k_wait(uint32_t mask, uint32_t timeout, uint32_t *got);

/* ---- endpoints ---------------------------------------------------------- */
void k_ep_init(struct k_endpoint *ep);
int k_call(struct k_endpoint *ep, const k_msg_t *req, k_msg_t *rep);
int k_recv(struct k_endpoint *ep, k_msg_t *req, uint32_t *token);
int k_reply(uint32_t token, const k_msg_t *rep);

/* ---- timers ------------------------------------------------------------- */
void k_timer_start(struct k_timer *tm, struct k_task *t, uint32_t bits,
                   uint32_t first, uint32_t period);
void k_timer_stop(struct k_timer *tm);
/* Called by the port's deadline interrupt (kernel-aware band). */
void k_timer_isr(void);

/* ---- watchdog ----------------------------------------------------------- */
void k_wd_register(struct k_task *t, uint32_t period);
void k_wd_checkin(void);
/* 1 if every critical task checked in within its period (idle task use). */
int k_wd_all_ok(k_time_t now);
/* Wake the CPU at least every `ticks` (0 = off), so the idle task gets to kick
 * the hardware watchdog even when no task wakes up for longer than its
 * timeout (tickless idle would otherwise sleep through it). Set it below the
 * hardware watchdog period whenever that watchdog runs. */
void k_wd_kick_interval(uint32_t ticks);

/* ---- port hook: the context switch asks for the next task ---------------- */
struct k_task *k_switch(struct k_task *cur);

/* ---- introspection (tests, reports) -------------------------------------- */
struct k_task *k_current(void);
extern volatile uint32_t k_switch_count;

#endif /* MUNIX_KERNEL_H */
