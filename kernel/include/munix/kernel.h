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
 * interrupt handlers in the kernel-aware band. User tasks (K_TASK_USER, M10) run
 * unprivileged and reach the kernel only through the syscall layer
 * (munix/ksys.h): every argument is checked against the task's memory region.
 * A user task that faults, overruns its stack or calls wrongly is killed; the
 * rest of the system goes on.
 */
#ifndef MUNIX_KERNEL_H
#define MUNIX_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#define K_PRIO_LEVELS   32u
#define K_PRIO_IDLE     0u
#define K_MSG_WORDS     6u
#define K_NAME_LEN      8u
#define K_MAX_TASKS     32u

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
    K_EFAULT = -4,      /* syscall: a pointer outside the caller's region */
    K_ENOSYS = -5,      /* syscall: no such call */
    K_ENOMEM = -6,      /* syscall: no room for the piece asked for */
};

/* task flags (k_task_def.flags) */
#define K_TASK_USER     0x01u   /* unprivileged; syscalls only; killed on a fault */
#define K_TASK_CONFINED 0x02u   /* with it: started by munix/confine.h; its region is all it may name, no pool memory */

/* why a task ended (k_task.death) */
enum k_death {
    K_DEATH_NONE = 0,   /* running, or never started */
    K_DEATH_EXIT,       /* returned / called exit; k_task.exit_code */
    K_DEATH_FAULT,      /* CPU fault in its own code; fault_pc, fault_info (port: CFSR; bit 31: a watched store) */
    K_DEATH_STACK,      /* stack canary overwritten, or the stack pointer below the stack */
    K_DEATH_KILLED,     /* k_task_kill() by another task */
    K_DEATH_SYSCALL,    /* a misuse of the syscall entry */
    K_DEATH_GUARD,      /* wrote into a guard zone next to its region (M11) */
};

/* what k_corrupt() found (M11, specs architecture.md § 4.6 layer 3) */
enum k_corrupt_what {
    K_CORRUPT_SEAL = 1,     /* a task struct's fixed fields changed (where = the struct) */
    K_CORRUPT_REGION = 2,   /* a checked memory range changed (where = the start of the 4 KiB chunk), kernel/guard */
    K_CORRUPT_STACK = 3,    /* a kernel task left the CPU with its stack pointer below its stack (where = the struct) */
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
    K_PARKED,           /* in k_park() (after K_EXITED, so the numbers before it stay) */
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

#define K_CALL_WORDS 80u                        /* a system call runs on the task's own stack: what it must find there, canary included
                                                   (tools/stackcheck.py stops the build if a call could need more) */
#define K_CANARY_WORDS 16u                      /* the lowest 64 bytes of a user task's stack: its canary */

struct k_task {
    uint32_t *sp;                   /* saved stack pointer (port); first member */
    uint32_t ctrl;                  /* port: privilege state (ARMv7-M CONTROL); second member */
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
    uint16_t gen;                   /* reply token generation: changes with every call and every new life */
    uint16_t life;                  /* changes only when the slot starts a new task (capabilities, ksys) */
    /* timeouts */
    struct k_timer timeout;
    /* watchdog */
    uint32_t wd_period;             /* 0 = not critical */
    k_time_t wd_last;
    /* stack (for checks) */
    uint32_t *stack_base;
    uint32_t stack_words;
    /* user tasks */
    uint8_t flags;                  /* K_TASK_* */
    uint8_t in_sys;                 /* port: inside a syscall (privileged trampoline) */
    uint8_t death;                  /* enum k_death once the task has ended */
    uint8_t park;                   /* a k_unpark() came while the task was not parked: its next k_park() returns */
    uint32_t usr_pc;                /* port: where the syscall returns */
    uint32_t usr_psr;               /* port: its flags and IT state at that call */
    uintptr_t usr_sp;               /* port: its stack pointer at that call: what lies below is the kernel's until then */
    uintptr_t region_base, region_end;      /* memory a user task may pass to syscalls */
    struct k_task *owner;           /* notified (owner_bits) when this task ends */
    uint32_t owner_bits;
    int32_t exit_code;
    uint32_t fault_pc, fault_info;
    uint32_t stamp;                 /* a user task's call: 0x100 | badge of the slot it goes through, put into the request where
                                       it is copied to the server. 0: no such call */
    uint32_t guard_words;           /* user task: guard zone words on each side of its region (0 = none) */
    uint32_t seal;                  /* hash of the fields fixed at creation (checked at every switch) */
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

/* the extra settings of a user task (k_task_create_user) */
struct k_user_def {
    uintptr_t region_base;          /* memory it may pass to syscalls; its stack must lie inside */
    uint32_t region_size;
    struct k_task *owner;           /* notified with owner_bits when the task ends (may be NULL) */
    uint32_t owner_bits;
    uint32_t guard;                 /* bytes of guard zone just below and just above the region (0 = none; multiple
                                       of 4, at most 256): filled at creation, checked whenever the task leaves the
                                       CPU; the memory belongs to the caller, outside the region */
    uint8_t confined;               /* K_TASK_CONFINED: its stack lies apart from the region */
};

/* ---- setup -------------------------------------------------------------- */
void k_init(void);
struct k_task *k_task_create(struct k_task *t, const struct k_task_def *def);
/* An unprivileged task (K_TASK_USER): reaches the kernel only through syscalls, ends on a fault. A task struct
 * whose task has ended may be passed again to either create call: same slot, new generation. */
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *def, const struct k_user_def *u);
/* Start scheduling (never returns). Creates the idle task. */
void k_start(void) __attribute__((noreturn));

/* ---- tasks -------------------------------------------------------------- */
struct k_task *k_self(void);
void k_yield(void);
void k_exit(void) __attribute__((noreturn));
/* End task t (any state, not the caller itself): K_DEATH_KILLED. A user task's slot can then be
 * reused by k_task_create() with the same struct. */
int k_task_kill(struct k_task *t);
/* Kernel / port: end t for `why` (fault details for K_DEATH_FAULT). Critical section held or not. */
void k_task_end(struct k_task *t, uint8_t why, uint32_t pc, uint32_t info);
void k_sleep(uint32_t ticks);
k_time_t k_now(void);

/* ---- notifications ------------------------------------------------------ */
void k_signal(struct k_task *t, uint32_t bits);
/* Waits until (pending & mask) != 0; *got = those bits (cleared). */
int k_wait(uint32_t mask, uint32_t timeout, uint32_t *got);
/* A wait inside a driver call, apart from the task's notification bits (which belong to its service): blocks the
 * calling task until k_unpark() (also from an interrupt) or the timeout. One unpark that comes while the task is
 * not parked is kept, so a wake before the wait is not lost; k_park() may therefore return for an earlier wake:
 * the caller rechecks its condition. K_OK or K_ETIMEOUT (design review D9). */
int k_park(uint32_t timeout);
void k_unpark(struct k_task *t);

/* ---- endpoints ---------------------------------------------------------- */
void k_ep_init(struct k_endpoint *ep);
int k_call(struct k_endpoint *ep, const k_msg_t *req, k_msg_t *rep);
int k_recv(struct k_endpoint *ep, k_msg_t *req, uint32_t *token);
int k_reply(uint32_t token, const k_msg_t *rep);
/* The task waiting for this reply (a token the calling server holds), or NULL: lets a server check what a
 * user task's request points to (k_user_range() in munix/ksys.h). */
struct k_task *k_caller(uint32_t token);

/* ---- timers ------------------------------------------------------------- */
void k_timer_start(struct k_timer *tm, struct k_task *t, uint32_t bits,
                   uint32_t first, uint32_t period);
void k_timer_stop(struct k_timer *tm);
/* Called by the port's deadline interrupt (kernel-aware band). */
void k_timer_isr(void);

/* ---- watchdog ----------------------------------------------------------- */
void k_wd_register(struct k_task *t, uint32_t period);
/* the calling task is on time, and so are the tasks waiting for its answer (queued or received, also over further servers):
   a server says so during a wait that has an end, and only then */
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

/* ---- corruption (M11) ---------------------------------------------------- */
/* Called with what / where when kernel state is found corrupted; it must not return (record, then reset). Runs in
 * whatever context found it: the context switch (handler mode) or the monitor task. The system defines it (at link time:
 * a pointer in RAM could itself be what was changed); without one the CPU stops in a loop and the hardware watchdog
 * resets it. */
void k_corrupt_report(uint32_t what, uintptr_t where);
void k_corrupt(uint32_t what, uintptr_t where) __attribute__((noreturn));
/* 1 if t's seal still matches its fixed fields */
int k_task_seal_ok(const struct k_task *t);
/* the task in slot i (0 .. K_MAX_TASKS - 1), NULL if none */
struct k_task *k_task_at(unsigned i);

/* ---- introspection (tests, reports) -------------------------------------- */
struct k_task *k_current(void);
extern volatile uint32_t k_switch_count;
/* Bytes at the bottom of t's stack that still hold the fill written at creation: the stack's headroom so far (its
 * high-water mark seen from below). A frame that leaves a local array unwritten can make this read high by that
 * array's size; a user task's lowest 64 bytes are its canary and count as unused. Scans the stack: for reports. */
uint32_t k_stack_unused(const struct k_task *t);

#endif /* MUNIX_KERNEL_H */
