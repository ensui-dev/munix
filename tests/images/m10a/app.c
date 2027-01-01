/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The M10a test app: runs as a user task (unprivileged; K_TASK_USER) and only talks to the system through libsys
 * (munix/sys.h). Its argument picks what it does; most modes are crashes the kernel must survive. Text it logs is
 * built on its own stack: a syscall only accepts pointers inside the app's region (its arena), not the image's
 * read-only data.
 */
#include <stdint.h>
#include "munix/sys.h"
#include "m10a.h"

static uint32_t put(char *b, uint32_t n, const char *s)
{
    while (*s && n < 60u)
        b[n++] = *s++;
    return n;
}
static uint32_t put_hex(char *b, uint32_t n, uint32_t v)
{
    for (int i = 7; i >= 0 && n < 60u; i--)
        b[n++] = "0123456789ABCDEF"[(v >> (4 * i)) & 15u];
    return n;
}
static uint32_t put_dec(char *b, uint32_t n, uint32_t v)
{
    char t[10];
    int k = 0;
    do { t[k++] = (char)('0' + v % 10u); v /= 10u; } while (v && k < 10);
    while (k && n < 60u)
        b[n++] = t[--k];
    return n;
}

static void say(const char *s)
{
    char b[64];
    uint32_t n = put(b, 0, s);
    sys_log(b, n);
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winfinite-recursion"   /* on purpose: the stack test */
static void __attribute__((noinline)) deep(uint32_t depth)
{
    volatile uint32_t pad[16];                  /* 64 bytes per level */
    pad[0] = depth;
    pad[15] = depth;
    sys_yield();                                /* a switch point: the canary is checked there */
    deep(depth + 1u);
    pad[1] = pad[0];
}
#pragma GCC diagnostic pop

static __attribute__((noreturn)) void run(void)
{
    char b[64];
    uint32_t n = put(b, 0, "APP ABI ");
    n = put_hex(b, n, sys_abi());
    sys_log(b, n);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 5u; i++) {
        sys_msg req = { { i, 0x1000u + i, 0, 0, 0, 0 } }, rep = { { 0 } };
        int32_t r = sys_ipc(0, &req, &rep);
        uint64_t us = sys_time_us();
        n = put(b, 0, "TICK ");
        n = put_dec(b, n, i);
        n = put(b, n, " T ");
        n = put_dec(b, n, (uint32_t)(us / 1000u));
        n = put(b, n, " MS ECHO ");
        int ok = r == SYS_OK && rep.w[0] == i + 1u && rep.w[1] == 0x1001u + i;
        bad += !ok;
        n = put(b, n, ok ? "OK" : "BAD");
        sys_log(b, n);
        sys_sleep(200);
    }
    sys_exit(bad ? 1 : 0);                      /* the mode expects EXIT 0: every call must get through */
}

static __attribute__((noreturn)) void bad_args(void)
{
    static const char ro[] = "FROM READ-ONLY DATA";
    int ok = 1;
    ok &= sys_log(ro, sizeof ro - 1u) == SYS_EFAULT;            /* outside its region */
    sys_msg req = { { 1, 2, 3, 4, 5, 6 } };
    ok &= sys_ipc(0, &req, (sys_msg *)0x03000000u) == SYS_EFAULT;
    ok &= sys_ipc(7, &req, &req) == SYS_EINVAL;                 /* nothing granted there */
    ok &= sys_r0(sys_call4(99, 0, 0, 0, 0)) == SYS_ENOSYS;
    char big[8] = "TOOLONG";
    ok &= sys_log(big, 129) == SYS_EFAULT;
    say(ok ? "BAD ARGUMENTS REFUSED" : "BAD ARGUMENTS: A CHECK FAILED");
    sys_exit(ok ? 0 : 1);
}

/* answers into the stack below its stack pointer, where the call itself runs: every place of it is refused (M-113) */
static __attribute__((noreturn)) void below(void)
{
    sys_msg req = { { 1, 2, 3, 4, 5, 6 } };
    uintptr_t sp;
    int ok = 1;
    __asm volatile("mov %0, sp" : "=r"(sp));
    for (uint32_t off = 4; off <= 512u; off += 4u)
        ok &= sys_ipc(0, &req, (sys_msg *)(sp - off)) == SYS_EFAULT;
    say(ok ? "ANSWERS BELOW THE STACK REFUSED" : "BELOW THE STACK: A CHECK FAILED");
    sys_exit(ok ? 0 : 1);
}

/* a call inside an IT block: what follows it there is still done, or skipped, as the comparison said (M-119) */
static uint32_t cond(uint32_t v)
{
    uint32_t r;
    __asm volatile("movs r5, #0\n mov r12, #0\n cmp %1, #0\n"
                   "itete eq\n svceq #0\n addne r5, #1\n addeq r5, #2\n addne r5, #4\n mov %0, r5" :
                   "=r"(r) : "r"(v) : "r0", "r1", "r2", "r3", "r5", "r12", "lr", "cc", "memory");
    return r;
}

void m10a_app(void *arg)
{
    uint32_t mode = (uint32_t)(uintptr_t)arg;
    switch (mode) {
    case M_RUN:
        run();
    case M_NVIC:
        say("WRITE NVIC ICER");
        *(volatile uint32_t *)0xE000E180u = 1u << 13;           /* a reserved line: harmless if it went through */
        break;
    case M_UDF:
        say("UDF");
        __asm volatile("udf #0");
        break;
    case M_ARM:
        say("BX TO ARM STATE");
        __asm volatile("bx %0" :: "r"((uintptr_t)m10a_app & ~1u));
        break;
    case M_DIV0: {
        say("DIVIDE BY ZERO");
        volatile uint32_t a = 10u, z = 0u;
        volatile uint32_t q = a / z;
        (void)q;
        break;
    }
    case M_STACK:
        say("RECURSE PAST THE STACK");
        deep(0);
        break;
    case M_HANG:
        say("HANG");
        for (;;)
            ;
    case M_CPSID:
        say("CPSID I, HANG");
        __asm volatile("cpsid i" ::: "memory");                 /* ignored unprivileged */
        for (;;)
            ;
    case M_BADARG:
        bad_args();
    case M_SVC1:
        say("SVC #1 FROM THE APP");
        __asm volatile("svc #1" ::: "memory");
        break;
    case M_SYSTICK:
        say("WRITE SYSTICK CSR");
        *(volatile uint32_t *)0xE000E010u = 0u;
        break;
    case M_EXIT7:
        sys_exit(7);
    case M_KWRITE:
        say("WRITE A KERNEL WORD");
        m10a_victim = 0x22222222u;                              /* no MPU: nothing stops this (spec 4.6) */
        sys_exit(0);
    case M_BELOW:
        below();
    case M_AWAY:                                /* its stack pointer past the end of its stack, then a call */
        say("CALL OFF THE STACK");
        __asm volatile("mov sp, %0\n movs r0, #0\n mov r12, #0\n svc #0\n b ." ::
                       "r"((uintptr_t)m10a_stack_end + 40u) : "r0", "r12", "memory");
        break;
    case M_COND: {
        uint32_t made = cond(0), skipped = cond(1);
        say(made == 2u && skipped == 5u ? "CALL IN AN IT BLOCK OK" : "CALL IN AN IT BLOCK: WRONG WAY ON");
        sys_exit(made == 2u && skipped == 5u ? 0 : 1);
    }
    case M_RETURN:                              /* its entry returns: a fault of its own, never the kernel's code (M-120) */
        say("RETURN");
        return;
    case M_EDGE:                                /* one word past the end: the frame is moved down to fit, the way back isn't (M-121) */
        say("CALL ONE WORD PAST THE STACK");
        __asm volatile("mov sp, %0\n mov r12, #0\n svc #0\n b ." :: "r"((uintptr_t)m10a_stack_end + 4u) : "r0", "r12", "memory");
        break;
    case M_LOW:                                 /* just above the canary: no room left for the call itself (M-121) */
        say("CALL AT THE STACK'S LOW END");
        __asm volatile("mov sp, %0\n mov r12, #0\n svc #0\n b ." :: "r"((uintptr_t)m10a_stack_low + 96u) : "r0", "r12", "memory");
        break;
    default:
        break;
    }
    say("STILL RUNNING AFTER THE TEST");
    sys_exit(99);
}
