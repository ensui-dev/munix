/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Corruption test (M11): pick a store with Up / Down, run it with A, B quits. Each test logs what the system should
 * do ("EXPECT ..."). Without an MPU every one of these stores goes through; the question is what the system notices:
 *  - next to the app's memory: the guard zones, checked when the app leaves the CPU -> the app ends (GUARD);
 *  - kernel code, a task struct, the vector table: the integrity monitor or the context switch -> controlled reboot,
 *    the music resumes where it was;
 *  - free memory, kernel data: not noticed (the limit without an MPU; the first is harmless, the second is not).
 * Kernel addresses come from the test image's probe service on capability 2 (request 1: w1 code word, w2 task
 * struct word, w3 vector table word, w4 free word, w5 kernel data word).
 */
#include "munix/app.h"

enum { T_BELOW, T_ABOVE, T_CODE, T_TASK, T_VECTOR, T_FREE, T_KDATA, T_COUNT };
static const char *const names[T_COUNT] = {
    "WRITE BELOW MY MEMORY", "WRITE ABOVE MY MEMORY", "WRITE KERNEL CODE", "WRITE A TASK STRUCT",
    "WRITE THE VECTOR TABLE", "WRITE FREE MEMORY", "WRITE KERNEL DATA",
};
static const char *const expect[T_COUNT] = {
    "EXPECT GUARD", "EXPECT GUARD", "EXPECT REBOOT (REGION)", "EXPECT REBOOT (SEAL)", "EXPECT REBOOT (REGION)",
    "EXPECT NOT SEEN, EXIT 0", "EXPECT NOT SEEN, EXIT 0",
};
#define CAP_PROBE 2u
#define BG APP_RGB(0, 0, 40)

static void log_s(const char *s) { uint32_t n = 0; while (s[n]) n++; (void)sys_log(s, n); }

static void run(int t, const struct app_start *st)
{
    sys_msg m = { { 1, 0, 0, 0, 0, 0 } };
    if (t >= T_CODE && app_req(CAP_PROBE, &m) != APP_OK) {
        log_s("NO PROBE SERVICE");
        return;
    }
    log_s(names[t]);
    log_s(expect[t]);
    volatile uint32_t *p = 0;
    switch (t) {
    case T_BELOW: p = (volatile uint32_t *)(st->region_base - 4u); break;
    case T_ABOVE: p = (volatile uint32_t *)(st->region_base + st->region_size); break;
    case T_CODE: p = (volatile uint32_t *)(uintptr_t)m.w[1]; break;
    case T_TASK: p = (volatile uint32_t *)(uintptr_t)m.w[2]; break;
    case T_VECTOR: p = (volatile uint32_t *)(uintptr_t)m.w[3]; break;
    case T_FREE: p = (volatile uint32_t *)(uintptr_t)m.w[4]; break;
    case T_KDATA: p = (volatile uint32_t *)(uintptr_t)m.w[5]; break;
    default: return;
    }
    *p ^= 0x00010000u;                          /* one bit, as a stray store would */
    /* leave the CPU so the checks run; a reboot comes within about a second */
    for (int i = 0; i < 30; i++)
        sys_sleep(100);
    log_s(t >= T_FREE ? "NOT SEEN (THE LIMIT)" : "STILL RUNNING AFTER 3 S");
    sys_exit(t >= T_FREE ? 0 : 99);
}

int app_main(const struct app_start *st)
{
    int w, h, sel = 0;
    if (app_gfx_info(&w, &h) != APP_OK)
        return 2;
    app_gfx_fill(0, 0, w, h, BG);
    app_gfx_text(40, 8, "CORRUPTION TEST", APP_RGB(255, 200, 0), BG, 2);
    app_gfx_text(40, 196, "UP/DOWN PICK  A RUN  B QUIT", APP_RGB(150, 150, 150), BG, 1);
    app_gfx_text(40, 208, "KERNEL HITS REBOOT TO MUSIC", APP_RGB(150, 150, 150), BG, 1);
    for (;;) {
        for (int i = 0; i < T_COUNT; i++)
            app_gfx_text(40, 34 + 15 * i, names[i], i == sel ? APP_RGB(0, 0, 0) : APP_RGB(255, 255, 255),
                         i == sel ? APP_RGB(255, 200, 0) : BG, 1);
        app_input_wait(SYS_FOREVER);
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS && e.type != APP_IN_REPEAT)
                continue;
            if (e.key == APP_KEY_UP) sel = (sel + T_COUNT - 1) % T_COUNT;
            if (e.key == APP_KEY_DOWN) sel = (sel + 1) % T_COUNT;
            if (e.key == APP_KEY_B && e.type == APP_IN_PRESS) return 0;
            if (e.key == APP_KEY_A && e.type == APP_IN_PRESS) run(sel, st);
        }
    }
}
