/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Crash test: pick a way to fail with Up / Down, run it with A, B quits. Each test logs what the system should do
 * (SYS_LOG "EXPECT ..."), so a log reader can compare it with how the app ended. Everything but "bad arguments"
 * ends the app; the hangs end only through the kill chord (Power + B, 1 s).
 */
#include "munix/app.h"

enum { T_NVIC, T_UDF, T_DIV0, T_JUMP0, T_STACK, T_HANG, T_CPSID, T_BADARG, T_EXIT3, T_SVC1, T_NULL, T_NULLSVC,
       T_COUNT };
static const char *const names[T_COUNT] = {
    "WRITE NVIC", "UNDEFINED INSTRUCTION", "DIVIDE BY ZERO", "JUMP TO ADDRESS 0", "STACK OVERFLOW",
    "HANG", "CPSID + HANG", "BAD SYSCALL ARGUMENTS", "EXIT 3", "SVC #1 FROM THE APP",
    "NULL POINTER", "NULL POINTER, THEN A SYSCALL",
};
static const char *const expect[T_COUNT] = {
    "EXPECT FAULT", "EXPECT FAULT", "EXPECT FAULT", "EXPECT FAULT", "EXPECT STACK", "EXPECT KILLED",
    "EXPECT KILLED", "EXPECT REFUSED, RUNNING", "EXPECT EXIT 3", "EXPECT SYSCALL",
    "EXPECT FAULT", "EXPECT FAULT",
};

#define BG APP_RGB(40, 0, 0)
static void log_s(const char *s) { uint32_t n = 0; while (s[n]) n++; (void)sys_log(s, n); }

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

static int bad_args(void)
{
    int ok = 1;
    sys_msg m = { { APP_GFX_TEXT, 0, 0xFFFF, 0x03000000u, 8, 1 } };     /* text in kernel memory */
    ok &= app_req(APP_CAP_DISPLAY, &m) == SYS_EFAULT;
    sys_msg b = { { APP_GFX_BLIT, 0, app_xy(296, 240), 0x03000000u, 0, 0 } };
    ok &= app_req(APP_CAP_DISPLAY, &b) == SYS_EFAULT;
    sys_msg f = { { 77, 0, 0, 0, 0, 0 } };                              /* unknown request */
    ok &= app_req(APP_CAP_DISPLAY, &f) == SYS_EINVAL;
    ok &= sys_ipc(7, &m, &m) == SYS_EINVAL;                             /* nothing granted there */
    ok &= sys_ipc(APP_CAP_DISPLAY, &m, (sys_msg *)0x03000000u) == SYS_EFAULT;
    ok &= sys_r0(sys_call4(99, 0, 0, 0, 0)) == SYS_ENOSYS;
    ok &= sys_log((const char *)0x03000000u, 4) == SYS_EFAULT;
    return ok;
}

static void run(int t)
{
    log_s(names[t]);
    log_s(expect[t]);
    switch (t) {
    case T_NVIC:
        *(volatile uint32_t *)0xE000E180u = 1u << 13;           /* a reserved line: harmless if it went through */
        break;
    case T_UDF:
        __asm volatile("udf #0");
        break;
    case T_DIV0: {
        volatile uint32_t a = 10u, z = 0u;
        volatile uint32_t q = a / z;
        (void)q;
        break;
    }
    case T_JUMP0:
        __asm volatile("bx %0" :: "r"(0u));                     /* even address: not Thumb, INVSTATE */
        break;
    case T_STACK:
        deep(0);
        break;
    case T_HANG:
        for (;;)
            ;
    case T_CPSID:
        __asm volatile("cpsid i" ::: "memory");                 /* ignored unprivileged */
        for (;;)
            ;
    case T_BADARG:
        log_s(bad_args() ? "BAD ARGUMENTS REFUSED" : "BAD ARGUMENTS: A CHECK FAILED");
        return;
    case T_EXIT3:
        sys_exit(3);
    case T_SVC1:
        __asm volatile("svc #1" ::: "memory");
        break;
    case T_NULL:                                                /* asm: the compiler would make a trap of it */
        __asm volatile("str %0, [%1]" :: "r"(1u), "r"(0u) : "memory");
        break;
    case T_NULLSVC:                                             /* the watch answers late: does the syscall behind it still run? */
        __asm volatile("mov r12, %0\n str %1, [%2]\n svc #0" :: "r"(SYS_YIELD), "r"(1u), "r"(0u)
                       : "r0", "r1", "r2", "r3", "r12", "memory");
        break;
    default:
        return;
    }
    log_s("STILL RUNNING AFTER THE TEST");
    sys_exit(99);
}

int app_main(const struct app_start *st)
{
    (void)st;
    int w, h, sel = 0;
    if (app_gfx_info(&w, &h) != APP_OK)
        return 2;
    app_gfx_fill(0, 0, w, h, BG);
    app_gfx_text(60, 8, "CRASH TEST", APP_RGB(255, 200, 0), BG, 2);
    app_gfx_text(40, 196, "UP/DOWN PICK  A RUN  B QUIT", APP_RGB(150, 150, 150), BG, 1);
    app_gfx_text(40, 208, "HANGS: POWER + B FOR 1 S", APP_RGB(150, 150, 150), BG, 1);
    for (;;) {
        for (int i = 0; i < T_COUNT; i++)
            app_gfx_text(40, 32 + 13 * i, names[i], i == sel ? APP_RGB(0, 0, 0) : APP_RGB(255, 255, 255),
                         i == sel ? APP_RGB(255, 200, 0) : BG, 1);
        app_input_wait(SYS_FOREVER);
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS && e.type != APP_IN_REPEAT)
                continue;
            if (e.key == APP_KEY_UP) sel = (sel + T_COUNT - 1) % T_COUNT;
            if (e.key == APP_KEY_DOWN) sel = (sel + 1) % T_COUNT;
            if (e.key == APP_KEY_B && e.type == APP_IN_PRESS) return 0;
            if (e.key == APP_KEY_A && e.type == APP_IN_PRESS) {
                run(sel);
                app_gfx_text(40, 186, "BAD ARGUMENTS: SEE LOG", APP_RGB(0, 255, 0), BG, 1);
            }
        }
    }
}
