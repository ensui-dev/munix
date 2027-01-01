/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M5 self-test: live input and power monitor (specs test_images.md T3,
 * display_input.md § Key ladder / Power key / Volume wheel, peripherals.md
 * § 1 Power; open questions DI-8, DI-9, DI-10, DI-12).
 *
 * Runs until power-off; nothing is timed. Two tasks:
 *  - sampler (1 kHz): key ladder on ADC ch 1 every 1 ms, battery on ch 0 every
 *    10 ms, Power key (PLAYON), VBUS status, charger-full, card and headphone
 *    detect pins. Key presses are timed (time to a stable slot, bounces,
 *    min / max code, hold time) and every change goes to the event log.
 *  - ui (low priority): draws the live values and the last 16 log lines.
 * The wheel is counted twice, independently:
 *  - SysTick at 10 kHz samples both phases (x4 quadrature decoding; a sample
 *    where both phases changed is counted as "invalid" = a lost step),
 *  - GPIO2 edge interrupts on both phases (polarity flipped at each edge).
 * A turn that stops for 150 ms closes a "burst": its edges per phase and the
 * phase that moved first go to the log (edges per detent, direction).
 *
 * Hold B 3 s: power-off sequence (backlight off, panel sleep, POWERHOLD low);
 * if the board is still powered 1 s later (USB or Power key holding the
 * supply), it says so and carries on. Hold A 3 s: clear the counters.
 * Holding Power about 8 s fires the board's hardware reset (not ours).
 * Never touches storage.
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

#define MS K_TICKS_PER_MS
#define US (K_TICKS_PER_MS / 1000u)

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D354931u                /* "M5I1" */
#define REC_POWEROFF  0x50u                      /* POWERHOLD dropped by the B test */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code, boots;

static void record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- colours ---------------------------------------------------------------------- */
#define BLACK   RGB565(0, 0, 0)
#define WHITE   RGB565(255, 255, 255)
#define YELLOW  RGB565(255, 255, 0)
#define CYAN    RGB565(0, 255, 255)
#define GREEN   RGB565(0, 255, 0)
#define RED     RGB565(255, 64, 64)
#define GREY    RGB565(150, 150, 150)

/* ---- small line builder (no libc) -------------------------------------------------- */
#define LINE_CH 49                               /* 296 px / 6 px per cell */
struct line { char s[LINE_CH + 1]; int n; };

static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s)
{
    while (*s && l->n < LINE_CH)
        l->s[l->n++] = *s++;
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v, int w)
{
    char b[12];
    l_str(l, con_dec(b, v, w));
}
static void l_sdec(struct line *l, int32_t v, int w)
{
    l_str(l, v < 0 ? "-" : "+");
    l_dec(l, (uint32_t)(v < 0 ? -v : v), w);
}
static void l_hex(struct line *l, uint32_t v, int w)
{
    char b[12];
    l_str(l, con_hex(b, v, w));
}
static void l_pad(struct line *l)               /* fill to the full width */
{
    while (l->n < LINE_CH)
        l->s[l->n++] = ' ';
    l->s[l->n] = 0;
}

/* ---- event log: written by the sampler, read by the ui ----------------------------- */
#define LOG_N 64u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;               /* entries written so far */

static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }

static struct line *log_begin(struct line *l)
{
    l_init(l);
    uint32_t t = now_ms();
    l_dec(l, t / 1000u, 4);
    l_str(l, ".");
    l_dec(l, t % 1000u / 100u, 1);
    l_str(l, " ");
    return l;
}
static void log_end(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    cpu_dsb();
    log_head = log_head + 1u;
}

/* ---- wheel: SysTick sampler and GPIO2 edge interrupts ------------------------------- */
#define WHEEL_A_BIT GPIO_PIN_NUM(BOARD_PIN_WHEEL_A)
#define WHEEL_B_BIT GPIO_PIN_NUM(BOARD_PIN_WHEEL_B)
#define WHEEL_MASK  ((1u << WHEEL_A_BIT) | (1u << WHEEL_B_BIT))
#define SAMPLE_HZ   10000u
#define PRIO_FAST   0x20u                        /* above the kernel's BASEPRI 0x40 */
#define IRQ_GPIO2   36u
#define BURST_GAP   1500u                        /* samples = 150 ms */

struct wheel {
    uint32_t samples;                            /* SysTick count */
    uint32_t ea, eb;                             /* phase edges seen by the sampler */
    uint32_t invalid;                            /* both phases changed in one sample */
    int32_t  pos;                                /* x4 quadrature position */
    uint32_t x2_a, x2_b;                         /* stock-style decoding on phase A */
    uint32_t ia, ib;                             /* edges seen by the GPIO interrupt */
    uint32_t min_edge;                           /* shortest edge-to-edge time (ticks) */
    /* current burst */
    uint32_t last_edge, b_ea, b_eb;
    int32_t  b_pos;
    uint8_t  b_first;                            /* 1 = A moved first, 2 = B */
    uint8_t  b_open;
    uint8_t  state;                              /* bit 0 A, bit 1 B */
};
static volatile struct wheel wh;
static k_time_t last_irq_edge;

/* x4 decoding: index = old << 2 | new; +1 / -1 for one valid step, 0 otherwise */
static const int8_t quad[16] = { 0, +1, -1, 0, -1, 0, 0, +1, +1, 0, 0, -1, 0, -1, +1, 0 };

static inline uint8_t wheel_read(void)
{
    uint32_t v = REG32(RK_GPIO2_BASE + GPIO_EXT_PORT);
    return (uint8_t)(((v >> WHEEL_A_BIT) & 1u) | (((v >> WHEEL_B_BIT) & 1u) << 1));
}

void SysTick_Handler(void)
{
    uint8_t s = wheel_read(), o = wh.state;
    wh.samples++;
    if (s == o)
        return;
    uint8_t ch = (uint8_t)(s ^ o);
    if (ch == 3u) {
        wh.invalid++;
    } else {
        wh.pos += quad[(o << 2) | s];
        wh.b_pos += quad[(o << 2) | s];
    }
    if (ch & 1u) {
        wh.ea++;
        wh.b_ea++;
        /* stock rule: each change of A is a step; A != B after it = "A" direction */
        if (((s ^ (s >> 1)) & 1u))
            wh.x2_a++;
        else
            wh.x2_b++;
    }
    if (ch & 2u) {
        wh.eb++;
        wh.b_eb++;
    }
    if (!wh.b_open) {
        wh.b_open = 1;
        wh.b_first = (ch & 1u) ? 1u : 2u;
        if (ch == 3u)
            wh.b_first = 3u;
    }
    wh.last_edge = wh.samples;
    wh.state = s;
}

void rk_irq36_handler(void)
{
    uintptr_t g = RK_GPIO2_BASE;
    uint32_t st = REG32(g + GPIO_INT_STATUS) & WHEEL_MASK;
    REG32(g + GPIO_EOI) = st;
    uint32_t lvl = REG32(g + GPIO_EXT_PORT);
    /* next edge: the opposite of the level now */
    uint32_t pol = REG32(g + GPIO_INT_POLARITY);
    pol = (pol & ~WHEEL_MASK) | (~lvl & WHEEL_MASK);
    REG32(g + GPIO_INT_POLARITY) = pol;
    if (st & (1u << WHEEL_A_BIT))
        wh.ia++;
    if (st & (1u << WHEEL_B_BIT))
        wh.ib++;
    if (st) {
        k_time_t t = port_now();
        uint32_t d = (uint32_t)(t - last_irq_edge);
        if (last_irq_edge && d < wh.min_edge)
            wh.min_edge = d;
        last_irq_edge = t;
    }
}

static void wheel_start(uint32_t core_hz)
{
    wh.state = wheel_read();
    wh.min_edge = 0xFFFFFFFFu;
    uintptr_t g = RK_GPIO2_BASE;
    REG32(g + GPIO_INTEN) &= ~WHEEL_MASK;
    REG32(g + GPIO_INTMASK) &= ~WHEEL_MASK;
    REG32(g + GPIO_INTTYPE_LEVEL) |= WHEEL_MASK;   /* edge */
    REG32(g + GPIO_DEBOUNCE) &= ~WHEEL_MASK;
    uint32_t lvl = REG32(g + GPIO_EXT_PORT);
    REG32(g + GPIO_INT_POLARITY) = (REG32(g + GPIO_INT_POLARITY) & ~WHEEL_MASK) | (~lvl & WHEEL_MASK);
    REG32(g + GPIO_EOI) = WHEEL_MASK;
    REG32(g + GPIO_INTEN) |= WHEEL_MASK;
    REG8(NVIC_IPR_BYTE(IRQ_GPIO2)) = PRIO_FAST;
    REG32(NVIC_ICPR(IRQ_GPIO2 / 32u)) = 1u << (IRQ_GPIO2 % 32u);
    REG32(NVIC_ISER(IRQ_GPIO2 / 32u)) = 1u << (IRQ_GPIO2 % 32u);

    /* SysTick: SHPR3 bits 31:24 */
    REG32(SCB_SHPR3) = (REG32(SCB_SHPR3) & 0x00FFFFFFu) | ((uint32_t)PRIO_FAST << 24);
    REG32(SYST_RVR) = core_hz / SAMPLE_HZ - 1u;
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
}

static void wheel_clear(void)
{
    uint32_t c = port_crit_enter();
    REG32(SYST_CSR) = 0;
    REG32(NVIC_ICER(IRQ_GPIO2 / 32u)) = 1u << (IRQ_GPIO2 % 32u);
    wh.ea = wh.eb = wh.invalid = wh.x2_a = wh.x2_b = wh.ia = wh.ib = 0;
    wh.pos = 0;
    wh.min_edge = 0xFFFFFFFFu;
    wh.b_open = 0;
    wh.b_ea = wh.b_eb = 0;
    wh.b_pos = 0;
    last_irq_edge = 0;
    REG32(NVIC_ISER(IRQ_GPIO2 / 32u)) = 1u << (IRQ_GPIO2 % 32u);
    REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
    port_crit_exit(c);
}

/* close a burst after BURST_GAP quiet samples (called from the sampler task) */
static void wheel_burst(void)
{
    if (!wh.b_open || wh.samples - wh.last_edge < BURST_GAP)
        return;
    REG32(SYST_CSR) &= ~SYST_CSR_TICKINT;        /* hold the sampler while copying */
    uint32_t ea = wh.b_ea, eb = wh.b_eb, f = wh.b_first;
    int32_t p = wh.b_pos;
    wh.b_open = 0;
    wh.b_ea = wh.b_eb = 0;
    wh.b_pos = 0;
    REG32(SYST_CSR) |= SYST_CSR_TICKINT;
    struct line l;
    log_begin(&l);
    l_str(&l, "WHL ");
    l_sdec(&l, p, 3);
    l_str(&l, " A");
    l_dec(&l, ea, 3);
    l_str(&l, " B");
    l_dec(&l, eb, 3);
    l_str(&l, f == 1u ? " 1ST A" : f == 2u ? " 1ST B" : " 1ST AB");
    log_end(&l);
}

/* ---- key ladder ------------------------------------------------------------------- */
struct ladder_range { uint16_t lo, hi; uint8_t key; };
static const struct ladder_range ladder[BOARD_KEY_LADDER_N] = BOARD_KEY_LADDER_INIT;
static const char *const key_name[KEY_COUNT] = BOARD_KEY_NAMES_INIT;

static int classify(int code)                    /* KEY_NONE (released), key, or -1 (gap) */
{
    if (code >= (int)BOARD_KEY_RELEASED)
        return KEY_NONE;
    for (unsigned i = 0; i < BOARD_KEY_LADDER_N; i++)
        if (code >= ladder[i].lo && code <= ladder[i].hi)
            return ladder[i].key;
    return -1;
}

struct press {
    int active, stable_key, slot, run, bounces, rel_run, hold_done;
    uint32_t t_start, t_stable, t_last;
    int min, max;
};
static struct press pr;

/* live values for the ui */
static volatile int v_adc1, v_adc0, v_key = KEY_NONE, v_min, v_max;
static volatile uint32_t v_bat_mv, v_adc_to, v_hold_ms;
static volatile int v_pwr, v_chg, v_card, v_hpa, v_hpb;
static volatile uint32_t v_usb;
static volatile uint32_t v_tick_hz;
static volatile uint32_t v_pwr_ms;               /* current Power hold time */
static volatile int v_poweroff;                  /* 1 while the B test runs */

static void key_sample(int code, uint32_t t)
{
    int c = classify(code);
    if (!pr.active) {
        if (c == KEY_NONE)
            return;
        pr.active = 1;
        pr.stable_key = KEY_NONE;
        pr.slot = c;
        pr.run = 1;
        pr.bounces = 0;
        pr.rel_run = 0;
        pr.hold_done = 0;
        pr.t_start = t;
        pr.t_stable = 0;
        pr.min = pr.max = code;
        return;
    }
    if (code < pr.min) pr.min = code;
    if (code > pr.max && c != KEY_NONE) pr.max = code;
    if (c == KEY_NONE) {
        if (++pr.rel_run < 3)
            return;
        struct line l;                           /* released for 3 samples: log the press */
        log_begin(&l);
        l_str(&l, pr.stable_key != KEY_NONE ? key_name[pr.stable_key] : "?");
        l_str(&l, " T");
        l_dec(&l, pr.t_stable, 1);
        l_str(&l, " B");
        l_dec(&l, (uint32_t)pr.bounces, 1);
        l_str(&l, " ");
        l_dec(&l, (uint32_t)pr.min, 3);
        l_str(&l, "-");
        l_dec(&l, (uint32_t)pr.max, 3);
        l_str(&l, " H");
        l_dec(&l, t - 2u - pr.t_start, 1);
        log_end(&l);
        pr.active = 0;
        v_key = KEY_NONE;
        return;
    }
    if (pr.rel_run) {                            /* came back before the release counted */
        pr.bounces++;
        pr.rel_run = 0;
    }
    if (c == pr.slot) {
        pr.run++;
    } else {
        pr.bounces++;
        pr.slot = c;
        pr.run = 1;
    }
    /* The code ramps down through higher slots while a key goes down (M5 run 1): the key is the
       lowest slot that stays for 3 samples, and T is the time until that slot is reached. */
    if (pr.run >= 3 && c > 0 && (pr.stable_key == KEY_NONE || c < pr.stable_key)) {
        pr.stable_key = c;
        pr.t_stable = t - 2u - pr.t_start;       /* first of the 3 equal samples */
        v_key = c;
    }
    v_min = pr.min;
    v_max = pr.max;
    v_hold_ms = t - pr.t_start;
}

/* ---- power-off test ----------------------------------------------------------------- */
static void backlight(int on) { gpio_write(BOARD_PIN_BACKLIGHT, on ? BOARD_BACKLIGHT_ACTIVE_HIGH : !BOARD_BACKLIGHT_ACTIVE_HIGH); }

static int usb_present(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }

static void power_off_test(void)
{
    struct line l;
    log_begin(&l);
    l_str(&l, "POWER OFF, USB ");
    l_dec(&l, (uint32_t)usb_present(), 1);
    l_str(&l, " PWR ");
    l_dec(&l, (uint32_t)gpio_read(BOARD_PIN_POWER_KEY), 1);
    log_end(&l);
    v_poweroff = 1;                              /* the ui stops drawing */
    k_sleep(100u * MS);
    backlight(0);
    panel_sleep(1);
    k_sleep(200u * MS);
    record(REC_POWEROFF);
    gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
    k_sleep(1000u * MS);
    /* still running: something else holds the supply */
    int usb = usb_present(), pwr = gpio_read(BOARD_PIN_POWER_KEY);
    gpio_write(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    record(0);
    panel_sleep(0);
    log_begin(&l);
    l_str(&l, "STILL ON 1S LATER, USB ");
    l_dec(&l, (uint32_t)usb, 1);
    l_str(&l, " PWR ");
    l_dec(&l, (uint32_t)pwr, 1);
    log_end(&l);
    v_poweroff = 2;                              /* the ui redraws everything */
    backlight(1);
}

static void init_entry(void);

/* ---- sampler task ------------------------------------------------------------------ */
static struct k_task t_sampler, t_ui;

static void log_change(const char *what, uint32_t from, uint32_t to)
{
    struct line l;
    log_begin(&l);
    l_str(&l, what);
    l_str(&l, " ");
    l_hex(&l, from, 1);
    l_str(&l, ">");
    l_hex(&l, to, 1);
    log_end(&l);
}

/* Everything else that might change: all input bits of GPIO0-2 (pins logged above masked out),
   debounced over 3 scans (30 ms), and SAR-ADC channels 2-7 (change of 64 or more). Looks for the
   4.4 mm detect, which GPIO2_8 did not show in run 1. */
static const uint32_t other_mask[3] = {
    ~((1u << 11) | (1u << 13)),                  /* GPIO0: card, hp B */
    ~0u,                                         /* GPIO1 */
    ~((1u << 0) | (1u << 3) | (1u << 5) | (1u << 8) | (1u << 9)),
};
static uint32_t oth_last[3], oth_cand[3];
static int oth_run[3], oth_init;
static int adcx_last[8];

static void scan_other(uint32_t t)
{
    (void)t;
    static const uintptr_t base[3] = { RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
    for (unsigned b = 0; b < 3; b++) {
        uint32_t v = REG32(base[b] + GPIO_EXT_PORT) & other_mask[b];
        if (!oth_init) { oth_last[b] = oth_cand[b] = v; continue; }
        if (v != oth_cand[b]) { oth_cand[b] = v; oth_run[b] = 1; continue; }
        if (v == oth_last[b] || ++oth_run[b] < 3) continue;
        uint32_t d = v ^ oth_last[b];
        for (unsigned i = 0; i < 32; i++) {
            if (!(d & (1u << i))) continue;
            struct line l;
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
        int c = rk_adc_read(ch);
        if (c < 0) { v_adc_to++; continue; }
        if (!oth_init || c - adcx_last[ch] >= 64 || adcx_last[ch] - c >= 64) {
            if (oth_init) {
                struct line l;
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

static volatile int ready;

static void sampler_entry(void *arg)
{
    (void)arg;
    init_entry();
    ready = 1;
    uint32_t bat[16] = { 0 };
    unsigned bi = 0, bn = 0;
    int pwr_last = gpio_read(BOARD_PIN_POWER_KEY);
    uint32_t pwr_t0 = now_ms();
    uint32_t usb_last = GRF_REG(GRF_SOC_USB_STATUS) & 0xFu;
    int chg_last = gpio_read(BOARD_PIN_CHARGER_STAT), card_last = gpio_read(BOARD_PIN_CARD_DETECT);
    int hpa_last = gpio_read(BOARD_PIN_HP_DETECT_A), hpb_last = gpio_read(BOARD_PIN_HP_DETECT_B);
    uint32_t tick_s0 = wh.samples;
    k_time_t tick_t0 = port_now();
    struct line l;

    log_begin(&l);
    l_str(&l, "START PWR");
    l_dec(&l, (uint32_t)pwr_last, 1);
    l_str(&l, " USB");
    l_hex(&l, usb_last, 1);
    l_str(&l, " PREV");
    l_hex(&l, prev_code, 2);
    l_str(&l, " BOOT");
    l_dec(&l, boots, 1);
    log_end(&l);

    k_time_t next = port_now();
    for (uint32_t n = 0;; n++) {
        next += MS;
        k_time_t now = port_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        else
            next = now;                          /* overran: no catch-up burst */
        uint32_t t = now_ms();

        int code = rk_adc_read(BOARD_ADC_KEY_LADDER);
        if (code < 0) {
            v_adc_to++;
        } else {
            v_adc1 = code;
            key_sample(code, t);
        }
        if (n % 10u == 0u) {
            int b = rk_adc_read(BOARD_ADC_BATTERY);
            if (b < 0) {
                v_adc_to++;
            } else {
                v_adc0 = b;
                bat[bi] = (uint32_t)b;
                bi = (bi + 1u) & 15u;
                if (bn < 16u) bn++;
                uint32_t s = 0;
                for (unsigned i = 0; i < bn; i++) s += bat[i];
                v_bat_mv = s * 5000u / 1024u / bn;  /* 2:1 divider, 2.5 V full scale */
            }
        }

        int pwr = gpio_read(BOARD_PIN_POWER_KEY);
        if (pwr != pwr_last) {
            log_begin(&l);
            l_str(&l, pwr ? "PWR 1, LOW FOR " : "PWR 0, HIGH FOR ");
            l_dec(&l, t - pwr_t0, 1);
            l_str(&l, " MS");
            log_end(&l);
            pwr_last = pwr;
            pwr_t0 = t;
        }
        v_pwr = pwr;
        v_pwr_ms = pwr ? t - pwr_t0 : 0;

        uint32_t usb = GRF_REG(GRF_SOC_USB_STATUS) & 0xFu;
        if (usb != usb_last) { log_change("USB", usb_last, usb); usb_last = usb; }
        v_usb = usb;
        int x = gpio_read(BOARD_PIN_CHARGER_STAT);
        if (x != chg_last) { log_change("CHG FULL", (uint32_t)chg_last, (uint32_t)x); chg_last = x; }
        v_chg = x;
        x = gpio_read(BOARD_PIN_CARD_DETECT);
        if (x != card_last) { log_change("CARD", (uint32_t)card_last, (uint32_t)x); card_last = x; }
        v_card = x;
        x = gpio_read(BOARD_PIN_HP_DETECT_A);
        if (x != hpa_last) { log_change("HPA 2_8", (uint32_t)hpa_last, (uint32_t)x); hpa_last = x; }
        v_hpa = x;
        x = gpio_read(BOARD_PIN_HP_DETECT_B);
        if (x != hpb_last) { log_change("HPB 0_13", (uint32_t)hpb_last, (uint32_t)x); hpb_last = x; }
        v_hpb = x;

        if (n % 10u == 5u)
            scan_other(t);

        wheel_burst();

        k_time_t dt = port_now() - tick_t0;
        if (dt >= 2000u * MS) {                  /* after a long pause: restart the window */
            tick_s0 = wh.samples;
            tick_t0 = port_now();
        } else if (dt >= 1000u * MS) {
            uint32_t s = wh.samples;
            v_tick_hz = s - tick_s0;
            tick_s0 = s;
            tick_t0 += 1000u * MS;
        }

        /* hold tests: the stable key held 3 s */
        if (pr.active && !pr.hold_done && pr.stable_key != KEY_NONE && pr.rel_run == 0 &&
            t - pr.t_start >= 3000u) {
            pr.hold_done = 1;
            if (pr.stable_key == KEY_B) {
                power_off_test();
                next = port_now();
            } else if (pr.stable_key == KEY_A) {
                wheel_clear();
                log_begin(&l);
                l_str(&l, "COUNTERS CLEARED");
                log_end(&l);
            }
        }
    }
}

/* ---- ui task -------------------------------------------------------------------------- */
/* Text rows keep clear of the rounded glass corners (layout rule: a 62 px
 * corner circle, specs display_input.md § Panel controller). */
#define CORNER_R 62
static int isqrt(int v)
{
    int r = 0;
    while ((r + 1) * (r + 1) <= v)
        r++;
    return r;
}
static int inset(int y)                          /* left / right margin for the 8-px row at y */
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

static void ui_entry(void *arg)
{
    (void)arg;
    struct line l;
    uint32_t shown = 0xFFFFFFFFu;
    int was_off = 0;
    while (!ready)
        k_sleep(10u * MS);
    for (;;) {
        k_sleep(100u * MS);
        if (v_poweroff == 1) {
            was_off = 1;
            continue;
        }
        if (was_off) {
            v_poweroff = 0;
            was_off = 0;
            panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
            shown = 0xFFFFFFFFu;
        }
        l_init(&l);
        l_str(&l, "M5 INPUT+POWER T ");
        l_dec(&l, now_ms() / 1000u, 5);
        l_str(&l, " PREV ");
        l_hex(&l, prev_code, 2);
        draw(6, &l, WHITE);

        l_init(&l);
        l_str(&l, "ADC1 ");
        l_dec(&l, (uint32_t)v_adc1, 4);
        l_str(&l, " KEY ");
        l_str(&l, key_name[v_key]);
        l_pad(&l);
        l.n = 23;
        if (v_key != KEY_NONE) {
            l_dec(&l, (uint32_t)v_min, 4);
            l_str(&l, "-");
            l_dec(&l, (uint32_t)v_max, 4);
            l_str(&l, " ");
            l_dec(&l, v_hold_ms, 5);
            l_str(&l, " MS");
        }
        l.s[l.n] = 0;
        draw(18, &l, v_key != KEY_NONE ? YELLOW : WHITE);

        l_init(&l);
        l_str(&l, "ADC0 ");
        l_dec(&l, (uint32_t)v_adc0, 4);
        l_str(&l, " BAT ");
        l_dec(&l, v_bat_mv, 4);
        l_str(&l, " MV ADC TO ");
        l_dec(&l, v_adc_to, 1);
        l_str(&l, " FLAG ");
        l_dec(&l, rk_adc_flag_misses(), 1);
        draw(28, &l, WHITE);

        l_init(&l);
        l_str(&l, "PWR ");
        l_dec(&l, (uint32_t)v_pwr, 1);
        l_str(&l, " USB ");
        l_hex(&l, v_usb, 1);
        l_str(&l, " CHG ");
        l_dec(&l, (uint32_t)v_chg, 1);
        l_str(&l, " CARD ");
        l_dec(&l, (uint32_t)v_card, 1);
        l_str(&l, " HPA ");
        l_dec(&l, (uint32_t)v_hpa, 1);
        l_str(&l, " HPB ");
        l_dec(&l, (uint32_t)v_hpb, 1);
        draw(38, &l, v_pwr ? YELLOW : WHITE);

        l_init(&l);
        if (v_pwr_ms >= 5000u) {
            l_str(&l, "POWER HELD ");
            l_dec(&l, v_pwr_ms / 1000u, 1);
            l_str(&l, " S: HW RESET AT ~8 S");
            draw(48, &l, RED);
        } else {
            uint8_t s = wh.state;
            l_str(&l, "WHEEL A");
            l_dec(&l, s & 1u, 1);
            l_str(&l, " B");
            l_dec(&l, (s >> 1) & 1u, 1);
            l_str(&l, " POS ");
            l_sdec(&l, wh.pos, 4);
            l_str(&l, " INVALID ");
            l_dec(&l, wh.invalid, 1);
            l_str(&l, " TICK ");
            l_dec(&l, v_tick_hz, 1);
            draw(48, &l, WHITE);
        }

        l_init(&l);
        l_str(&l, "POLL EA ");
        l_dec(&l, wh.ea, 4);
        l_str(&l, " EB ");
        l_dec(&l, wh.eb, 4);
        l_str(&l, "  IRQ EA ");
        l_dec(&l, wh.ia, 4);
        l_str(&l, " EB ");
        l_dec(&l, wh.ib, 4);
        draw(58, &l, WHITE);

        l_init(&l);
        l_str(&l, "MIN EDGE ");
        uint32_t me = wh.min_edge;
        if (me == 0xFFFFFFFFu)
            l_str(&l, "----");
        else
            l_dec(&l, me / US, 4);
        l_str(&l, " US  X2 A ");
        l_dec(&l, wh.x2_a, 4);
        l_str(&l, " B ");
        l_dec(&l, wh.x2_b, 4);
        draw(68, &l, WHITE);

        l_init(&l);
        l_str(&l, "HOLD B 3S: POWER OFF  HOLD A 3S: CLEAR");
        draw(80, &l, CYAN);

        uint32_t h = log_head;
        if (h != shown) {
            shown = h;
            for (int i = 0; i < 16; i++) {     /* newest at the bottom */
                int32_t k = (int32_t)h - 16 + i;
                l_init(&l);
                if (k >= 0 && (uint32_t)k + LOG_N > h)
                    l_str(&l, logbuf[(uint32_t)k % LOG_N]);
                draw(92 + 8 * i, &l, i == 15 ? GREEN : GREY);
            }
        }
    }
}

/* ---- start ------------------------------------------------------------------------------ */
static uint32_t s_sampler[512] __attribute__((aligned(8)));
static uint32_t s_ui[512] __attribute__((aligned(8)));

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

static const struct k_task_def defs[] = {
    { "sampler", sampler_entry, 0, s_sampler, 512, 24 },
    { "ui", ui_entry, 0, s_ui, 512, 10 },
};

/* input pins: GPIO function; wheel and Power with the pulls off (stock),
 * the detect and charger pins left as the loader leaves them */
static void pins(void)
{
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);                 /* read only; its reset is left as found */
    gpio_set_input(BOARD_PIN_WHEEL_A);
    gpio_set_input(BOARD_PIN_WHEEL_B);
    gpio_set_input(BOARD_PIN_POWER_KEY);
    gpio_set_input(BOARD_PIN_CHARGER_STAT);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    gpio_set_input(BOARD_PIN_HP_DETECT_A);
    gpio_set_input(BOARD_PIN_HP_DETECT_B);
    /* GPIO2 port A: pins 0 (wheel A), 3 (charge full), 5 (PLAYON) -> function 0 */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0CC3u, 0u);
    /* GPIO2 port B: pins 8 (hp detect A, bit 0), 9 (wheel B, bit 1) */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Fu, 0u);
    /* GPIO0 port B: pins 11 (card detect, bit 3), 13 (hp detect B, bit 5) */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0CC0u, 0u);
    /* pulls off (1 = disabled) on wheel A, PLAYON, wheel B */
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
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
    k_task_create(&t_sampler, &defs[0]);
    k_task_create(&t_ui, &defs[1]);

    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    wheel_start(48000000u);

    k_start();
}

/* panel, backlight and ADC before the tasks start */
static void init_entry(void)
{
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    backlight(1);
    rk_adc_init();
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
