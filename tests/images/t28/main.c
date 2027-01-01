/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T28: how long writes to the internal flash take, by size and by order. The library's file (a few big parts filled from
 * front to back in turn) and copies over USB are planned on these figures; M12b only timed the settings' two sectors.
 *
 * Writes go only to the last 512 KiB of MUNIX's own area (decision D-017 stage 1): sectors 1024 to 2047 of it. The first
 * 1024, which hold the settings, the copy of a theme, the favourites and the internal volume's index, are outside this
 * image's write guard, and their checksum is compared after every run, like those of the 256 sectors below the area and
 * the 16 above it.
 *
 *   (by itself)   all tests once, 5 s after the start; the page changes only between them
 *   A             all tests again
 *   LEFT / RIGHT  the test whose pauses are listed below the table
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
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/area.h"
#include "munix/cfgstore.h"

#if !MSHC_WRITES
#error "T28 needs the mshc option writes"
#endif

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_CMD   2u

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
/* right-aligned in w characters */
static void l_num(struct line *l, uint32_t v, int w)
{
    char b[12];
    const char *d = con_dec(b, v, 0);
    int n = 0;
    while (d[n]) n++;
    for (; w > n; w--) l_str(l, " ");
    l_str(l, d);
}
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }


#define KEPT     1024u                           /* sectors at the area's start that are never written here */
#define ROOM     (PART_MUNIX_SECTORS - KEPT)     /* 1024 */
#define BIG      128u                            /* the longest write */
#define PAUSE_US 10000u                          /* a write that takes longer counts as a pause */
#define PAUSES   40
_Static_assert(MSHC_WRITE_MAX >= BIG, "option soc-rknanod-mshc.write_max");
_Static_assert(PART_THEME_SECTOR + 16u <= KEPT && AREA_FAV_SECTOR + AREA_FAV_COUNT <= KEPT && AREA_INDEX_SECTOR + AREA_INDEX_COUNT <= KEPT,
               "the settings, the theme's copy, the favourites and the library's index are kept");

enum order { FRONT, PLACES, JUMPS, ONE };
static const struct test { const char *name; uint8_t order, size, places, gap_ms; uint16_t n; } tests[] = {
    { "1 SECTOR",  FRONT,  1,   1, 0,  512 },
    { "8",         FRONT,  8,   1, 0,  128 },
    { "32",        FRONT,  32,  1, 0,  32 },
    { "128",       FRONT,  128, 1, 0,  8 },
    { "2 PLACES",  PLACES, 1,   2, 0,  512 },
    { "5 PLACES",  PLACES, 1,   5, 0,  512 },
    { "5 PL. X 8", PLACES, 8,   5, 0,  125 },
    { "JUMPS",     JUMPS,  1,   1, 0,  512 },
    { "SAME ONE",  ONE,    1,   1, 0,  256 },
    { "20MS REST", FRONT,  1,   1, 20, 256 },
};
#define TESTS ((int)(sizeof tests / sizeof *tests))

struct result {
    uint32_t n, min, max, sum, npause, pause_sum;/* microseconds */
    int rc;                                      /* 0, else the write that failed ended the test */
    uint32_t wrong;                              /* sectors that read back different */
    uint16_t at[PAUSES], ms[PAUSES];             /* the pauses: which write (from 1), how long */
};
static struct result res[TESTS];

static struct sd_card card;
static struct part_int0 pmap;
static uint32_t buf[BIG * 128u];
static volatile int phase, now, sel;             /* phase: 0 starting, 1 ready, 2 running */
static volatile uint32_t runs, crc0[3], crc1[3], key_cmd;
static volatile int card_ok;

/* the same rule as for the settings, and never the area's first KEPT sectors */
static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct part_int0 *m = ctx;
    return part_write_allowed_munix(m, lba, n) == PART_ALLOW && lba >= part_munix_base(m) + KEPT;
}

/* where write i of a test goes, counted from the area's start; every sector once, but for ONE */
static uint32_t place(const struct test *t, uint32_t i)
{
    switch (t->order) {
    case PLACES: return KEPT + (i % t->places) * (ROOM / t->places / 8u * 8u) + i / t->places * t->size;
    case JUMPS:  return KEPT + i * 1109u % ROOM; /* 1109 has no factor in common with 1024 */
    case ONE:    return KEPT;
    default:     return KEPT + i * t->size;
    }
}

/* a sector's words: different for every run, test, write and place, so that a write lost or gone astray shows */
static uint32_t word(uint32_t seed, uint32_t lba, uint32_t w) { return (seed ^ lba * 0x9E3779B1u) + w * 0x01000193u; }
static uint32_t seed_of(int t, uint32_t i) { return runs << 24 | (uint32_t)t << 16 | i; }

static uint32_t crc_range(uint32_t lba, uint32_t n)
{
    uint32_t c = 0;
    for (uint32_t k; n; lba += k, n -= k) {
        k = n < BIG ? n : BIG;
        if (sd_read(&card, lba, k, buf)) return 0xFFFFFFFFu;
        c = cfg_crc32(buf, k * 512u, c);
    }
    return c;
}

static void outside(volatile uint32_t c[3])
{
    uint32_t base = part_munix_base(&pmap);
    c[0] = crc_range(base - 256u, 256u);
    c[1] = crc_range(base, KEPT);
    c[2] = crc_range(pmap.cfg_end, 16u);
}

static void run(int k)
{
    const struct test *t = &tests[k];
    struct result *r = &res[k];
    uint32_t base = part_munix_base(&pmap);
    *r = (struct result){ .min = 0xFFFFFFFFu };
    for (uint32_t i = 0; i < t->n; i++) {
        uint32_t lba = place(t, i), seed = seed_of(k, i);
        for (uint32_t s = 0; s < t->size; s++)
            for (uint32_t w = 0; w < 128u; w++) buf[s * 128u + w] = word(seed, lba + s, w);
        if (t->gap_ms) k_sleep(t->gap_ms * MS);
        k_time_t t0 = port_now();
        r->rc = sd_write(&card, base + lba, t->size, buf);
        uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
        if (r->rc) return;
        r->n++;
        r->sum += us;
        if (us < r->min) r->min = us;
        if (us > r->max) r->max = us;
        if (us > PAUSE_US) {
            if (r->npause < PAUSES) { r->at[r->npause] = (uint16_t)(i + 1u); r->ms[r->npause] = (uint16_t)(us / 1000u); }
            r->npause++;
            r->pause_sum += us;
        }
    }
    for (uint32_t i = t->order == ONE ? t->n - 1u : 0; i < t->n; i++) {
        uint32_t lba = place(t, i), seed = seed_of(k, i);
        if (sd_read(&card, base + lba, t->size, buf)) { r->wrong += t->size; continue; }
        for (uint32_t s = 0; s < t->size; s++)
            for (uint32_t w = 0; w < 128u; w++)
                if (buf[s * 128u + w] != word(seed, lba + s, w)) { r->wrong++; break; }
    }
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    if (sd_identify(&card, MSHC_EMMC) == 0) {
        if (card.is_sd && sd_set_width4(&card) == 0) {
            sd_set_clock(&card, 25000000u);
            if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
        }
        card_ok = 1;
    }
    if (card_ok && sd_read(&card, 64, 2, buf) == 0 &&
        part_map_int0(&pmap, (const uint8_t *)buf, (const uint8_t *)buf + 512, card.sectors) && pmap.valid) {
        mshc_set_write_guard(MSHC_EMMC, guard, &pmap);
        outside(crc0);
        outside(crc1);
    }
    phase = 1;
    for (;;) {
        uint32_t got;
        int first = !runs && pmap.valid;         /* once without a key */
        int late = k_wait(BIT_CMD, first ? 5000u * MS : K_FOREVER, &got) != 0;
        uint32_t c = key_cmd;
        key_cmd = 0;
        if ((c != KEY_A && !(first && late)) || !pmap.valid) continue;
        phase = 2;
        runs++;
        for (now = 0; now < TESTS; now++) {
            k_sleep(300u * MS);                  /* the page is drawn now: a test leaves the display's task no time */
            run(now);
        }
        outside(crc1);
        phase = 1;
    }
}

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void l_to(struct line *l, int col) { while (l->n < col) l_str(l, " "); }

static void draw(void)
{
    struct line l;
    int bad = 0;
    row_y = 19;
    l_init(&l); l_str(&l, "T28 WRITE TIMES  ");
    if (phase == 2) { l_str(&l, "RUNNING "); l_dec(&l, (uint32_t)now + 1u, 0); l_str(&l, " OF "); l_dec(&l, TESTS, 0); }
    else l_str(&l, phase ? runs ? "DONE. A: AGAIN" : "STARTS IN 5 S" : "STARTING");
    if (runs) { l_str(&l, "  RUN "); l_dec(&l, runs, 0); }
    row(&l, phase == 1 ? GREEN : YELLOW);
    if (phase && !pmap.valid) {
        l_init(&l); l_str(&l, card_ok ? "NO MAP: " : "NO FLASH"); if (card_ok && pmap.why) l_str(&l, pmap.why); row(&l, RED);
        l_init(&l); l_str(&l, "NO WRITE GUARD: NOTHING WILL BE WRITTEN"); row(&l, RED);
        return;
    }
    row_y += 2;
    l_init(&l); l_str(&l, "MICROSECS     N    MIN    AVG    MAX   P  KB/S"); row(&l, GREY);
    for (int k = 0; k < TESTS; k++) {
        const struct result *r = &res[k];
        l_init(&l); l_str(&l, tests[k].name); l_to(&l, 11);
        int ready = r->n && !(phase == 2 && now <= k);
        if (r->rc) { l_str(&l, "WRITE "); l_dec(&l, r->n + 1u, 0); l_str(&l, " FAILED, CODE "); l_dec(&l, (uint32_t)(r->rc < 0 ? -r->rc : r->rc), 0); }
        else if (r->wrong) { l_dec(&l, r->wrong, 0); l_str(&l, " SECTORS READ BACK WRONG"); }
        else if (ready) {
            l_num(&l, r->n, 4); l_num(&l, r->min, 7); l_num(&l, r->sum / r->n, 7); l_num(&l, r->max, 7); l_num(&l, r->npause, 4);
            l_num(&l, (uint32_t)((uint64_t)r->n * tests[k].size * 500000u / r->sum), 6);
        }
        bad |= r->rc || r->wrong;
        row(&l, r->rc || r->wrong ? RED : k == sel ? CYAN : WHITE);
    }
    row_y += 2;
    const struct result *r = &res[sel];
    l_init(&l); l_str(&l, tests[sel].name); l_str(&l, ": "); l_dec(&l, r->npause, 0); l_str(&l, " OVER 10 MS (P), "); l_dec(&l, r->pause_sum / 1000u, 0);
    l_str(&l, " MS IN ALL"); row(&l, CYAN);
    l_init(&l); l_str(&l, "AT WRITE:MS  (LEFT / RIGHT: ANOTHER TEST)"); row(&l, GREY);
    for (int i = 0, k = 0; i < 5; i++) {
        l_init(&l);
        for (; k < PAUSES && k < (int)r->npause && l.n <= 38; k++) {
            l_dec(&l, r->at[k], 0); l_str(&l, ":"); l_dec(&l, r->ms[k], 0); l_str(&l, " ");
        }
        row(&l, WHITE);
    }
    row_y += 2;
    static const char *const what[3] = { "BELOW ", "  KEPT ", "  ABOVE " };
    int same = 1;
    l_init(&l);
    for (int i = 0; i < 3; i++) {
        int ok = crc0[i] == crc1[i] && crc0[i] != 0xFFFFFFFFu;
        l_str(&l, what[i]); l_str(&l, ok ? "SAME" : "CHANGED"); same &= ok;
    }
    row(&l, same ? WHITE : RED);
    l_init(&l); l_str(&l, "SECTORS "); l_dec(&l, mshc_writes_done(), 0); l_str(&l, "  REFUSED "); l_dec(&l, mshc_refused(), 0);
    if (runs && phase == 1) l_str(&l, !bad && same ? "  ALL READ BACK OK" : "  FAILED");
    row(&l, bad || !same ? RED : runs && phase == 1 ? GREEN : GREY);
}

static struct k_task t_test, t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_LEFT) sel = (sel + TESTS - 1) % TESTS;
            else if (e.key == KEY_RIGHT) sel = (sel + 1) % TESTS;
            else if (e.key == KEY_A && phase == 1 && !key_cmd) { key_cmd = e.key; k_signal(&t_test, BIT_CMD); }
        }
        draw();
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st0)
{
    (void)st0;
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
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &test_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    (void)ipsr;
    cpu_system_reset();
}
