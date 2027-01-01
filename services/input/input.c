/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Input service (M5). See munix/input.h.
 *
 * Ladder rule (measured, display_input.md § Key ladder): pressing a key, the code ramps down through higher slots
 * and settles within 13 ms. The key is the lowest slot that stays for 3 samples, decided press_ms after the code
 * left "released"; a press keeps that key until the release (3 released samples), whatever the code passes on the
 * way back up.
 *
 * Wheel (§ Volume wheel): x4 decoding at INPUT_WHEEL_HZ; contact bounce is absorbed by the decoder (each bounce
 * edge is undone by the next). A detent is counted when the x4 position has moved BOARD_WHEEL_STEPS_PER_DETENT
 * from the last counted position, which gives hysteresis at the rest positions.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_adc.h"
#include "munix/input.h"

#define MS K_TICKS_PER_MS
#define PRIO_FAST 0x20u                          /* above the kernel's BASEPRI 0x40; never calls the kernel */

#ifndef BOARD_WHEEL_STEPS_PER_DETENT
#define BOARD_WHEEL_STEPS_PER_DETENT 2
#endif
#ifndef BOARD_WHEEL_UP_SIGN
#define BOARD_WHEEL_UP_SIGN 1
#endif

/* ---- wheel (SysTick) ------------------------------------------------------------- */
#define WA_BIT GPIO_PIN_NUM(BOARD_PIN_WHEEL_A)
#define WB_BIT GPIO_PIN_NUM(BOARD_PIN_WHEEL_B)
#define WHEEL_BASE gpio_bank_base(GPIO_PIN_BANK(BOARD_PIN_WHEEL_A))
_Static_assert(GPIO_PIN_BANK(BOARD_PIN_WHEEL_A) == GPIO_PIN_BANK(BOARD_PIN_WHEEL_B), "wheel phases on one GPIO bank");

static const int8_t quad[16] = { 0, +1, -1, 0, -1, 0, 0, +1, +1, 0, 0, -1, 0, -1, +1, 0 };

static volatile struct {
    uint32_t samples, invalid, masked;
    uint32_t mask_until;                         /* sample count; detents dropped before it */
    int32_t pos, det_pos;
    int32_t detents;                             /* + = volume up, consumed by input_wheel_take() */
    uint8_t state;
} wh;
static int32_t wh_taken;

static inline uint8_t wheel_read(void)
{
    uint32_t v = REG32(WHEEL_BASE + GPIO_EXT_PORT);
    return (uint8_t)(((v >> WA_BIT) & 1u) | (((v >> WB_BIT) & 1u) << 1));
}

/* ---- low-wake mode (design review I2): the 10 kHz sampling runs only while the wheel moves. An edge on either
 * phase (GPIO2, IRQ 36: edge-sensitive, polarity = the opposite of the level each pin rests at, TRM ch19) starts
 * SysTick; 50 ms without a change stops it and re-arms the edges. Decoding stays the sampled x4 decoder that M5
 * proved (raw edge counting over-counts the bounce 3-5x, display_input.md), only its idle wake-ups go. */
static volatile uint8_t lowwake, sampling;
static volatile uint32_t quiet, wheel_irqs, wheel_runs;
#define WHEEL_QUIET (INPUT_WHEEL_HZ / 20u)          /* 50 ms of samples without a change */
#define WHEEL_MASK  ((1u << WA_BIT) | (1u << WB_BIT))

static void systick_on(int on)
{
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = on ? (SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE) : 0u;
}

static void wheel_arm(void)                       /* from SysTick only (or before it runs) */
{
    uintptr_t b = WHEEL_BASE;
    uint32_t v = REG32(b + GPIO_EXT_PORT);
    REG32(b + GPIO_INTMASK) |= WHEEL_MASK;
    REG32(b + GPIO_INTTYPE_LEVEL) |= WHEEL_MASK;                                /* edge */
    REG32(b + GPIO_INT_POLARITY) = (REG32(b + GPIO_INT_POLARITY) & ~WHEEL_MASK) | (~v & WHEEL_MASK);
    REG32(b + GPIO_EOI) = WHEEL_MASK;
    REG32(b + GPIO_INTEN) |= WHEEL_MASK;
    REG32(b + GPIO_INTMASK) &= ~WHEEL_MASK;
    if ((REG32(b + GPIO_EXT_PORT) ^ v) & WHEEL_MASK) {  /* moved while arming: keep sampling */
        REG32(b + GPIO_INTMASK) |= WHEEL_MASK;
        return;
    }
    sampling = 0;
    systick_on(0);
}

void rk_irq36_handler(void)                       /* GPIO2: a wheel phase changed */
{
    uintptr_t b = WHEEL_BASE;
    REG32(b + GPIO_INTMASK) |= WHEEL_MASK;
    REG32(b + GPIO_EOI) = WHEEL_MASK;
    wheel_irqs++;
    if (!sampling) {
        sampling = 1;
        quiet = 0;
        wheel_runs++;
        systick_on(1);
    }
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
}

void SysTick_Handler(void)
{
    uint8_t s = wheel_read(), o = wh.state;
    uint32_t n = wh.samples + 1u;
    wh.samples = n;
    if (s == o) {
        if (lowwake && sampling && ++quiet >= WHEEL_QUIET)
            wheel_arm(), cpu_dsb();
        return;
    }
    quiet = 0;
    wh.state = s;
    if ((s ^ o) == 3u) {
        wh.invalid++;
        return;
    }
    int32_t p = wh.pos + quad[(o << 2) | s];
    wh.pos = p;
    int32_t d = p - wh.det_pos;
    if (d >= BOARD_WHEEL_STEPS_PER_DETENT || d <= -BOARD_WHEEL_STEPS_PER_DETENT) {
        int32_t k = d / BOARD_WHEEL_STEPS_PER_DETENT;
        wh.det_pos += k * BOARD_WHEEL_STEPS_PER_DETENT;
        if ((int32_t)(wh.mask_until - (uint32_t)(port_now() / MS)) > 0)
            wh.masked += (uint32_t)(k < 0 ? -k : k);
        else
            wh.detents += k * BOARD_WHEEL_UP_SIGN;
    }
}

void input_set_core_hz(uint32_t core_hz)
{
    REG32(SCB_SHPR3) = (REG32(SCB_SHPR3) & 0x00FFFFFFu) | ((uint32_t)PRIO_FAST << 24);
    REG32(SYST_RVR) = core_hz / INPUT_WHEEL_HZ - 1u;
    if (!lowwake || sampling)
        systick_on(1);
}

/* the kernel has changed the speed (munix/clock.h) */
void k_clock_changed(uint32_t hz) { input_set_core_hz(hz); }

void input_set_lowwake(int on)
{
    uint32_t c = port_crit_enter();
    if (on && !lowwake) {
        quiet = 0;                               /* first: SysTick may come between any two of these */
        lowwake = 1;
        REG8(NVIC_IPR_BYTE(36)) = PRIO_FAST;
        REG32(NVIC_ICPR(1)) = 1u << (36u - 32u);
        REG32(NVIC_ISER(1)) = 1u << (36u - 32u);
        sampling = 1;                            /* SysTick ends it after 50 quiet ms and arms the edges */
        systick_on(1);
    } else if (!on && lowwake) {
        lowwake = 0;
        REG32(WHEEL_BASE + GPIO_INTMASK) |= WHEEL_MASK;
        REG32(WHEEL_BASE + GPIO_INTEN) &= ~WHEEL_MASK;
        REG32(NVIC_ICER(1)) = 1u << (36u - 32u);
        sampling = 1;
        systick_on(1);
    }
    port_crit_exit(c);
}

int32_t input_wheel_take(void)
{
    int32_t now = wh.detents;                    /* single 32-bit read: atomic */
    int32_t d = now - wh_taken;
    wh_taken = now;
    return d;
}

/* ---- event queue (single producer: the service task; single consumer) ------------ */
static struct input_event q[INPUT_QUEUE_LEN];
static volatile uint32_t q_head, q_tail;
static struct k_task *n_task;
static uint32_t n_bits;
static struct input_stats st;

/* 1: queued. The last two places are for releases: two keys at most are down (one of the ladder, and Power), so the release of
   a press that was queued always fits */
static int push(uint8_t key, uint8_t type, uint16_t aux, uint32_t t)
{
    uint32_t h = q_head;
    if (h - q_tail >= INPUT_QUEUE_LEN - (type == INPUT_SHORT_RELEASE || type == INPUT_LONG_RELEASE ? 0u : 2u)) {
        st.dropped++;
        return 0;
    }
    struct input_event *e = &q[h % INPUT_QUEUE_LEN];
    e->t_ms = t;
    e->key = key;
    e->type = type;
    e->aux = aux;
    cpu_dmb();
    q_head = h + 1u;
    st.events++;
    if (n_task)
        k_signal(n_task, n_bits);
    return 1;
}

int input_get(struct input_event *ev)
{
    uint32_t t = q_tail;
    if (t == q_head)
        return 0;
    cpu_dmb();
    *ev = q[t % INPUT_QUEUE_LEN];
    cpu_dmb();
    q_tail = t + 1u;
    return 1;
}

/* ---- press timing, shared by the ladder and PLAYON -------------------------------- */
static struct input_timing tmg = INPUT_TIMING_DEFAULT;

struct held {
    uint8_t key;                                 /* KEY_NONE = nothing decided */
    uint8_t long_sent;
    uint8_t lost;                                /* its press found no room: nothing of it is told */
    uint32_t t_press, t_next;
};

static void held_press(struct held *h, uint8_t key, uint16_t aux, uint32_t t)
{
    h->key = key;
    h->long_sent = 0;
    h->t_press = t;
    h->t_next = t + tmg.long_ms;
    h->lost = !push(key, INPUT_PRESS, aux, t);
}

static void held_tick(struct held *h, uint32_t t)
{
    if (h->key == KEY_NONE || (int32_t)(t - h->t_next) < 0)
        return;
    if (!h->lost) push(h->key, h->long_sent ? INPUT_REPEAT : INPUT_LONG, 0, t);
    h->long_sent = 1;
    h->t_next += tmg.repeat_ms;
}

static void held_release(struct held *h, uint32_t t)
{
    uint32_t d = (t - h->t_press) / 10u;
    if (!h->lost) push(h->key, h->long_sent ? INPUT_LONG_RELEASE : INPUT_SHORT_RELEASE, (uint16_t)(d > 0xFFFFu ? 0xFFFFu : d), t);
    h->key = KEY_NONE;
}

/* ---- ladder ---------------------------------------------------------------------- */
struct ladder_range { uint16_t lo, hi; uint8_t key; };
static const struct ladder_range ladder[BOARD_KEY_LADDER_N] = BOARD_KEY_LADDER_INIT;
static const char *const names[KEY_COUNT] = BOARD_KEY_NAMES_INIT;

static int classify(int code)                    /* KEY_NONE (released), a key, or -1 (gap) */
{
    if (code >= (int)BOARD_KEY_RELEASED)
        return KEY_NONE;
    for (unsigned i = 0; i < BOARD_KEY_LADDER_N; i++)
        if (code >= ladder[i].lo && code <= ladder[i].hi)
            return ladder[i].key;
    return -1;
}

static struct {
    uint8_t down;                                /* code has left "released" */
    int8_t slot;
    uint8_t run, rel_run;
    uint8_t best;                                /* lowest slot steady for 3 samples */
    uint16_t best_code;
    uint32_t t_start;
    struct held h;
} lad;

static void ladder_sample(int code, uint32_t t)
{
    int c = classify(code);
    if (!lad.down) {
        if (c == KEY_NONE)
            return;
        lad.down = 1;
        lad.slot = (int8_t)c;
        lad.run = 1;
        lad.rel_run = 0;
        lad.best = KEY_NONE;
        lad.t_start = t;
        return;
    }
    if (c == KEY_NONE) {
        if (++lad.rel_run < 3)
            return;
        if (lad.h.key != KEY_NONE) {
            held_release(&lad.h, t - 2u);
        } else if (lad.best != KEY_NONE) {       /* a tap shorter than press_ms */
            held_press(&lad.h, lad.best, lad.best_code, t - 2u);
            held_release(&lad.h, t - 2u);
        } else {
            st.glitches++;
        }
        lad.down = 0;
        return;
    }
    lad.rel_run = 0;
    if (c == lad.slot) {
        if (lad.run < 255u)
            lad.run++;
    } else {
        lad.slot = (int8_t)c;
        lad.run = 1;
    }
    if (lad.h.key != KEY_NONE) {                 /* decided: keep the key until release */
        held_tick(&lad.h, t);
        return;
    }
    if (lad.run >= 3u && c > 0 && (lad.best == KEY_NONE || c < lad.best)) {
        lad.best = (uint8_t)c;
        lad.best_code = (uint16_t)code;
    }
    if (t - lad.t_start >= tmg.press_ms && lad.best != KEY_NONE)
        held_press(&lad.h, lad.best, lad.best_code, t);
}

/* ---- PLAYON ---------------------------------------------------------------------- */
static struct {
    uint8_t raw, level, run_ok;
    uint32_t t_change;
    struct held h;
} pw;

static void power_sample(uint32_t t)
{
    uint8_t r = (uint8_t)gpio_read(BOARD_PIN_POWER_KEY);
    if (!BOARD_POWER_KEY_ACTIVE_HIGH)
        r = (uint8_t)!r;
    if (r != pw.raw) {
        pw.raw = r;
        pw.t_change = t;
    }
    /* R-IN-4: no volume change from pressing the wheel: detents are dropped while PLAYON is high and for
       wheel_mask_ms after it goes low (M5b: a 100 ms window around the edges alone let a turn while held through) */
    if (r || t - pw.t_change < tmg.wheel_mask_ms)
        wh.mask_until = (uint32_t)(port_now() / MS) + tmg.wheel_mask_ms;
    if (r != pw.level && t - pw.t_change >= tmg.power_debounce_ms) {
        pw.level = r;
        if (r)
            held_press(&pw.h, INPUT_KEY_POWER, 0, t);
        else if (pw.h.key != KEY_NONE)
            held_release(&pw.h, t);
    }
    if (pw.level)
        held_tick(&pw.h, t);
}

int input_power_down(void) { return pw.level; }
uint32_t input_power_held_ms(void)
{
    return pw.level && pw.h.key != KEY_NONE ? (uint32_t)(port_now() / MS) - pw.h.t_press : 0u;
}
int input_key_down(void) { return lad.h.key; }

/* ---- ADC ------------------------------------------------------------------------- */
static volatile int adc_last[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static uint16_t bat[16];
static unsigned bat_n, bat_i;
static volatile uint32_t bat_mv, watch_mask;

int input_adc_last(unsigned ch) { return ch < 8u ? adc_last[ch] : -1; }
uint32_t input_battery_mv(void) { return bat_mv; }
void input_adc_watch(uint32_t mask) { watch_mask = mask & 0xFCu; }  /* not 0 / 1: sampled anyway */

static int adc(unsigned ch)
{
    int c = rk_adc_read(ch);
    if (c < 0)
        st.adc_errors++;
    else
        adc_last[ch] = c;
    return c;
}

/* ---- the service task ------------------------------------------------------------ */
static struct k_task t_input;
static uint32_t s_input[384] __attribute__((aligned(8)));

static void input_entry(void *arg)
{
    (void)arg;
    rk_adc_init();
    rk_adc_sleep_waits(1);                       /* sleep through each conversion (I3); every read here is ours */
    uint32_t last_det = 0, bat_last = 0, bat_good = (uint32_t)(port_now() / MS), again = 0;
    k_time_t next = port_now();
    uint32_t idle_since = 0;
    for (uint32_t n = 0;; n++) {
        /* low-wake: every 10 ms while nothing is pressed (the stock scan rate) after 200 ms of rest, 1 ms otherwise */
        uint32_t tnow = (uint32_t)(port_now() / MS);
        int idle = !lad.down && !pw.raw && pw.h.key == KEY_NONE;
        if (!idle)
            idle_since = tnow;
        uint32_t step = lowwake && idle && tnow - idle_since >= 200u ? 10u : 1u;
        st.slow_ticks += step == 10u;
        next += (k_time_t)step * MS;
        k_time_t now = port_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        else
            next = now;                          /* overran: no catch-up burst */
        uint32_t t = (uint32_t)(port_now() / MS);

        int code = adc(BOARD_ADC_KEY_LADDER);
        if (code >= 0)
            ladder_sample(code, t);
        power_sample(t);

        /* the battery every 50 ms (a 16-sample mean over 0.8 s; the battery service reads it every 500 ms), not at
           every tick at rest (design review I3) */
        if (!bat_n || t - bat_last >= 50u) {
            bat_last = t;
            int b = adc(BOARD_ADC_BATTERY);
            if (b < 0) {                         /* no answer: start it again each second; after ten, the voltage is unknown */
                if (t - bat_good >= 1000u && t - again >= 1000u) { again = t; rk_adc_init(); }
                if (t - bat_good >= 10000u) bat_mv = 0;
            } else {
                bat_good = t;
                if (!bat_mv) bat_n = bat_i = 0;
                bat[bat_i] = (uint16_t)b;
                bat_i = (bat_i + 1u) & 15u;
                if (bat_n < 16u)
                    bat_n++;
                uint32_t s = 0;
                for (unsigned i = 0; i < bat_n; i++)
                    s += bat[i];
                bat_mv = s * 5000u / 1024u / bat_n;  /* 2:1 divider, 2.5 V full scale */
            }
        }
        if (n % 50u == 25u) {
            uint32_t m = watch_mask;
            for (unsigned ch = 2; ch < 8u; ch++)
                if (m & (1u << ch))
                    (void)adc(ch);
        }

        uint32_t d = (uint32_t)wh.detents;
        if (d != last_det) {
            last_det = d;
            if (n_task)
                k_signal(n_task, n_bits);
        }
    }
}

void input_get_stats(struct input_stats *s)
{
    *s = st;
    s->wheel_invalid = wh.invalid;
    s->wheel_irqs = wheel_irqs;
    s->wheel_runs = wheel_runs;
    s->wheel_masked = wh.masked;
    s->wheel_samples = wh.samples;
    s->wheel_x4 = wh.pos;
    s->wheel_state = wh.state;
}

void input_clear_stats(void)
{
    uint32_t c = port_crit_enter();
    st.events = st.dropped = st.glitches = st.adc_errors = 0;
    wh.invalid = 0;
    wh.masked = 0;
    port_crit_exit(c);
}

const char *input_key_name(unsigned key)
{
    if (key == INPUT_KEY_POWER)
        return "POWER";
    return key < KEY_COUNT ? names[key] : "?";
}

const char *input_type_name(unsigned type)
{
    static const char *const tn[] = { "?", "PRESS", "LONG", "REPEAT", "SHORT REL", "LONG REL" };
    return type <= INPUT_LONG_RELEASE ? tn[type] : "?";
}

/* ---- start ------------------------------------------------------------------------ */
void input_init(uint32_t core_hz, uint8_t prio, const struct input_timing *tm,
                struct k_task *notify, uint32_t bits)
{
    if (tm)
        tmg = *tm;
    n_task = notify;
    n_bits = bits;
    lad.h.key = KEY_NONE;
    pw.h.key = KEY_NONE;

    gpio_set_input(BOARD_PIN_WHEEL_A);
    gpio_set_input(BOARD_PIN_WHEEL_B);
    gpio_set_input(BOARD_PIN_POWER_KEY);
    pw.raw = pw.level = (uint8_t)(gpio_read(BOARD_PIN_POWER_KEY) == BOARD_POWER_KEY_ACTIVE_HIGH);
    if (pw.level)                                /* held since power-on: no press event for it */
        pw.h.key = KEY_NONE;

    wh.state = wheel_read();
    wh.mask_until = 0;
    input_set_core_hz(core_hz);

    static const struct k_task_def def = { "input", input_entry, 0, s_input, 384, 0 };
    struct k_task_def d = def;
    d.prio = prio;
    k_task_create(&t_input, &d);
#if !defined(CFG_INPUT_LOWWAKE) || CFG_INPUT_LOWWAKE
    input_set_lowwake(1);                        /* the default since T12 passed on the device (design review I2) */
#endif
}
