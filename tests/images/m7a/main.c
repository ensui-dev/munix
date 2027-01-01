/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M7a: CS43198 bring-up, SILENT (specs test_images.md § T5 step 1, part of step 9; audio.md § CS43198 DAC,
 * § Headphone detect). No audio clock, no I2S, no DAC power-up bits: the DAC stays in its reset power-down state
 * and runs from its internal RC oscillator, which is enough for I2C and the headphone detect (DS1156F2 4.5).
 *
 *  1. Record the audio GPIOs as the loader left them.
 *  2. I2C1 route C (GPIO2_12 SDA / GPIO2_13 SCL) at 100 kHz; read the CS43198 ID before touching any audio line.
 *  3. Audio lines as stock's first music start (audio.md § Reset / power): GPIO2_1 = 1 (mute), GPIO2_14 = 1,
 *     2 ms, GPIO2_2 = 1, 1 ms, GPIO1_4 = 1, 8 ms, then 10 ms (DS tPUD 1.5 ms); read the ID again.
 *  4. Register dump (reads only).
 *  5. AU-A1, silent: a marker value in HP_DETECT (0x02, reset value 0x04), then each of GPIO1_4, GPIO2_14, GPIO2_1,
 *     GPIO2_2 flipped for 150 ms: does the DAC answer while the line is flipped, and does the marker survive
 *     (lost = that line resets or powers the DAC)?
 *  6. AU-A5: headphone detect on (no debounce), then a live page: the DAC's plug status and sticky plug / unplug
 *     bits next to GPIO0_13 and GPIO2_8, with a log of every change. Plug and unplug the 3.5 mm and the 4.4 mm
 *     jacks (no headphones on the head: the amp is not powered, but this is a test image).
 *
 * Never touched: GPIO0_14 (USB switch), GPIO1_0 (charge control), GPIO0_12 (left as the loader set it), any flash
 * access. Leave with the 8 s wheel hold (power cut).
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
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define DAC_BUS 1u
#define DAC_ROUTE 2u                             /* C */
#define DAC_ADDR7 0x33u                          /* 8-bit 0x66 (audio.md) */
#define SCL_HZ 100000u

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D374131u                /* "M7A1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M7A_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- colours, lines, log ---------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_err(struct line *l, int e)
{
    l_str(l, e == 0 ? "OK" : e == RK_I2C_ENAK ? "NAK" : e == RK_I2C_ETIMEOUT ? "TIMEOUT" : "ERR");
}
static void l_ms(struct line *l, uint32_t ms)
{
    l_dec(l, ms / 1000u, 1); l_str(l, "."); l_dec(l, (ms % 1000u) / 100u, 1); l_str(l, "S");
}

#define LOG_N 14u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void log_line(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}

/* ---- the audio lines --------------------------------------------------------------- */
struct aline { const char *name; unsigned pin; uint8_t mux_bank, mux_port, mux_shift; };
static const struct aline lines[5] = {
    { "GPIO2_1  MUTE?", BOARD_PIN_DAC_MUTE, 2, 0, 2 },
    { "GPIO2_2  POWER?", BOARD_PIN_DAC_POWER, 2, 0, 4 },
    { "GPIO2_14 ?", BOARD_PIN_GPIO2_14_UNKNOWN, 2, 1, 12 },
    { "GPIO1_4  AMP?", BOARD_PIN_AMP_ENABLE, 1, 0, 8 },
    { "GPIO0_12 SRC?", BOARD_PIN_USB_AUDIO_SEL, 0, 1, 8 },   /* observed only, never driven */
};
struct pinstate { uint8_t mux, out, dr, in; };
static struct pinstate at_entry[5];
static uint32_t iomux_con_entry, i2c_iomux_entry, rst_gpio_entry;

static void snap_pin(int i, struct pinstate *p)
{
    const struct aline *a = &lines[i];
    uintptr_t b = gpio_bank_base(GPIO_PIN_BANK(a->pin));
    uint32_t m = 1u << GPIO_PIN_NUM(a->pin);
    p->mux = (uint8_t)((GRF_REG(GRF_IOMUX(a->mux_bank, a->mux_port)) >> a->mux_shift) & 3u);
    p->out = (REG32(b + GPIO_DDR) & m) != 0;
    p->dr = (REG32(b + GPIO_DR) & m) != 0;
    p->in = (uint8_t)gpio_read(a->pin);
}

/* ---- results -------------------------------------------------------------------------- */
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static uint32_t scl_real, pclk_hz;
static int id0_rc = 99, id1_rc = 99;             /* cs43198_identify before / after the power lines */
static struct cs43198_id id0, id1;
static int mode_used = -1;
static uint8_t lines_entry = 9, lines_init = 9, lines_powered = 9;    /* bit 1 SCL, bit 0 SDA */
#define NTRY 6
static const uint16_t try_ms[NTRY] = { 20, 50, 100, 250, 500, 1000 };   /* after the audio lines */
struct attempt { int rc; uint8_t phase, lines_b, lines_a, fcnt; uint32_t ipd, con; };
static struct attempt tries[NTRY];
static int ntries;
static struct attempt before_try;
static void note_attempt(struct attempt *a, int rc)
{
    const struct rk_i2c_stats *s = rk_i2c_stats(DAC_BUS);
    a->rc = rc;
    if (rc < 0) {
        a->phase = s->err_phase; a->lines_b = s->err_lines_before; a->lines_a = s->err_lines;
        a->fcnt = s->err_fcnt; a->ipd = s->err_ipd; a->con = s->err_con;
    }
}
static void log_attempt(const char *what, const struct attempt *a)
{
    struct line l;
    l_init(&l); l_str(&l, what);
    if (a->rc >= 0) { l_str(&l, a->rc ? "CS43198" : "OTHER CHIP"); log_line(&l); return; }
    l_err(&l, a->rc); l_str(&l, " PH"); l_dec(&l, a->phase, 1); l_str(&l, " IPD"); l_hex(&l, a->ipd, 2);
    l_str(&l, " L"); l_dec(&l, a->lines_b >> 1, 1); l_dec(&l, a->lines_b & 1u, 1); l_str(&l, ">");
    l_dec(&l, a->lines_a >> 1, 1); l_dec(&l, a->lines_a & 1u, 1); l_str(&l, " F"); l_dec(&l, a->fcnt, 1);
    log_line(&l);
}

struct regval { uint32_t reg; const char *name; int rc; uint8_t v; };
static struct regval dump[] = {
    { CS43198_CLK_CTRL, "CLK CTRL", 99, 0 }, { 0x01000Bu, "ASP SPRATE", 99, 0 },
    { CS43198_PDN, "POWER DOWN", 99, 0 }, { 0x020052u, "XTAL BIAS", 99, 0 },
    { 0x080000u, "OUT FS/GAIN", 99, 0 }, { 0x090000u, "PCM FILTER", 99, 0 },
    { 0x090001u, "PCM VOL B", 99, 0 }, { 0x090002u, "PCM VOL A", 99, 0 },
    { 0x0B0000u, "CLASS H", 99, 0 }, { CS43198_HP_DETECT, "HP DETECT", 99, 0 },
    { CS43198_HP_STATUS, "HP STATUS", 99, 0 }, { CS43198_INT_STATUS1, "INT STAT 1", 99, 0 },
    { CS43198_INT_STATUS2, "INT STAT 2", 99, 0 }, { CS43198_INT_MASK1, "INT MASK 1", 99, 0 },
};
#define NDUMP (sizeof dump / sizeof dump[0])

struct linetest { int during_rc; int after_rc; uint8_t marker; int done; };
static struct linetest lt[4];
static const int lt_order[4] = { 3, 2, 0, 1 };   /* GPIO1_4, GPIO2_14, GPIO2_1, GPIO2_2 (power last) */
static int marker_rc = 99;
static uint8_t marker_back;

/* live */
static volatile int live, hp_rc = 99;
static volatile uint8_t hp_status, hp_ctrl, int1_acc;
static volatile uint8_t g0_13 = 2, g2_8 = 2;
static volatile uint32_t n_plug, n_unplug, n_poll, n_err;
static volatile int all_done;

/* ---- the sequence ---------------------------------------------------------------------- */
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

static void line_test(int k)
{
    const struct aline *a = &lines[lt_order[k]];
    struct linetest *t = &lt[k];
    uint8_t v;
    (void)cs43198_write(&dac, CS43198_HP_DETECT, 0x02u);
    gpio_write(a->pin, 0);                       /* every line is 1 after the stock power-on */
    k_sleep(150u * MS);
    t->during_rc = cs43198_read(&dac, CS43198_DEVID_AB, &v);
    gpio_write(a->pin, 1);
    k_sleep(30u * MS);
    t->after_rc = cs43198_read(&dac, CS43198_HP_DETECT, &t->marker);
    t->done = 1;
    struct line l;
    l_init(&l); l_str(&l, a->name); l_str(&l, " LOW: ACK "); l_err(&l, t->during_rc);
    l_str(&l, ", MARKER "); if (t->after_rc) l_err(&l, t->after_rc); else l_hex(&l, t->marker, 2);
    log_line(&l);
    k_sleep(20u * MS);
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    struct line l;

    phase(0x10);
    pclk_hz = rk_clk_pclk_hz();
    lines_entry = (uint8_t)(gpio_read(BOARD_PIN_DAC_I2C_SCL) << 1 | gpio_read(BOARD_PIN_DAC_I2C_SDA));
    scl_real = rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    k_sleep(2u * MS);
    lines_init = (uint8_t)rk_i2c_lines(DAC_BUS);
    l_init(&l); l_str(&l, "I2C1C PCLK "); l_dec(&l, pclk_hz / 1000u, 1); l_str(&l, " KHZ SCL ");
    l_dec(&l, scl_real, 1); l_str(&l, " HZ"); log_line(&l);

    phase(0x11);
    id0_rc = cs43198_identify(&dac, &id0);
    note_attempt(&before_try, id0_rc);
    log_attempt("ID BEFORE LINES: ", &before_try);

    phase(0x12);
    audio_lines_stock_on();                      /* ends 18 ms after GPIO2_14 */
    lines_powered = (uint8_t)rk_i2c_lines(DAC_BUS);
    uint32_t t_on = now_ms() - 18u;
    for (ntries = 0; ntries < NTRY; ntries++) {
        uint32_t el = now_ms() - t_on;
        if (el < try_ms[ntries])
            k_sleep((try_ms[ntries] - el) * MS);
        id1_rc = cs43198_identify(&dac, &id1);
        note_attempt(&tries[ntries], id1_rc);
        l_init(&l); l_str(&l, "ID +"); l_dec(&l, try_ms[ntries], 1); l_str(&l, "MS: ");
        { char t[LINE_CH + 1]; int k = 0; while (l.s[k]) { t[k] = l.s[k]; k++; } t[k] = 0; log_attempt(t, &tries[ntries]); }
        if (id1_rc >= 0) { ntries++; break; }
    }
    mode_used = dac.read_mode;
    if (id1_rc < 0 && id0_rc < 0) {
        log_msg("NO ANSWER: SKIPPING THE REST");
        all_done = 1;
        for (;;) k_sleep(1000u * MS);
    }

    phase(0x13);
    for (unsigned i = 0; i < NDUMP; i++)
        dump[i].rc = cs43198_read(&dac, dump[i].reg, &dump[i].v);
    log_msg("REGISTER DUMP DONE");

    phase(0x14);
    if (cs43198_write(&dac, CS43198_HP_DETECT, 0x02u) == 0)
        marker_rc = cs43198_read(&dac, CS43198_HP_DETECT, &marker_back);
    if (marker_rc == 0 && marker_back == 0x02u) {
        for (int k = 0; k < 4; k++) {
            phase(0x15u + (uint32_t)k);
            line_test(k);
        }
    } else {
        log_msg("MARKER WRITE NOT READ BACK: LINE TEST SKIPPED");
    }
    /* make sure all lines are back on and the DAC answers before the live part */
    for (int i = 0; i < 4; i++)
        gpio_write(lines[i].pin, 1);
    k_sleep(20u * MS);

    phase(0x20);
    uint8_t v;
    (void)cs43198_read(&dac, CS43198_INT_STATUS1, &v);   /* clear the sticky bits */
    hp_rc = cs43198_hpdetect(&dac, 1, 0, 0);
    log_msg(hp_rc ? "HP DETECT ENABLE FAILED" : "HP DETECT ON. PLUG / UNPLUG 3.5 AND 4.4");
    all_done = 1;
    live = 1;
    uint8_t last_st = 0xFFu, last_a = 2, last_b = 2;
    uint32_t t0 = now_ms();
    for (;;) {
        uint8_t st, i1, ctrl;
        int e = cs43198_read(&dac, CS43198_HP_STATUS, &st);
        if (!e) e = cs43198_read(&dac, CS43198_INT_STATUS1, &i1);
        if (!e) e = cs43198_read(&dac, CS43198_HP_DETECT, &ctrl);
        n_poll++;
        if (e) { n_err++; hp_rc = e; k_sleep(100u * MS); continue; }
        hp_rc = 0;
        hp_status = st;
        hp_ctrl = ctrl;
        int1_acc |= i1;
        if (i1 & CS43198_HP_PLUG) n_plug++;
        if (i1 & CS43198_HP_UNPLUG) n_unplug++;
        uint8_t a = (uint8_t)gpio_read(BOARD_PIN_HP_DETECT_B), b = (uint8_t)gpio_read(BOARD_PIN_HP_DETECT_A);
        g0_13 = a;
        g2_8 = b;
        uint8_t s2 = st & (CS43198_HP_PLUG | CS43198_HP_UNPLUG);
        /* the unplug event bit re-sets on every read while nothing is detected (M7a R2): log changes and plug events
           only */
        if (s2 != last_st || a != last_a || b != last_b || (i1 & CS43198_HP_PLUG)) {
            l_init(&l); l_ms(&l, now_ms() - t0); l_str(&l, " DAC ");
            l_str(&l, (st & CS43198_HP_PLUG) ? "PLUG" : "----"); l_str(&l, (st & CS43198_HP_UNPLUG) ? " UNPL" : " ----");
            l_str(&l, (i1 & CS43198_HP_PLUG) ? " +P" : "   "); l_str(&l, (i1 & CS43198_HP_UNPLUG) ? "+U" : "  ");
            l_str(&l, " G0_13 "); l_dec(&l, a, 1); l_str(&l, " G2_8 "); l_dec(&l, b, 1);
            log_line(&l);
            last_st = s2; last_a = a; last_b = b;
        }
        k_sleep(50u * MS);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------- */
#define CORNER_R 62
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R) return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

#define NPAGES 4
static int page;

static void draw_id(const char *what, int rc, const struct cs43198_id *id)
{
    struct line l;
    l_init(&l); l_str(&l, what);
    if (rc < 0 || rc == 99) { l_err(&l, rc); row(&l, RED); return; }
    l_hex(&l, id->ab, 2); l_hex(&l, id->cd, 2); l_hex(&l, id->e, 2); l_str(&l, " REV "); l_hex(&l, id->rev, 2);
    l_str(&l, " SUB "); l_hex(&l, id->subrev, 2); l_str(&l, rc ? " CS43198" : " ?");
    row(&l, rc ? GREEN : YELLOW);
}

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M7A DAC (SILENT)  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/4");
    row(&l, YELLOW);
    const struct rk_i2c_stats *s = rk_i2c_stats(DAC_BUS);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, all_done ? " DONE" : " RUNNING");
    l_str(&l, " I2C "); l_dec(&l, s->xfers, 1); l_str(&l, "/"); l_dec(&l, s->naks, 1); l_str(&l, "N/");
    l_dec(&l, s->timeouts, 1); l_str(&l, "T");
    row(&l, all_done ? GREEN : YELLOW);

    if (page == 0) {
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else if (page == 1) {
        row_s("AUDIO LINES AS THE LOADER LEFT THEM:", CYAN);
        row_s("LINE             MUX OUT DR IN", GREY);
        for (int i = 0; i < 5; i++) {
            const struct pinstate *p = &at_entry[i];
            l_init(&l); l_str(&l, lines[i].name); while (l.n < 17) l_str(&l, " ");
            l_dec(&l, p->mux, 2); l_str(&l, "  "); l_dec(&l, p->out, 1); l_str(&l, "   "); l_dec(&l, p->dr, 1);
            l_str(&l, "  "); l_dec(&l, p->in, 1); row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "GRF IOMUX_CON "); l_hex(&l, iomux_con_entry, 4); l_str(&l, " GPIO2B MUX ");
        l_hex(&l, i2c_iomux_entry, 4); l_str(&l, " RST "); l_dec(&l, rst_gpio_entry, 1); row(&l, WHITE);
        row_s("CS43198 ID (43 19 8X):", CYAN);
        draw_id("BEFORE LINES ", id0_rc, &id0);
        draw_id("AFTER LINES  ", id1_rc, &id1);
        l_init(&l); l_str(&l, "READ FORM "); l_str(&l, mode_used == RK_I2C_READ_RX ? "RX ONLY" : mode_used == 0 ? "TRX" : "-");
        l_str(&l, "  LAST IPD "); l_hex(&l, s->last_ipd, 2); row(&l, WHITE);
        l_init(&l); l_str(&l, "SCL/SDA ENTRY "); l_dec(&l, lines_entry >> 1, 1); l_dec(&l, lines_entry & 1u, 1);
        l_str(&l, " I2C "); l_dec(&l, lines_init >> 1, 1); l_dec(&l, lines_init & 1u, 1);
        l_str(&l, " POWERED "); l_dec(&l, lines_powered >> 1, 1); l_dec(&l, lines_powered & 1u, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "LAST ERR PH"); l_dec(&l, s->err_phase, 1); l_str(&l, " IPD "); l_hex(&l, s->err_ipd, 2);
        l_str(&l, " CON "); l_hex(&l, s->err_con, 2); l_str(&l, " FCNT "); l_dec(&l, s->err_fcnt, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "STOP T/O "); l_dec(&l, s->stop_timeouts, 1); l_str(&l, " RECOVERIES "); l_dec(&l, s->recoveries, 1);
        l_str(&l, " TRIES "); l_dec(&l, (uint32_t)ntries, 1); row(&l, WHITE);
    } else if (page == 2) {
        row_s("REGISTERS AFTER THE LINES (READ ONLY):", CYAN);
        for (unsigned i = 0; i < NDUMP; i++) {
            l_init(&l); l_hex(&l, dump[i].reg, 6); l_str(&l, " "); l_str(&l, dump[i].name);
            while (l.n < 20) l_str(&l, " ");
            if (dump[i].rc == 0) l_hex(&l, dump[i].v, 2); else if (dump[i].rc == 99) l_str(&l, "-"); else l_err(&l, dump[i].rc);
            row(&l, dump[i].rc ? RED : WHITE);
        }
    } else {
        row_s("LINE TEST (150 MS LOW, MARKER 02, RESET 04):", CYAN);
        for (int k = 0; k < 4; k++) {
            const struct linetest *t = &lt[k];
            l_init(&l); l_str(&l, lines[lt_order[k]].name); while (l.n < 16) l_str(&l, " ");
            if (!t->done) { l_str(&l, "-"); row(&l, GREY); continue; }
            l_str(&l, "ACK "); l_err(&l, t->during_rc); l_str(&l, " MARK ");
            if (t->after_rc) l_err(&l, t->after_rc); else l_hex(&l, t->marker, 2);
            l_str(&l, t->after_rc ? "" : t->marker == 0x02u ? " KEPT" : t->marker == 0x04u ? " RESET" : " ?");
            row(&l, WHITE);
        }
        row_s("HEADPHONE DETECT, LIVE:", CYAN);
        if (!live) { row_s("(NOT STARTED)", GREY); return; }
        l_init(&l); l_str(&l, "DAC HP_DETECT "); l_hex(&l, hp_ctrl, 2); l_str(&l, " STATUS "); l_hex(&l, hp_status, 2);
        l_str(&l, " "); l_err(&l, hp_rc); row(&l, hp_rc ? RED : WHITE);
        l_init(&l); l_str(&l, "  PLUG_DBC "); l_dec(&l, (hp_status >> 6) & 1u, 1); l_str(&l, "  UNPLUG_DBC ");
        l_dec(&l, (hp_status >> 5) & 1u, 1); row(&l, (hp_status & CS43198_HP_PLUG) ? GREEN : WHITE);
        l_init(&l); l_str(&l, "  STICKY +PLUG "); l_dec(&l, n_plug, 1); l_str(&l, "  +UNPLUG "); l_dec(&l, n_unplug, 1);
        row(&l, WHITE);
        l_init(&l); l_str(&l, "GPIO0_13 (3.5) "); l_dec(&l, g0_13, 1); l_str(&l, "   GPIO2_8 "); l_dec(&l, g2_8, 1);
        row(&l, WHITE);
        l_init(&l); l_str(&l, "POLLS "); l_dec(&l, n_poll, 1); l_str(&l, " ERRORS "); l_dec(&l, n_err, 1); row(&l, GREY);
        row_s("CHANGE LOG: PAGE 1", GREY);
    }
}

static struct k_task t_test, t_ui;

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t shown_log = 0xFFFFFFFFu, shown_poll = 0;
    int shown_page = -1, shown_done = -1;
    uint32_t last = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 200u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS && e.type != INPUT_REPEAT) continue;
            if (e.key == KEY_RIGHT || e.key == KEY_DOWN) page = (page + 1) % NPAGES;
            if (e.key == KEY_LEFT || e.key == KEY_UP) page = (page + NPAGES - 1) % NPAGES;
        }
        uint32_t t = now_ms();
        int changed = page != shown_page || all_done != shown_done ||
                      (page == 0 && log_head != shown_log) || (page == 3 && n_poll != shown_poll);
        if (changed && (page != shown_page || t - last > 300u)) {
            draw_page();
            shown_page = page;
            shown_done = all_done;
            shown_log = log_head;
            shown_poll = n_poll;
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_test[768] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 768, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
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

    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    rst_gpio_entry = (uint32_t)cru_in_reset(RST_GPIO0) | (uint32_t)cru_in_reset(RST_GPIO1) << 1;
    cru_reset(RST_GPIO0, 0);                     /* release only (a block in reset reads as zero) */
    cru_reset(RST_GPIO1, 0);
    /* the audio lines and the I2C pins before anything here touches them */
    for (int i = 0; i < 5; i++)
        snap_pin(i, &at_entry[i]);
    iomux_con_entry = GRF_REG(GRF_IOMUX_CON) & 0xFFFFu;
    i2c_iomux_entry = GRF_REG(GRF_IOMUX(2, 1)) & 0xFFFFu;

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
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14 and GPIO1_4 as GPIO; they are driven only by the test task */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    /* headphone detect inputs: GPIO, pulls as the loader left them (M5) */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0C00u, 0u);          /* GPIO0_13 */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x0003u, 0u);          /* GPIO2_8 */
    gpio_set_input(BOARD_PIN_HP_DETECT_A);
    gpio_set_input(BOARD_PIN_HP_DETECT_B);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &test_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);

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
