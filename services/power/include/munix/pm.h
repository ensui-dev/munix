/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Power manager: screen on / off, the key policy while the screen is off (pocket control), the idle timeout, and
 * the power-saving steps around them. Hardware-free (host-tested): the steps are hooks the image supplies.
 * MUNIX specs display_input.md § Screen off, wake, standby; § Screen-Off Button Settings; R-IN-3.
 *
 * Differences from the stock firmware, by design (docs/design_review.md P1-P3):
 *  - the default policy lets play/pause through together with prev / next and the wheel (stock mode 0 lacks
 *    play/pause, R-IN-3);
 *  - the panel can sleep while the screen is off (stock only switches the backlight off; the panel keeps its
 *    picture in sleep, so waking needs no redraw);
 *  - the core clock can drop while the screen is off (T14: playback fine at 50 MHz).
 */
#ifndef MUNIX_PM_H
#define MUNIX_PM_H

#include <stdint.h>

/* key bits use the board's key numbers (enum board_key); PM_KEY_POWER is the Power key */
#define PM_KEY(k)        (1u << (k))
#define PM_KEY_POWER     15u

struct pm_ops {                                  /* any may be NULL */
    void (*backlight)(int on);
    void (*panel_sleep)(int on);                 /* panel standby while off (SLPIN / SLPOUT) */
    void (*display_hold)(int hold);              /* no flushes while off; resume (and flush once) on wake */
    void (*clock_low)(int low);                  /* core clock down while off */
    void (*input_lowwake)(int on);               /* input sampling at rest */
    void (*changed)(int off);                    /* after every change, last: the image redraws or logs */
};

struct pm_policy {
    uint16_t pass_keys;                          /* keys passed to the app while off, without waking */
    uint8_t wheel;                               /* the wheel passes while off */
    uint8_t other_wakes;                         /* any other key wakes (that press is swallowed) */
    uint8_t panel_sleep, clock_low, lowwake;     /* steps used while off */
    uint32_t off_after_ms;                       /* idle timeout; 0 = never */
};

enum pm_verdict { PM_DROP = 0, PM_PASS = 1 };
enum pm_event { PM_EV_PRESS = 1, PM_EV_LONG, PM_EV_REPEAT, PM_EV_SHORT_RELEASE, PM_EV_LONG_RELEASE };

struct pm_stats {
    uint32_t offs, ons, timeouts, passed_off, dropped_off, wakes_by_other;
    uint32_t off_ms_total;                       /* time spent off, up to the last change */
};

struct pm {
    const struct pm_ops *ops;
    struct pm_policy pol;
    uint8_t off;
    uint8_t swallow_key;                         /* 1 + key whose press woke the screen: its later events dropped */
    uint8_t did_sleep, did_low, did_lowwake;     /* the steps taken at the last switch-off: undone on wake */
    uint32_t last_activity_ms, off_since_ms;
    struct pm_stats st;
};

void pm_init(struct pm *p, const struct pm_ops *ops, const struct pm_policy *pol, uint32_t now_ms);
/* a key event (key: board key number, or PM_KEY_POWER; type: enum pm_event): PM_PASS = give it to the app */
int pm_key(struct pm *p, unsigned key, unsigned type, uint32_t now_ms);
/* wheel detents: PM_PASS = apply them */
int pm_wheel(struct pm *p, int32_t detents, uint32_t now_ms);
/* the idle timeout; call at least every few hundred ms */
void pm_tick(struct pm *p, uint32_t now_ms);
/* explicit control (a menu item, an app); also resets the idle timer */
void pm_screen(struct pm *p, int on, uint32_t now_ms);
/* activity that is not a key (a track change the user asked for, USB attached): keeps the screen on */
void pm_activity(struct pm *p, uint32_t now_ms);
void pm_set_policy(struct pm *p, const struct pm_policy *pol);
/* Power held alone for PM_HOLD_MS: 1 once per press, for the owner to switch the player off (screen on or off). Call it
   every few ms to 100 ms with the debounced state; other = any other key is down. A press with another key in it is a
   chord and never counts; neither does the press that started the player. Zeroed = ready */
#define PM_HOLD_MS 2000u
struct pm_hold { uint32_t since_ms; uint8_t armed, spoiled, down; };
int pm_power_hold(struct pm_hold *h, int power_down, int other, uint32_t now_ms);
static inline int pm_is_off(const struct pm *p) { return p->off; }

/* presets: MUNIX's default, and the stock firmware's four modes for comparison [AP30 display_input.md] */
extern const struct pm_policy pm_policy_default;
extern const struct pm_policy pm_policy_stock[4];

#endif
