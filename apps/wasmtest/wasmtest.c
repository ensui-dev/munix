/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * VM test (M11b): what the native crash and corruption tests do, as a WebAssembly module. In the interpreted tier
 * the module's addresses are offsets into its own 64 KiB memory, so "kernel data" is just an offset past its end:
 * every attempt ends in a trap (the VM exits with 100 + the trap number) or is refused, and nothing outside the
 * module changes. Up / Down pick, A runs, B quits; each test logs "EXPECT ...".
 */
#include "munix/app.h"

enum { T_KDATA, T_TASK, T_OWN_END, T_NULLFN, T_RECURSE, T_DIV0, T_TRAP, T_BADPTR, T_HANG, T_EXIT5, T_COUNT };
static const char *const names[T_COUNT] = {
    "WRITE KERNEL DATA 0300D7C0", "WRITE A TASK STRUCT", "WRITE PAST MY MEMORY", "CALL A NULL FUNCTION",
    "RECURSE FOREVER", "DIVIDE BY ZERO", "UNREACHABLE", "BAD POINTER TO GFX_TEXT", "HANG (KILL CHORD)", "EXIT 5",
};
static const char *const expect[T_COUNT] = {
    "EXPECT EXIT 121 (OUT OF BOUNDS)", "EXPECT EXIT 121", "EXPECT EXIT 121", "EXPECT EXIT 125 (TABLE)",
    "EXPECT EXIT 124 (STACK)", "EXPECT EXIT 122", "EXPECT EXIT 120", "EXPECT REFUSED, RUNNING", "EXPECT KILLED",
    "EXPECT EXIT 5",
};
#define BG APP_RGB(30, 30, 0)

static void log_s(const char *s) { uint32_t n = 0; while (s[n]) n++; (void)sys_log(s, n); }
typedef int (*fn_t)(int);
static volatile fn_t null_fn;
static volatile int zero, sink;
static int deep(int n) { volatile int pad[8]; pad[0] = n; return n < 0 ? 0 : deep(n + 1) + pad[0]; }

static void run(int t)
{
    log_s(names[t]);
    log_s(expect[t]);
    switch (t) {
    case T_KDATA: *(volatile uint32_t *)0x0300D7C0u = 1; break;            /* far past the module's memory */
    case T_TASK: *(volatile uint32_t *)0x0300D7D0u ^= 0x10000u; break;
    case T_OWN_END: *(volatile uint32_t *)0x10000u = 1; break;            /* the first word past its 64 KiB */
    case T_NULLFN: (void)null_fn(1); break;
    case T_RECURSE: (void)deep(0); break;
    case T_DIV0: { volatile int a = 7; sink = a / zero; break; }     /* kept: a discarded quotient is removed */
    case T_TRAP: __builtin_trap();
    case T_BADPTR: {
        int32_t r = app_gfx_text_n(10, 10, (const char *)0x0300D7C0u, 8, 0xFFFF, 1);
        log_s(r == SYS_EFAULT ? "REFUSED (EFAULT), STILL RUNNING" : "NOT REFUSED");
        return;
    }
    case T_HANG: for (;;) { } break;
    case T_EXIT5: sys_exit(5);
    default: return;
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
    app_gfx_text(40, 8, "VM TEST", APP_RGB(255, 255, 120), BG, 2);
    app_gfx_text(40, 196, "UP/DOWN PICK  A RUN  B QUIT", APP_RGB(170, 170, 170), BG, 1);
    app_gfx_text(40, 208, "A WEBASSEMBLY MODULE IN THE VM", APP_RGB(170, 170, 170), BG, 1);
    for (;;) {
        for (int i = 0; i < T_COUNT; i++)
            app_gfx_text(40, 34 + 15 * i, names[i], i == sel ? APP_RGB(0, 0, 0) : APP_RGB(255, 255, 255),
                         i == sel ? APP_RGB(255, 255, 120) : BG, 1);
        app_input_wait(SYS_FOREVER);
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS && e.type != APP_IN_REPEAT)
                continue;
            if (e.key == APP_KEY_UP) sel = (sel + T_COUNT - 1) % T_COUNT;
            if (e.key == APP_KEY_DOWN) sel = (sel + 1) % T_COUNT;
            if (e.key == APP_KEY_B && e.type == APP_IN_PRESS) return 0;
            if (e.key == APP_KEY_A && e.type == APP_IN_PRESS) run(sel);
        }
    }
}
