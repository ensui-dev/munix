/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The syscall table of app ABI 1.4 (munix/sysno.h; specs architecture.md § 5.3-5.4, § 4.6 layer 2).
 *
 * Runs in the calling task's thread, privileged (the port switched it for the duration of the call), so k_sleep(),
 * k_wait() and k_call() block as they do for any task. Nothing an app passes is trusted: pointers must lie in its
 * region, endpoints exist for it only in its capability table, and messages are copied in and out.
 */
#include "munix/ksys.h"
#include "munix/port.h"

#define WEAK __attribute__((weak))
WEAK void k_sys_log_line(struct k_task *t, const char *text, uint32_t len) { (void)t; (void)text; (void)len; }
WEAK int k_mem_get(struct k_task *t, uint32_t b, uint32_t f, uintptr_t *p) { (void)t; (void)b; (void)f; (void)p; return K_ENOSYS; }
WEAK int k_mem_put(struct k_task *t, uintptr_t p, uint32_t b) { (void)t; (void)p; (void)b; return K_ENOSYS; }
WEAK int k_mem_info(struct k_task *t, struct sys_mem_info *i) { (void)t; (void)i; return K_ENOSYS; }
WEAK int k_mem_owns(const struct k_task *t, uintptr_t p, uint32_t n) { (void)t; (void)p; (void)n; return 0; }

/* capability slots per task id; a slot is valid only for the life of the task it was granted to (k_task.life, not
   the reply-token generation, which every call changes), so a restarted task starts with none */
struct cap { struct k_endpoint *ep; uint16_t life; uint8_t badge; };   /* 8 bytes: the badge sits in the padding */
static struct cap caps[K_MAX_TASKS][SYS_CAPS];

int k_cap_grant_badge(struct k_task *t, unsigned cap, struct k_endpoint *ep, uint8_t badge)
{
    if (!t || cap >= SYS_CAPS || t->id >= K_MAX_TASKS)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    caps[t->id][cap].ep = ep;
    caps[t->id][cap].life = t->life;
    caps[t->id][cap].badge = badge;
    port_crit_exit(c);
    return K_OK;
}

int k_cap_grant(struct k_task *t, unsigned cap, struct k_endpoint *ep)
{
    return k_cap_grant_badge(t, cap, ep, 0);
}

struct k_endpoint *k_cap_stamp(struct k_task *t, unsigned cap)
{
    if (cap >= SYS_CAPS || t->id >= K_MAX_TASKS)
        return 0;
    struct cap cp = caps[t->id][cap];
    if (!cp.ep || cp.life != t->life)
        return 0;
    t->stamp = 0x100u | cp.badge;
    return cp.ep;
}

void k_cap_revoke_all(struct k_task *t)
{
    if (!t || t->id >= K_MAX_TASKS)
        return;
    uint32_t c = port_crit_enter();
    for (unsigned i = 0; i < SYS_CAPS; i++)
        caps[t->id][i].ep = 0;
    port_crit_exit(c);
}

int k_user_range(const struct k_task *t, uintptr_t p, uint32_t n)
{
    /* the stack below the caller's stack pointer: the call itself runs there, with its return addresses, and so does the
       context saved while it waits. An answer written there would be the kernel's next step (M-113) */
    uintptr_t low = (uintptr_t)t->stack_base;
    if (p < t->usr_sp && (p >= low || n > low - p)) return 0;
    if (p >= t->region_base && p <= t->region_end && n <= t->region_end - p) return 1;
    return !(t->flags & K_TASK_CONFINED) && k_mem_owns(t, p, n);
}

static uint32_t ms_to_ticks(uint32_t ms)
{
    if (ms == SYS_FOREVER)
        return K_FOREVER;
    if (ms > (K_FOREVER - 1u) / K_TICKS_PER_MS)
        return K_FOREVER - 1u;
    return ms * K_TICKS_PER_MS;
}

static uint64_t ret(int32_t r0, uint32_t r1) { return (uint32_t)r0 | (uint64_t)r1 << 32; }

uint64_t k_syscall(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uint32_t nr)
{
    (void)a3;
    struct k_task *me = k_current();
    switch (nr) {
    case SYS_ABI:
        return ret((int32_t)SYS_ABI_VERSION, 0);
    case SYS_EXIT:
        me->exit_code = (int32_t)a0;
        k_exit();
    case SYS_YIELD:
        k_yield();
        return ret(K_OK, 0);
    case SYS_SLEEP:
        k_sleep(ms_to_ticks((uint32_t)a0));
        return ret(K_OK, 0);
    case SYS_TIME: {
        uint64_t us = k_now() / K_TICKS_PER_US;
        return ret((int32_t)(uint32_t)us, (uint32_t)(us >> 32));
    }
    case SYS_TIME_MS:
        return ret((int32_t)(uint32_t)(k_now() / K_TICKS_PER_MS), 0);
    case SYS_WAIT: {
        uint32_t got = 0;
        int r = k_wait((uint32_t)a0, a1 == SYS_FOREVER ? K_FOREVER : a1 == 0 ? K_NOWAIT : ms_to_ticks((uint32_t)a1), &got);
        return ret(r, got);
    }
    case SYS_CALL: {
        if (a0 >= SYS_CAPS || ((a1 | a2) & 3u) || !k_user_range(me, a1, sizeof(k_msg_t)) || !k_user_range(me, a2, sizeof(k_msg_t)))
            return ret(a0 >= SYS_CAPS ? K_EINVAL : K_EFAULT, 0);
        k_msg_t req, rep;
        const uint32_t *src = (const uint32_t *)a1;
        for (unsigned i = 0; i < K_MSG_WORDS; i++)
            req.w[i] = src[i];
        struct k_endpoint *ep = k_cap_stamp(me, (unsigned)a0);
        if (!ep)
            return ret(K_EINVAL, 0);
        int r = k_call(ep, &req, &rep);
        uint32_t *dst = (uint32_t *)a2;
        if (r == K_OK)
            for (unsigned i = 0; i < K_MSG_WORDS; i++)
                dst[i] = rep.w[i];
        return ret(r, 0);
    }
    case SYS_LOG:
        if (a1 > 128u || !k_user_range(me, a0, (uint32_t)a1))
            return ret(K_EFAULT, 0);
        k_sys_log_line(me, (const char *)a0, (uint32_t)a1);
        return ret(K_OK, 0);
    case SYS_MEM_GET: {
        uintptr_t p = 0;
        int r = !(me->flags & K_TASK_CONFINED) ? k_mem_get(me, (uint32_t)a0, (uint32_t)a1, &p) : K_ENOSYS;
        return ret(r, (uint32_t)p);
    }
    case SYS_MEM_PUT:
        return ret(k_mem_put(me, a0, (uint32_t)a1), 0);
    case SYS_MEM_INFO: {
        if ((a0 & 3u) || !k_user_range(me, a0, sizeof(struct sys_mem_info))) return ret(K_EFAULT, 0);
        struct sys_mem_info i;                  /* app memory is written from here only, when the calls below are over: */
        int r = k_mem_info(me, &i);             /* it may be the stack they ran on */
        if (r) return ret(r, 0);
        *(struct sys_mem_info *)a0 = i;
        return ret(K_OK, 0);
    }
    default:
        return ret(K_ENOSYS, 0);
    }
}
