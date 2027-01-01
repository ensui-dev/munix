/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M5b: input service, power-off and charge screen (M5 part 2; specs test_images.md T3, display_input.md
 * § Interfaces, peripherals.md § 1.1-1.5).
 *
 *  - The input service (services/input) turns the ladder, PLAYON and the wheel into events; this image shows
 *    every event and the lossless wheel count (a simulated 0-100 volume).
 *  - Boot: VBUS present -> charge screen, else the monitor; no VBUS and the battery at or below 3299 mV -> off
 *    (stock boot check).
 *  - Power (the wheel press) held 2 s: power-off as stock (goodbye, backlight off, panel sleep, POWERHOLD low).
 *    With VBUS present it goes to the charge screen instead (stock). The board drops power when the key is let go.
 *  - Charge screen: battery level (stock thresholds), mV, charging / full from GPIO2_3; a short Power press opens
 *    the monitor; unplugging powers off after 2 s.
 *  - 4.4 mm detect hunt, second try: the stock pull-ups on GPIO2_8 and GPIO0_13, and every other GPIO0-2 input
 *    and SAR-ADC channels 2-7 logged on change.
 * Never touches storage. Never drives GPIO1_0 (charge control).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/rk_adc.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D354231u                /* "M5B1" */
#define REC_POWEROFF  0x50u                      /* POWERHOLD dropped by our power-off */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code, boots;

static void record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- colours, line builder, log --------------------------------------------------- */
#define BLACK   RGB565(0, 0, 0)
#define WHITE   RGB565(255, 255, 255)
#define YELLOW  RGB565(255, 255, 0)
#define CYAN    RGB565(0, 255, 255)
#define GREEN   RGB565(0, 255, 0)
#define RED     RGB565(255, 64, 64)
#define GREY    RGB565(150, 150, 150)
#define DKGREY  RGB565(60, 60, 60)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s)
{
    while (*s && l->n < LINE_CH)
        l->s[l->n++] = *s++;
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_sdec(struct line *l, int32_t v, int w)
{
    l_str(l, v < 0 ? "-" : "+");
    l_dec(l, (uint32_t)(v < 0 ? -v : v), w);
}
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l)
{
    while (l->n < LINE_CH)
        l->s[l->n++] = ' ';
    l->s[l->n] = 0;
}

#define LOG_N 64u
static char logbuf[LOG_N][LINE_CH + 1];
static uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void log_begin_t(struct line *l, uint32_t t)
{
    l_init(l);
    l_dec(l, t / 1000u, 4);
    l_str(l, ".");
    l_dec(l, t % 1000u / 100u, 1);
    l_str(l, " ");
}
static void log_begin(struct line *l) { log_begin_t(l, now_ms()); }
static void log_end(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; log_begin(&l); l_str(&l, s); log_end(&l); }

/* ---- drawing ---------------------------------------------------------------------- */
#define CORNER_R 62                              /* glass layout rule, display_input.md § Panel controller */
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R)
        return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static void draw(int y, struct line *l, uint16_t fg)
{
    int x = inset(y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH)
        l->s[max] = 0;
    con_text(x, y, l->s, fg, BLACK, 1);
}
static void draw_big(int y, const char *s, uint16_t fg, int clear_w)  /* scale 2, centred */
{
    int n = 0;
    while (s[n])
        n++;
    if (clear_w)
        panel_fill((PANEL_W - clear_w) / 2, y, (PANEL_W + clear_w) / 2 - 1, y + 15, BLACK);
    con_text((PANEL_W - n * 12) / 2, y, s, fg, BLACK, 2);
}
static void clear_screen(void) { panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK); }

/* ---- board state -------------------------------------------------------------------- */
static int usb_present(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }
static void backlight(int on)
{
    gpio_write(BOARD_PIN_BACKLIGHT, on ? BOARD_BACKLIGHT_ACTIVE_HIGH : !BOARD_BACKLIGHT_ACTIVE_HIGH);
}
static const uint16_t bat_thr[5] = { 3450, 3540, 3666, 3774, 3964 };  /* peripherals.md § 1.3 */
static int bat_level(uint32_t mv)
{
    int n = 0;
    for (int i = 0; i < 5; i++)
        if (mv >= bat_thr[i])
            n++;
    return n > 0 ? n - 1 : 0;
}

/* other inputs: GPIO0-2 bits not otherwise shown, debounced over 3 looks; ADC 2-7 */
static const uint32_t other_mask[3] = {
    ~((1u << 11) | (1u << 13)),
    ~0u,
    ~((1u << 0) | (1u << 3) | (1u << 5) | (1u << 8) | (1u << 9)),
};
static uint32_t oth_last[3], oth_cand[3];
static int oth_run[3], oth_init;
static int adcx_last[8];

static void scan_other(void)
{
    static const uintptr_t base[3] = { RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
    struct line l;
    for (unsigned b = 0; b < 3; b++) {
        uint32_t v = REG32(base[b] + GPIO_EXT_PORT) & other_mask[b];
        if (!oth_init) { oth_last[b] = oth_cand[b] = v; continue; }
        if (v != oth_cand[b]) { oth_cand[b] = v; oth_run[b] = 1; continue; }
        if (v == oth_last[b] || ++oth_run[b] < 3) continue;
        uint32_t d = v ^ oth_last[b];
        for (unsigned i = 0; i < 32; i++) {
            if (!(d & (1u << i))) continue;
            log_begin(&l);
            l_str(&l, "GPIO");
            l_dec(&l, b, 1);
            l_str(&l, "_");
            l_dec(&l, i, 1);
            l_str(&l, (v >> i) & 1u ? " 0>1" : " 1>0");
            log_end(&l);
        }
        oth_last[b] = v;
    }
    for (unsigned ch = 2; ch < 8; ch++) {
        int c = input_adc_last(ch);
        if (c < 0) continue;
        if (!oth_init || c - adcx_last[ch] >= 64 || adcx_last[ch] - c >= 64) {
            if (oth_init) {
                log_begin(&l);
                l_str(&l, "ADC");
                l_dec(&l, ch, 1);
                l_str(&l, " ");
                l_dec(&l, (uint32_t)adcx_last[ch], 4);
                l_str(&l, ">");
                l_dec(&l, (uint32_t)c, 4);
                log_end(&l);
            }
            adcx_last[ch] = c;
        }
    }
    oth_init = 1;
}

struct pinwatch { const char *name; unsigned pin; int last; };
static struct pinwatch pwatch[] = {
    { "CHG", BOARD_PIN_CHARGER_STAT, -1 },
    { "CARD", BOARD_PIN_CARD_DETECT, -1 },
    { "HPB 3.5 0_13", BOARD_PIN_HP_DETECT_B, -1 },
    { "HPA 2_8", BOARD_PIN_HP_DETECT_A, -1 },
};
static uint32_t usb_last = 0xFFu;

static void watch_pins(void)
{
    struct line l;
    uint32_t u = GRF_REG(GRF_SOC_USB_STATUS) & 0xFu;
    if (u != usb_last) {
        if (usb_last != 0xFFu) {
            log_begin(&l);
            l_str(&l, "USB ");
            l_hex(&l, usb_last, 1);
            l_str(&l, ">");
            l_hex(&l, u, 1);
            log_end(&l);
        }
        usb_last = u;
    }
    for (unsigned i = 0; i < sizeof pwatch / sizeof pwatch[0]; i++) {
        int v = gpio_read(pwatch[i].pin);
        if (v != pwatch[i].last) {
            if (pwatch[i].last >= 0) {
                log_begin(&l);
                l_str(&l, pwatch[i].name);
                l_str(&l, v ? " 0>1" : " 1>0");
                log_end(&l);
            }
            pwatch[i].last = v;
        }
    }
}

/* ---- screens -------------------------------------------------------------------------- */
enum mode { M_MONITOR, M_CHARGE };
static enum mode mode;
static int vol = 50;
static int32_t wheel_total, wheel_pending;
static uint32_t wheel_last_ms;
static uint32_t a_press_ms;
static int a_held, a_done;
static uint32_t shown = 0xFFFFFFFFu;
static int off_latch;

static void monitor_draw(void)
{
    struct line l;
    struct input_stats s;
    input_get_stats(&s);
    uint32_t mv = input_battery_mv();

    l_init(&l);
    l_str(&l, "M5B INPUT T ");
    l_dec(&l, now_ms() / 1000u, 5);
    l_str(&l, " PREV ");
    l_hex(&l, prev_code, 2);
    l_str(&l, " BOOT ");
    l_dec(&l, boots, 1);
    draw(6, &l, WHITE);

    l_init(&l);
    l_str(&l, "BAT ");
    l_dec(&l, mv, 4);
    l_str(&l, " L");
    l_dec(&l, (uint32_t)bat_level(mv), 1);
    l_str(&l, " USB ");
    l_hex(&l, usb_last, 1);
    l_str(&l, " CHG ");
    l_dec(&l, (uint32_t)pwatch[0].last, 1);
    l_str(&l, " CARD ");
    l_dec(&l, (uint32_t)pwatch[1].last, 1);
    l_str(&l, " 3.5 ");
    l_dec(&l, (uint32_t)pwatch[2].last, 1);
    draw(18, &l, WHITE);

    l_init(&l);
    int k = input_key_down();
    l_str(&l, "KEY ");
    l_str(&l, input_key_name((unsigned)k));
    l_pad(&l);
    l.n = 16;
    l.s[l.n] = 0;
    uint32_t ph = input_power_held_ms();
    l_str(&l, "POWER ");
    l_dec(&l, (uint32_t)input_power_down(), 1);
    l_str(&l, " HELD ");
    l_dec(&l, ph, 5);
    l_str(&l, " MS");
    draw(28, &l, (k != KEY_NONE || input_power_down()) ? YELLOW : WHITE);

    l_init(&l);
    l_str(&l, "WHEEL ");
    l_sdec(&l, wheel_total, 4);
    l_str(&l, " VOL ");
    l_dec(&l, (uint32_t)vol, 3);
    l_str(&l, " INVALID ");
    l_dec(&l, s.wheel_invalid, 1);
    l_str(&l, " MASKED ");
    l_dec(&l, s.wheel_masked, 1);
    draw(38, &l, WHITE);

    l_init(&l);
    l_str(&l, "EVENTS ");
    l_dec(&l, s.events, 4);
    l_str(&l, " DROP ");
    l_dec(&l, s.dropped, 1);
    l_str(&l, " GLITCH ");
    l_dec(&l, s.glitches, 1);
    l_str(&l, " ADC ERR ");
    l_dec(&l, s.adc_errors, 1);
    draw(48, &l, WHITE);

    l_init(&l);
    l_str(&l, "X4 ");
    l_sdec(&l, s.wheel_x4, 4);
    l_str(&l, " A");
    l_dec(&l, s.wheel_state & 1u, 1);
    l_str(&l, " B");
    l_dec(&l, (s.wheel_state >> 1) & 1u, 1);
    l_str(&l, " HPA ");
    l_dec(&l, (uint32_t)pwatch[3].last, 1);
    l_str(&l, " (PULL-UPS ON)");
    draw(58, &l, WHITE);

    l_init(&l);
    if (ph >= 5000u) {
        l_str(&l, "POWER HELD ");
        l_dec(&l, ph / 1000u, 1);
        l_str(&l, " S: HW RESET AT ~8 S");
        draw(68, &l, RED);
    } else {
        l_str(&l, "HOLD WHEEL 2S: OFF  HOLD A 3S: CLEAR");
        draw(68, &l, CYAN);
    }
    l_init(&l);
    l_str(&l, usb_present() ? "TAP WHEEL: CHARGE SCREEN" : "");
    draw(80, &l, CYAN);

    uint32_t h = log_head;
    if (h != shown) {
        shown = h;
        for (int i = 0; i < 16; i++) {
            int32_t j = (int32_t)h - 16 + i;
            l_init(&l);
            if (j >= 0 && (uint32_t)j + LOG_N > h)
                l_str(&l, logbuf[(uint32_t)j % LOG_N]);
            draw(92 + 8 * i, &l, i == 15 ? GREEN : GREY);
        }
    }
}

/* battery outline 88..215 x 76..139, four bars */
#define BX0 88
#define BX1 207
#define BY0 76
#define BY1 139
static int chg_frame;
static int bars_shown = -1;
static int title_shown = -1;

static void charge_static(void)
{
    clear_screen();
    panel_fill(BX0, BY0, BX1, BY0 + 3, WHITE);
    panel_fill(BX0, BY1 - 3, BX1, BY1, WHITE);
    panel_fill(BX0, BY0, BX0 + 3, BY1, WHITE);
    panel_fill(BX1 - 3, BY0, BX1, BY1, WHITE);
    panel_fill(BX1 + 1, BY0 + 20, BX1 + 8, BY1 - 20, WHITE);
    struct line l;
    l_init(&l);
    l_str(&l, "TAP WHEEL: MONITOR   UNPLUG: OFF IN 2 S");
    con_text((PANEL_W - l.n * 6) / 2, 196, l.s, CYAN, BLACK, 1);
    l_init(&l);
    l_str(&l, "M5B CHARGE  PREV ");
    l_hex(&l, prev_code, 2);
    l_str(&l, " BOOT ");
    l_dec(&l, boots, 1);
    con_text((PANEL_W - l.n * 6) / 2, 208, l.s, GREY, BLACK, 1);
    bars_shown = -1;
    title_shown = -1;
}

static void charge_draw(void)
{
    uint32_t mv = input_battery_mv();
    int usb = usb_present(), full = usb && pwatch[0].last == 1;
    int lvl = bat_level(mv);
    /* redraw the title only when it changes (R1: clearing and redrawing it every 100 ms made it flicker) */
    int title = !usb ? 0 : full ? 1 : 2;
    if (title != title_shown) {
        draw_big(28, title == 0 ? "NO USB POWER" : title == 1 ? "FULL" : "CHARGING",
                 title == 0 ? RED : title == 1 ? GREEN : YELLOW, 240);
        title_shown = title;
    }

    /* stock animates while charging (the reading is inflated by the charge current) */
    int bars = lvl;
    if (usb && !full) {
        chg_frame++;                             /* 100 ms ticks: one bar more every 0.5 s, up to 4 */
        bars = lvl + (chg_frame / 5) % (5 - lvl);
    } else if (full) {
        bars = 4;
    }
    if (bars != bars_shown) {
        for (int i = 0; i < 4; i++) {
            int x0 = BX0 + 8 + i * 28, x1 = x0 + 23;
            panel_fill(x0, BY0 + 8, x1, BY1 - 8, i < bars ? (lvl == 0 && !usb ? RED : GREEN) : DKGREY);
        }
        bars_shown = bars;
    }
    char b[12];
    struct line l;
    l_init(&l);
    l_str(&l, con_dec(b, mv, 4));
    l_str(&l, " MV  LEVEL ");
    l_dec(&l, (uint32_t)lvl, 1);
    draw_big(156, l.s, WHITE, 0);
}

static void enter_mode(enum mode m)
{
    mode = m;
    clear_screen();
    shown = 0xFFFFFFFFu;
    if (m == M_CHARGE)
        charge_static();
    log_msg(m == M_CHARGE ? "CHARGE SCREEN" : "MONITOR");
}

/* ---- power-off (peripherals.md § 1.2, our order) ------------------------------------------ */
static void power_off(const char *why)
{
    struct line l;
    log_begin(&l);
    l_str(&l, "POWER OFF: ");
    l_str(&l, why);
    log_end(&l);
    if (usb_present()) {                         /* stock step 3: VBUS holds the board anyway */
        log_msg("USB PRESENT: CHARGE SCREEN INSTEAD");
        enter_mode(M_CHARGE);
        return;
    }
    clear_screen();
    draw_big(104, "GOODBYE", WHITE, 0);
    k_sleep(500u * MS);
    backlight(0);
    panel_sleep(1);
    record(REC_POWEROFF);
    gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
    /* Still running: PLAYON (the key still held) or VBUS holds the supply. */
    uint32_t released_ms = 0;
    for (;;) {
        k_sleep(100u * MS);
        struct input_event ev;
        while (input_get(&ev)) {}
        if (usb_present()) {
            gpio_write(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
            record(0);
            panel_sleep(0);
            backlight(1);
            log_msg("USB PLUGGED DURING OFF: CHARGE SCREEN");
            enter_mode(M_CHARGE);
            return;
        }
        if (input_power_down()) {
            released_ms = 0;
            continue;
        }
        released_ms += 100u;
        if (released_ms >= 3000u) {              /* nothing should hold it now */
            gpio_write(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
            record(0);
            panel_sleep(0);
            backlight(1);
            log_msg("STILL ON 3 S AFTER THE KEY WAS LET GO");
            enter_mode(M_MONITOR);
            return;
        }
    }
}

/* ---- app task ----------------------------------------------------------------------------- */
static struct k_task t_app;

static void log_event(const struct input_event *e)
{
    struct line l;
    log_begin_t(&l, e->t_ms);
    l_str(&l, input_key_name(e->key));
    l_str(&l, " ");
    l_str(&l, input_type_name(e->type));
    if (e->type == INPUT_PRESS && e->key != INPUT_KEY_POWER) {
        l_str(&l, " ");
        l_dec(&l, e->aux, 3);
    } else if (e->type == INPUT_SHORT_RELEASE || e->type == INPUT_LONG_RELEASE) {
        l_str(&l, " ");
        l_dec(&l, (uint32_t)e->aux * 10u, 1);
        l_str(&l, " MS");
    }
    log_end(&l);
}

static void app_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    clear_screen();
    backlight(1);
    input_adc_watch(0xFCu);

    k_sleep(250u * MS);                          /* 16+ battery samples */
    struct line l;
    log_begin(&l);
    l_str(&l, "START USB");
    l_dec(&l, (uint32_t)usb_present(), 1);
    l_str(&l, " BAT ");
    l_dec(&l, input_battery_mv(), 4);
    l_str(&l, " PREV");
    l_hex(&l, prev_code, 2);
    l_str(&l, " BOOT");
    l_dec(&l, boots, 1);
    log_end(&l);
    watch_pins();
    if (prev_code == REC_POWEROFF)
        log_msg("LAST RUN ENDED IN OUR POWER-OFF");
    if (!usb_present() && input_battery_mv() <= 3299u) {
        draw_big(104, "BATTERY LOW", RED, 0);
        k_sleep(1000u * MS);
        power_off("BATTERY AT BOOT <= 3299 MV");
    }
    enter_mode(usb_present() ? M_CHARGE : M_MONITOR);

    uint32_t unplug_ms = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 100u * MS, &got);
        uint32_t t = now_ms();

        struct input_event e;
        while (input_get(&e)) {
            if (mode == M_MONITOR)
                log_event(&e);
            if (e.key == KEY_A) {
                if (e.type == INPUT_PRESS) { a_held = 1; a_done = 0; a_press_ms = e.t_ms; }
                if (e.type >= INPUT_SHORT_RELEASE) a_held = 0;
            }
            if (e.key == INPUT_KEY_POWER && e.type == INPUT_SHORT_RELEASE) {
                if (mode == M_CHARGE)
                    enter_mode(M_MONITOR);
                else if (usb_present())
                    enter_mode(M_CHARGE);
            }
        }
        if (a_held && !a_done && t - a_press_ms >= 3000u && mode == M_MONITOR) {
            a_done = 1;
            input_clear_stats();
            wheel_total = 0;
            log_msg("COUNTERS CLEARED");
        }

        int32_t d = input_wheel_take();
        if (d) {
            wheel_total += d;
            wheel_pending += d;
            wheel_last_ms = t;
            vol += d;
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
        }
        if (wheel_pending && t - wheel_last_ms >= 300u) {
            if (mode == M_MONITOR) {
                log_begin(&l);
                l_str(&l, "WHEEL ");
                l_sdec(&l, wheel_pending, 2);
                l_str(&l, " TOTAL ");
                l_sdec(&l, wheel_total, 3);
                l_str(&l, " VOL ");
                l_dec(&l, (uint32_t)vol, 1);
                log_end(&l);
            }
            wheel_pending = 0;
        }

        /* stock: power-off after 2 s; once per hold (M5b R1 re-triggered every 100 ms while the key stayed
           down with USB present, redrawing the charge screen until the 8 s hardware reset) */
        if (!input_power_down())
            off_latch = 0;
        if (!off_latch && input_power_held_ms() >= 2000u) {
            off_latch = 1;
            power_off("POWER HELD 2 S");
            unplug_ms = 0;
            continue;
        }

        watch_pins();
        scan_other();

        if (mode == M_CHARGE) {
            if (!usb_present()) {
                unplug_ms += 100u;
                if (unplug_ms >= 2000u) {
                    unplug_ms = 0;
                    power_off("UNPLUGGED ON THE CHARGE SCREEN");
                    continue;
                }
            } else {
                unplug_ms = 0;
            }
            charge_draw();
        } else {
            unplug_ms = 0;
            monitor_draw();
        }
    }
}

/* ---- start --------------------------------------------------------------------------------- */
static uint32_t s_app[768] __attribute__((aligned(8)));

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

static const struct k_task_def app_def = { "app", app_entry, 0, s_app, 768, 12 };

static void pins(void)
{
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);                 /* read only; its reset is left as found */
    gpio_set_input(BOARD_PIN_CHARGER_STAT);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    gpio_set_input(BOARD_PIN_HP_DETECT_A);
    gpio_set_input(BOARD_PIN_HP_DETECT_B);
    /* GPIO2 port A: pins 0 (wheel A), 3 (charge full), 5 (PLAYON) -> function 0 */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0CC3u, 0u);
    /* GPIO2 port B: pins 8 (hp detect A), 9 (wheel B) */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Fu, 0u);
    /* GPIO0 port B: pins 11 (card detect), 13 (hp detect B) */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0CC0u, 0u);
    /* pulls (1 = disabled): off on wheel A, PLAYON, wheel B (stock); ON on both headphone
       detect pins (stock pull-ups; M5 ran without them and found no 4.4 mm detect) */
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x03u << 16) | 0x02u;   /* bit 0 GPIO2_8 on, bit 1 GPIO2_9 off */
    GRF_REG(GRF_PULL(0, 1)) = (0x20u << 16) | 0x00u;   /* bit 5 GPIO0_13 on */
}

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();

    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    pins();

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        boots = ++persist->boots;
    } else {
        prev_code = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_app, &app_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_app, BIT_INPUT);

    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);

    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    record(0x20u | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    record(0x30u | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}
