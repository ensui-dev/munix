// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
/* services/power/pm.c on the host: the screen on / off rules, the key policy while off, the idle timeout, and the
   order of the power steps (tools/tests/test_pm_host.py). */
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "munix/pm.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char trace[256];
static void t(const char *s) { strncat(trace, s, sizeof trace - strlen(trace) - 1); }
static int bl = 1, sleep_ = 0, hold = 0, low = 0, lw = 0, changes = 0;
static void f_bl(int on) { bl = on; t(on ? "B+" : "B-"); }
static void f_sleep(int on) { sleep_ = on; t(on ? "S+" : "S-"); }
static void f_hold(int h) { hold = h; t(h ? "H+" : "H-"); }
static void f_low(int l) { low = l; t(l ? "C+" : "C-"); }
static void f_lw(int on) { lw = on; t(on ? "W+" : "W-"); }
static void f_changed(int off) { changes++; t(off ? "!off" : "!on"); }
static const struct pm_ops ops = { f_bl, f_sleep, f_hold, f_low, f_lw, f_changed };

static void reset_trace(void) { trace[0] = 0; }

int main(void)
{
    struct pm p;
    pm_init(&p, &ops, 0, 0);
    CHECK(!pm_is_off(&p));

    /* on: keys and the wheel pass and count as activity */
    CHECK(pm_key(&p, KEY_DOWN, PM_EV_PRESS, 1000) == PM_PASS);
    CHECK(pm_wheel(&p, 2, 1500) == PM_PASS);
    pm_tick(&p, 1500 + 29999);
    CHECK(!pm_is_off(&p));
    /* idle timeout, with the steps in order */
    reset_trace();
    pm_tick(&p, 1500 + 30000);
    CHECK(pm_is_off(&p) && p.st.timeouts == 1);
    CHECK(strcmp(trace, "H+B-S+W+C+!off") == 0);
    CHECK(!bl && sleep_ && hold && low && lw);

    /* off, default policy: play, left, right and the wheel pass without waking; others are dropped */
    CHECK(pm_key(&p, KEY_START, PM_EV_PRESS, 40000) == PM_PASS);
    CHECK(pm_key(&p, KEY_START, PM_EV_SHORT_RELEASE, 40100) == PM_PASS);
    CHECK(pm_key(&p, KEY_RIGHT, PM_EV_SHORT_RELEASE, 40200) == PM_PASS);
    CHECK(pm_key(&p, KEY_LEFT, PM_EV_LONG, 40300) == PM_PASS);
    CHECK(pm_wheel(&p, -3, 40400) == PM_PASS);
    CHECK(pm_key(&p, KEY_A, PM_EV_PRESS, 40500) == PM_DROP);
    CHECK(pm_key(&p, KEY_UP, PM_EV_SHORT_RELEASE, 40600) == PM_DROP);
    CHECK(pm_is_off(&p) && p.st.passed_off == 5 && p.st.dropped_off == 2);
    /* the idle timeout does not matter while off, and passed keys do not keep it alive later */
    pm_tick(&p, 900000);
    CHECK(pm_is_off(&p) && p.st.offs == 1);

    /* Power: the press is dropped, the short release toggles (on: steps in reverse, backlight last) */
    reset_trace();
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_PRESS, 900100) == PM_DROP);
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_SHORT_RELEASE, 900200) == PM_DROP);
    CHECK(!pm_is_off(&p));
    CHECK(strcmp(trace, "C-W-S-H-B+!on") == 0);
    CHECK(bl && !sleep_ && !hold && !low && !lw);
    CHECK(p.st.off_ms_total == 900200u - 31500u);
    /* the timer restarts at the wake */
    pm_tick(&p, 900200 + 29999);
    CHECK(!pm_is_off(&p));
    /* Power short release while on: off */
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_SHORT_RELEASE, 950000) == PM_DROP && pm_is_off(&p));
    /* a long Power press goes to the app on or off (power-off), and does not toggle */
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_LONG, 951000) == PM_PASS && pm_is_off(&p));
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_LONG_RELEASE, 953000) == PM_PASS && pm_is_off(&p));
    pm_screen(&p, 1, 954000);
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_LONG, 955000) == PM_PASS && !pm_is_off(&p));

    /* other_wakes: the first press of another key wakes and is swallowed with its release */
    struct pm_policy w = pm_policy_default;
    w.other_wakes = 1;
    pm_set_policy(&p, &w);
    pm_screen(&p, 0, 960000);
    CHECK(pm_key(&p, KEY_A, PM_EV_PRESS, 961000) == PM_DROP && !pm_is_off(&p) && p.st.wakes_by_other == 1);
    CHECK(pm_key(&p, KEY_A, PM_EV_LONG, 961500) == PM_DROP);
    CHECK(pm_key(&p, KEY_A, PM_EV_LONG_RELEASE, 962000) == PM_DROP);
    CHECK(pm_key(&p, KEY_A, PM_EV_PRESS, 963000) == PM_PASS);    /* the next press is the app's */
    /* ...but passed keys still pass while off without waking */
    pm_screen(&p, 0, 970000);
    CHECK(pm_key(&p, KEY_START, PM_EV_PRESS, 971000) == PM_PASS && pm_is_off(&p));

    /* a policy change while off keeps the steps that switched off (so waking undoes exactly those) */
    struct pm_policy s0 = pm_policy_stock[0];
    pm_set_policy(&p, &s0);
    reset_trace();
    pm_screen(&p, 1, 980000);
    CHECK(strcmp(trace, "C-W-S-H-B+!on") == 0);
    /* now the stock mode-0 steps: backlight only, the panel stays awake */
    reset_trace();
    pm_screen(&p, 0, 981000);
    CHECK(strcmp(trace, "H+B-!off") == 0);
    /* stock mode 0: right / left / A pass, play does not (the R-IN-3 gap), the wheel is blocked */
    CHECK(pm_key(&p, KEY_RIGHT, PM_EV_SHORT_RELEASE, 982000) == PM_PASS);
    CHECK(pm_key(&p, KEY_A, PM_EV_SHORT_RELEASE, 982100) == PM_PASS);
    CHECK(pm_key(&p, KEY_START, PM_EV_SHORT_RELEASE, 982200) == PM_DROP);
    CHECK(pm_wheel(&p, 1, 982300) == PM_DROP);
    /* stock mode 3: everything but B, wheel on */
    pm_set_policy(&p, &pm_policy_stock[3]);
    CHECK(pm_key(&p, KEY_B, PM_EV_PRESS, 983000) == PM_DROP);
    CHECK(pm_key(&p, KEY_UP, PM_EV_PRESS, 983100) == PM_PASS);
    CHECK(pm_wheel(&p, 1, 983200) == PM_PASS);
    /* mode 2: nothing but Power */
    pm_set_policy(&p, &pm_policy_stock[2]);
    CHECK(pm_key(&p, KEY_START, PM_EV_PRESS, 984000) == PM_DROP && pm_wheel(&p, 1, 984001) == PM_DROP);
    CHECK(pm_key(&p, PM_KEY_POWER, PM_EV_SHORT_RELEASE, 984100) == PM_DROP && !pm_is_off(&p));

    /* timeout 0 = never; pm_activity keeps the screen on, and does nothing while off */
    struct pm_policy never = pm_policy_default;
    never.off_after_ms = 0;
    pm_set_policy(&p, &never);
    pm_tick(&p, 0xF0000000u);
    CHECK(!pm_is_off(&p));
    pm_set_policy(&p, &pm_policy_default);
    pm_activity(&p, 2000000);
    pm_tick(&p, 2000000 + 29999);
    CHECK(!pm_is_off(&p));
    pm_tick(&p, 2000000 + 30000);
    CHECK(pm_is_off(&p));
    pm_activity(&p, 2100000);
    CHECK(pm_is_off(&p));
    /* the timer wraps with the 32-bit millisecond clock */
    pm_screen(&p, 1, 0xFFFFF000u);
    pm_tick(&p, 0xFFFFF000u + 29999u);
    CHECK(!pm_is_off(&p));
    pm_tick(&p, 0xFFFFF000u + 30000u);
    CHECK(pm_is_off(&p));
    /* repeated off / on requests change nothing */
    int c0 = changes;
    pm_screen(&p, 0, 1);
    CHECK(changes == c0);
    /* no hooks at all */
    struct pm q;
    pm_init(&q, 0, &pm_policy_default, 0);
    pm_tick(&q, 30000);
    CHECK(pm_is_off(&q));
    CHECK(pm_key(&q, PM_KEY_POWER, PM_EV_SHORT_RELEASE, 30001) == PM_DROP && !pm_is_off(&q));

    /* Power held: the press that started the player does not count, a new one does, once, after PM_HOLD_MS */
    struct pm_hold h = { 0 };
    for (uint32_t t = 0; t < 9000; t += 50) CHECK(!pm_power_hold(&h, 1, 0, t));
    CHECK(!pm_power_hold(&h, 0, 0, 9000));
    int hits = 0;
    uint32_t base = 0xFFFFFC00u, when = 0;       /* across the clock's wrap */
    for (uint32_t t = 0; t < 6000; t += 50) if (pm_power_hold(&h, 1, 0, base + t)) { hits++; when = t; }
    CHECK(hits == 1 && when == PM_HOLD_MS);
    /* let go early, then a second short press: nothing adds up */
    CHECK(!pm_power_hold(&h, 0, 0, 10000) && !pm_power_hold(&h, 1, 0, 10050) && !pm_power_hold(&h, 1, 0, 12000));
    CHECK(!pm_power_hold(&h, 0, 0, 12010) && !pm_power_hold(&h, 1, 0, 12050) && !pm_power_hold(&h, 1, 0, 14049));
    CHECK(pm_power_hold(&h, 1, 0, 14050));
    /* another key at any time in the press makes it a chord, also after that key is let go */
    CHECK(!pm_power_hold(&h, 0, 0, 20000) && !pm_power_hold(&h, 1, 0, 20050) && !pm_power_hold(&h, 1, 1, 21000));
    CHECK(!pm_power_hold(&h, 1, 0, 21100) && !pm_power_hold(&h, 1, 0, 25000));

    if (fails) { printf("%d of %d checks failed\n", fails, checks); return 1; }
    printf("ok %d\n", checks);
    return 0;
}
