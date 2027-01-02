/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T48: the output goes silent for about 4.3 s when USB power arrives, while playback runs on (M-044). Where is it lost? The tone of
 * T24, seven steps (docs/t48.md): the mute line and the amplifier switched without the cable, then with it, at fixed times after
 * the power came. In each, every pin that changes, the battery's voltage and the chip's system registers go into the log. It reads
 * registers and drives the lines the player itself drives; GPIO0_14, GPIO1_0 and the USB PHY stay as they are. No USB is started.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/rk_i2s.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/testlog.h"
#include "munix/input.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* the channel stock uses for I2S1 TX */

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}
/* waits inside the DAC driver: sleep when it is long enough to matter */
static void dac_sleep(uint32_t us)
{
    if (us >= 2000u)
        k_sleep((us / 1000u) * MS);
    else
        busy_us(us);
}

/* ---- sine ---------------------------------------------------------------------------------- */
/* sin(2 pi p / 2^32) in Q31, Taylor series on the folded quarter wave (error < 1e-6) */
static int32_t sin_q31(uint32_t p)
{
    int neg = p >= 0x80000000u;
    p &= 0x7FFFFFFFu;
    if (p > 0x40000000u)
        p = 0x80000000u - p;                     /* 0 .. pi/2 as 0 .. 2^30 */
    /* x = p * pi / 2^31 in Q30 */
    int64_t x = (int64_t)(((uint64_t)p * 3373259426u) >> 31);       /* pi * 2^30 = 3373259426 */
    int64_t x2 = (x * x) >> 30, t = x, s = x;
    /* 2^30 / ((2k)(2k+1)) for k = 1..6: no signed 64-bit division in this runtime */
    static const int32_t inv[6] = { 178956971, 53687091, 25565282, 14913081, 9761289, 6882960 };
    for (int k = 0; k < 6; k++) {
        t = -((((t * x2) >> 30) * inv[k]) >> 30);
        s += t;
    }
    if (s > 0x40000000) s = 0x40000000;
    int32_t r = (int32_t)(s > 0x3FFFFFFF ? 0x7FFFFFFF : s << 1);
    return neg ? -r : r;
}

/* ---- rates, ring ---------------------------------------------------------------------------- */
#define RING_FRAMES 1920u                        /* a whole number of tone periods at every rate below */
#define RING_BLOCKS 4u
static uint32_t ring[RING_FRAMES * 2u] __attribute__((aligned(32)));
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));

struct rate { uint32_t fs; uint8_t sprate; uint16_t period; };   /* period = frames per tone period */
static const struct rate rates[] = {
    { 44100u, 1, 40 },                           /* 1102.5 Hz */
};
#define TONE_DBFS_GAIN 0x40000000                /* -6 dBFS in Q31 */

static void fill_ring(unsigned period)
{
    uint32_t step = 0xFFFFFFFFu / period + 1u;
    for (uint32_t i = 0; i < RING_FRAMES; i++) {
        int32_t s = (int32_t)(((int64_t)sin_q31(step * (i % period)) * TONE_DBFS_GAIN) >> 31);
        uint32_t w = (uint32_t)s & 0xFFFFFF00u;  /* 24-bit audio, MSB-aligned in the 32-bit word */
        ring[2u * i] = w;
        ring[2u * i + 1u] = w;
    }
    cpu_dsb();
}

static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;

static void audio_lines_stock_on(void)
{
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    busy_us(2000);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    busy_us(1000);
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 1);
    busy_us(8000);
    k_sleep(10u * MS);
}

/* stock unmute order, about 0.5 s after the start */
static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

/* I2S stream on at rates[0]: clock, format, ring, DMA, start. Returns 0 or a negative step number. */
static int stream_start(void)
{
    const struct rate *r = &rates[0];
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(r->fs, &lu);
    if (!mclk)
        return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * r->fs), 64u };
    if (rk_i2s1_config(&f))
        return -2;
    fill_ring(r->period);
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 }   /* burst 8, I2S on master 2: as stock */;
    rk_i2s1_dma(1, 16u);                         /* request line on first: the ring fills the FIFO, then waits */
    int dma_rc = rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS);
    if (dma_rc)
        return -3;
    k_sleep(20u * MS);                           /* FIFO filled before the clocks start */
    rk_i2s1_clear_underrun();
    rk_i2s1_start();
    return 0;
}


/* ---- the steps ------------------------------------------------------------------------------------------------------------- */
enum { P_NONE, P_MUTE, P_AMP };
struct step { const char *name; uint8_t cable, part; uint16_t off_ms, on_ms; };
static const struct step steps[] = {             /* off_ms, on_ms: the part goes silent / comes back, after A or after the power */
    { "MUTE LINE, NO CABLE",   0, P_MUTE, 0,    1500 },
    { "AMPLIFIER, NO CABLE",   0, P_AMP,  0,    1500 },
    { "CABLE, NOTHING ELSE",   1, P_NONE, 0,    0 },
    { "CABLE, MUTE LINE",      1, P_MUTE, 1000, 1500 },
    { "CABLE, AMPLIFIER 50 MS", 1, P_AMP, 1500, 1550 },
    { "CABLE, AMPLIFIER EARLY", 1, P_AMP, 200,  1500 },
    { "CABLE, NOTHING ELSE",   1, P_NONE, 0,    0 },
};
#define NSTEP (sizeof steps / sizeof steps[0])
enum { S_START, S_PREPARE, S_READY, S_LISTEN, S_PULL, S_DONE, S_FAILED };
static volatile int state = S_START, key_a, key_b, vol_db = 40;
static volatile unsigned cur;
static uint16_t heard[NSTEP];

static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static int vbus(void) { return (int)((GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u); }

static void part_set(unsigned part, int on)
{
    if (part == P_MUTE) gpio_write(BOARD_PIN_DAC_MUTE, !on);
    if (part == P_AMP) gpio_write(BOARD_PIN_AMP_ENABLE, on);
}

/* ---- registers: before, 0.5 s after the power, and when the tone is back ------------------------------------------------------ */
enum { U_CRU, U_GRF, U_PMU, U_PLL, U_GPIO0, U_GPIO1, U_GPIO2, UNITS };
static const char *const unit[UNITS] = { "C", "G", "P", "A", "0.", "1.", "2." };
static const uint32_t unit_base[UNITS] = { RK_CRU_BASE, RK_GRF_BASE, RK_PMU_BASE, RK_ACODEC_BASE, RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
static const struct { uint8_t unit; uint16_t from, to; } range[] = {
    { U_CRU, 0x00, 0x08 }, { U_CRU, 0x10, 0x44 }, { U_CRU, 0x50, 0x54 }, { U_CRU, 0x80, 0xA4 }, { U_CRU, 0xC0, 0xCC },
    { U_GRF, 0x00, 0x5C }, { U_GRF, 0x80, 0xBC }, { U_GRF, 0xC4, 0xC4 }, { U_GRF, 0xCC, 0xCC }, { U_GRF, 0xE0, 0xE8 },
    { U_PMU, 0x00, 0x10 }, { U_PMU, 0x30, 0x40 }, { U_PLL, 0x200, 0x214 },
    { U_GPIO0, 0, 4 }, { U_GPIO1, 0, 4 }, { U_GPIO2, 0, 4 },     /* levels set, directions; the levels read: watch() */
};
#define NREG 110u
static uint32_t reg[3][NREG];
static unsigned each(unsigned what, void (*fn)(unsigned what, unsigned k, unsigned u, unsigned off))
{
    unsigned k = 0;
    for (unsigned r = 0; r < sizeof range / sizeof range[0]; r++)
        for (unsigned o = range[r].from; o <= range[r].to; o += 4u, k++) if (k < NREG) fn(what, k, range[r].unit, o);
    return k;
}
static void snap(unsigned s, unsigned k, unsigned u, unsigned off) { reg[s][k] = REG32(unit_base[u] + off); }
static unsigned diffs;
static void differ(unsigned s, unsigned k, unsigned u, unsigned off)
{
    if (reg[s][k] == reg[0][k] || ++diffs > 8u) return;
    tl_line(s == 1u ? " +500 " : " BACK "); tl_str(unit[u]); tl_hex(off, 3); tl_str(" "); tl_hex(reg[0][k], 8); tl_str(">"); tl_hex(reg[s][k], 8); tl_end();
}
static void all_of_it(unsigned s, unsigned k, unsigned u, unsigned off)
{
    static unsigned n, last;
    if (n == 0 || n == 4u || off != last + 4u) { if (n) tl_end(); tl_line(unit[u]); tl_hex(off, 3); n = 0; }
    tl_str(" "); tl_hex(reg[s][k], 8);
    last = off; n++;
}
static void log_diffs(unsigned s)
{
    diffs = 0;
    unsigned n = each(s, differ);
    tl_line(s == 1u ? " +500 MS: " : " BACK: "); tl_dec(diffs); tl_str(" OF "); tl_dec(n); tl_str(" REGISTERS CHANGED"); tl_end();
}

/* ---- once a millisecond: the pins that change (those that move without the cable are left out) ------------------------------- */
static uint32_t in_last[3], in_busy[3], t0;
static unsigned edges, late;
static void watch(int count)
{
    static const uint32_t base[3] = { RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
    for (unsigned b = 0; b < 3u; b++) {
        uint32_t in = REG32(base[b] + GPIO_EXT_PORT), ch = in ^ in_last[b];
        in_last[b] = in;
        if (!count) { in_busy[b] |= ch; continue; }
        ch &= ~in_busy[b];
        for (unsigned n = 0; ch; n++, ch >>= 1)
            if ((ch & 1u) && edges++ < 16u) {
                tl_line(" +"); tl_dec(now_ms() - t0); tl_str(" MS GPIO"); tl_dec(b); tl_str("_"); tl_dec(n); tl_str(in >> n & 1u ? " = 1" : " = 0"); tl_end();
            }
    }
}
static void pads(const char *when)               /* the audio lines as the pins read them, whatever drives them */
{
    tl_line(when); tl_str(" 2_1="); tl_dec((uint32_t)gpio_read(BOARD_PIN_DAC_MUTE)); tl_str(" 0_12="); tl_dec((uint32_t)gpio_read(BOARD_PIN_USB_AUDIO_SEL));
    tl_str(" 2_14="); tl_dec((uint32_t)gpio_read(BOARD_PIN_GPIO2_14_UNKNOWN)); tl_str(" 1_4="); tl_dec((uint32_t)gpio_read(BOARD_PIN_AMP_ENABLE)); tl_end();
}

static void wheel(void)
{
    int32_t w = input_wheel_take();
    int v = vol_db - (int)w;
    if (v < 20) v = 20;
    if (v > 80) v = 80;
    if (v != vol_db) { vol_db = v; (void)cs43198_set_volume(&dac, (uint8_t)(2 * v)); }
}

static void one_step(unsigned i)
{
    const struct step *s = &steps[i];
    static const uint16_t at[] = { 100, 500, 1000, 2000, 3000, 3500, 4000, 4500, 5000, 6000 };
    static uint16_t bat[sizeof at / sizeof at[0]];
    cur = i;
    state = S_PREPARE;                           /* 3 s without the cable: pins that move now aren't the cable's doing */
    for (unsigned b = 0; b < 3u; b++) in_busy[b] = 0;
    watch(0);
    for (unsigned b = 0; b < 3u; b++) in_busy[b] = 0;
    for (uint32_t t = now_ms(); now_ms() - t < 3000u; ) {
        if (vbus()) t = now_ms();
        watch(0); wheel(); k_sleep(MS);
    }
    (void)each(0, snap);
    tl_line("STEP "); tl_dec(i + 1u); tl_str(" "); tl_str(s->name); tl_end();
    tl_line(" VOLUME -"); tl_dec((uint32_t)vol_db); tl_str(" DB BAT "); tl_dec((uint32_t)input_adc_last(0)); tl_end();
    tl_line(" MOVING"); for (unsigned b = 0; b < 3u; b++) { tl_str(" "); tl_hex(in_busy[b], 8); } tl_end();
    if (i == 2u) { (void)each(0, all_of_it); tl_end(); }
    pads(" BEFORE");
    key_a = key_b = 0;
    edges = late = 0;
    rk_i2s1_clear_underrun();
    state = S_READY;
    while (s->cable ? !vbus() : !key_a) { watch(1); wheel(); k_sleep(MS); }
    t0 = now_ms();
    k_time_t last = port_now();
    unsigned nb = 0, off = s->part == P_NONE, on = off, half = !s->cable;
    uint32_t back = 0;
    key_b = 0;
    state = S_LISTEN;
    for (;;) {                                   /* at least 6.5 s, and until B */
        uint32_t t = now_ms() - t0;
        k_time_t n = port_now();
        if (n - last > 3u * MS) late++;
        last = n;
        if (!off && t >= s->off_ms) { off = 1; part_set(s->part, 0); }
        if (!on && t >= s->on_ms) { on = 1; part_set(s->part, 1); }
        if (!half && t >= 500u) { half = 1; (void)each(1, snap); pads(" +500 "); }
        if (nb < sizeof at / sizeof at[0] && t >= at[nb]) bat[nb++] = (uint16_t)input_adc_last(0);
        if (on && key_b && !back) { back = t ? t : 1u; if (s->cable) { (void)each(2, snap); pads(" BACK "); } }
        if (s->cable && !vbus()) { tl_line(" POWER GONE AT "); tl_dec(t); tl_end(); if (!back) back = 60001u; break; }
        if (back && (!s->cable || t >= 6500u)) break;
        if (t > 60000u) { back = 60000u; break; }
        watch(1);
        k_sleep(MS);
    }
    part_set(s->part, 1);
    uint32_t from = s->cable ? 0 : s->on_ms;
    heard[i] = (uint16_t)(back >= 60000u ? 0u : back - from);
    tl_line(" TONE BACK AFTER "); if (heard[i]) tl_dec(heard[i]); else tl_str("-"); tl_str(" MS"); tl_end();
    if (s->cable && back < 60000u) { log_diffs(1); log_diffs(2); }
    if (s->cable) {
        for (unsigned k = 0; k < nb; k += 5u) {
            tl_line(k ? " BAT 3.5,4,4.5,5,6 S" : " BAT .1,.5,1,2,3 S");
            for (unsigned j = k; j < k + 5u && j < nb; j++) { tl_str(" "); tl_dec(bat[j]); }
            tl_end();
        }
    }
    tl_line(" EDGES "); tl_dec(edges); tl_str(" LATE "); tl_dec(late); tl_str(" UNDERRUN "); tl_dec((rk_i2s1_status() >> 1) & 1u);
    tl_str(rk_dma_busy(DMA_CH) ? "" : " STOPPED"); uint8_t v1 = 0, v2 = 0;
    int e = cs43198_read(&dac, CS43198_INT_STATUS1, &v1);
    if (!e) e = cs43198_read(&dac, CS43198_INT_STATUS2, &v2);
    tl_str(" DAC "); if (e) tl_str("ERR"); else { tl_hex(v1, 2); tl_hex(v2, 2); } tl_end();
    state = S_PULL;
    while (vbus()) k_sleep(20u * MS);
}

static void audio_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    audio_lines_stock_on();
    int ok = 0;
    for (int i = 0; i < 5 && ok != 1; i++) {
        ok = cs43198_identify(&dac, &id);
        if (ok != 1) k_sleep(20u * MS);
    }
    struct cs43198_play pc = { rates[0].sprate, 0x02u, 1u, 0x02u, (uint8_t)(2 * vol_db), 0x20u };
    if (ok != 1) { tl_note("NO CS43198"); state = S_FAILED; for (;;) k_sleep(1000u * MS); }
    int rc = cs43198_play_setup(&dac, &pc, dac_sleep, &tr);
    rk_dmac1_init();
    rk_i2s1_init();
    if (rc >= 0) rc = stream_start();
    if (rc >= 0) rc = cs43198_output_on(&dac, dac_sleep, &tr);
    if (rc < 0) { tl_note("THE TONE DIDN'T START"); state = S_FAILED; for (;;) k_sleep(1000u * MS); }
    k_sleep(500u * MS);
    unmute_lines();
    tl_note("TONE ON");
    while (!key_a) { wheel(); k_sleep(5u * MS); }        /* S_START: the volume */
    for (unsigned i = 0; i < NSTEP; i++) one_step(i);
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    rk_i2s1_stop();
    unsigned n = 0;
    for (unsigned i = 0; i < NSTEP; i++) n += heard[i] != 0;
    tl_line("MS"); for (unsigned i = 0; i < NSTEP; i++) { tl_str(" "); tl_dec(heard[i]); } tl_end();
    tl_result(n == NSTEP, n == NSTEP ? "ALL STEPS HEARD" : "A STEP WITHOUT AN ANSWER");
    (void)tl_save();
    state = S_DONE;
    for (;;) k_sleep(1000u * MS);
}

/* ---- the screen -------------------------------------------------------------------------------------------------------------- */
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define GREY   RGB565(150, 150, 150)
static void text(int y, const char *s, uint16_t c)
{
    int n = 0;
    while (s[n]) n++;
    con_text((PANEL_W - 6 * n) / 2, y, s, c, 0, 1);
}
static void screen(int st)
{
    static char t[] = "STEP 0 OF 7";
    t[5] = (char)('1' + cur);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
    text(40, "T48: USB POWER AND SOUND", WHITE);
    if (st != S_START && st != S_FAILED) { text(64, t, YELLOW); text(76, steps[cur].name, GREY); }
    const char *a = "", *b = "";
    if (st == S_START) { a = "WHEEL: VOLUME. THEN A."; b = "HEADPHONES IN, NOT ON THE HEAD. NO CABLE."; }
    if (st == S_PREPARE) { a = "WAIT, CABLE OUT"; }
    if (st == S_READY) { a = steps[cur].cable ? "PLUG THE CABLE IN" : "PRESS A: THE TONE STOPS"; b = "THEN B AS SOON AS THE TONE IS BACK"; }
    if (st == S_LISTEN) { a = "B AS SOON AS THE TONE IS BACK"; b = "B AT ONCE IF IT NEVER STOPPED"; }
    if (st == S_PULL) { a = "PULL THE CABLE OUT"; }
    if (st == S_FAILED) { a = "THE TONE DIDN'T START"; }
    text(116, a, WHITE);
    text(134, b, GREY);
}
static uint32_t s_audio[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static struct k_task t_audio, t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    int shown = -1, page = 0;
    unsigned step = 99;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 100u * MS, &got);
        struct input_event e;
        int moved = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_A) key_a = 1;
            if (e.key == KEY_B) key_b = 1;
            if (shown != S_DONE) continue;
            if (e.key == KEY_RIGHT) { page = (page + 1) % tl_pages(); moved = 1; }
            if (e.key == KEY_LEFT) { page = (page + tl_pages() - 1) % tl_pages(); moved = 1; }
            if (e.key == KEY_A && vbus()) rk_reboot(PMU_MARK_LOADER_REQ);
        }
        int st = state;
        if (st == shown && step == cur && !moved) continue;
        shown = st; step = cur;
        if (st == S_DONE) {
            tl_draw(page);
            if (!page) { panel_fill(0, 134, PANEL_W - 1, 143, 0); text(135, "LEFT / RIGHT: PAGES", GREY); text(160, "CABLE TO THE COMPUTER, THEN A: LOADER", YELLOW); }
        } else screen(st);
    }
}
static const struct k_task_def audio_def = { "audio", audio_entry, 0, s_audio, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);

    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4 and GPIO0_12 as GPIO; driven only by the audio task */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);

    (void)tl_open("T48");

    rk_kport_time_init();
    k_init();
    k_task_create(&t_audio, &audio_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)frame; (void)exc_return; (void)ipsr; cpu_system_reset(); }
void irq_unexpected(uint32_t ipsr) { (void)ipsr; cpu_system_reset(); }
