/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M12b: the settings store on the device, MUNIX's first flash writes (decision D-017 stage 1; alpha gate A-6).
 * Writes go only to MUNIX's area, the last 1 MiB of part 1 (physical 0x83800-0x83FFF on the AP30), through the
 * write guard part_write_allowed_munix; with an invalid partition map no guard is set and nothing can be written.
 *
 * At power-up: identify the internal card, map the partitions from the IDB, open the store, count the boot (key 1)
 * and commit it. Then on keys:
 *   A      toggle the theme setting (key 2) and commit
 *   UP     power-cut loop: commit a counter (key 3) over and over until a key; hold Power ~8 s during it to cut
 *          the power mid-write, then the next boot shows what the store recovered
 *   DOWN   timing: 100 commits, min / average / max
 *   B      guard check: a write to the sector just below the area must be refused (that sector is unused by stock,
 *          so even a broken guard would only change an empty sector; it is read before and after)
 *   LEFT   checksums again of the 256 sectors below the area and the 16 above it (part 2's first sectors): they
 *          must never change
 * Store files: services/cfgstore; specs storage.md § Writes and the settings store.
 */
#include <stdint.h>
/* no <string.h> (freestanding): __builtin_memcmp calls the image's own (soc/rknanod/src/libc.c) */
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
#include "munix/cfgstore.h"

#if !MSHC_WRITES
#error "M12b needs the mshc option writes"
#endif

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_CMD   2u

#define K_BOOTS   1u
#define K_THEME   2u
#define K_COUNTER 3u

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

static struct sd_card card;
static struct part_int0 pmap;
static struct cfg_store st;
static uint32_t sec[128 * 16];                   /* 16 sectors */

static volatile int phase;                       /* 0 starting, 1 ready, 2 loop, 3 timing */
static volatile int card_ok, open_rc = 99, boot_rc = 99, last_rc = 99;
static volatile uint32_t boots, theme, counter, loop_n;
static volatile uint32_t t_min, t_max, t_avg, t_n;
static volatile int guard_rc = 99, guard_same = -1;
static volatile uint32_t crc_below0, crc_above0, crc_below, crc_above, crc_checks;
static volatile uint32_t key_cmd;

static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    return part_write_allowed_munix((const struct part_int0 *)ctx, lba, n) == PART_ALLOW;
}

static int io_read(void *ctx, uint32_t lba, uint32_t n, void *buf) { return sd_read((struct sd_card *)ctx, lba, n, buf); }
static int io_write(void *ctx, uint32_t lba, uint32_t n, const void *buf) { return sd_write((struct sd_card *)ctx, lba, n, buf); }

/* CRC-32 of n sectors from lba, read 16 at a time */
static uint32_t crc_range(uint32_t lba, uint32_t n)
{
    uint32_t c = 0;
    while (n) {
        uint32_t k = n < 16u ? n : 16u;
        if (sd_read(&card, lba, k, sec))
            return 0xFFFFFFFFu;
        c = cfg_crc32(sec, k * 512u, c);
        lba += k;
        n -= k;
    }
    return c;
}

static void check_outside(int first)
{
    uint32_t base = part_munix_base(&pmap);
    uint32_t b = crc_range(base - 256u, 256u), a = crc_range(pmap.cfg_end, 16u);
    if (first) {
        crc_below0 = b;
        crc_above0 = a;
    }
    crc_below = b;
    crc_above = a;
    crc_checks++;
}

static void timed_commit(void)
{
    k_time_t t0 = port_now();
    last_rc = cfg_commit(&st);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    if (last_rc == CFG_OK) {
        if (!t_n || us < t_min) t_min = us;
        if (us > t_max) t_max = us;
        t_avg = (t_avg * t_n + us) / (t_n + 1u);
        t_n++;
    }
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    if (sd_identify(&card, MSHC_EMMC) == 0) {
        if (card.is_sd && sd_set_width4(&card) == 0) {
            sd_set_clock(&card, 25000000u);
            if (sd_set_high_speed(&card) == 0)
                sd_set_clock(&card, 50000000u);
        }
        card_ok = 1;
    }
    static uint32_t idb[256];
    if (card_ok && sd_read(&card, 64, 2, idb) == 0 &&
        part_map_int0(&pmap, (const uint8_t *)idb, (const uint8_t *)idb + 512, card.sectors) && pmap.valid) {
        mshc_set_write_guard(MSHC_EMMC, guard, &pmap);   /* stage 1: MUNIX's area only */
        check_outside(1);
        static const struct cfg_io io = { &card, io_read, io_write };
        open_rc = cfg_open(&st, &io, part_munix_base(&pmap), PART_CFG_SLOTS, PART_CFG_SLOT_SECT);
        boots = cfg_get_u32(&st, K_BOOTS, 0) + 1u;
        theme = cfg_get_u32(&st, K_THEME, 0);
        counter = cfg_get_u32(&st, K_COUNTER, 0);
        if (cfg_set_u32(&st, K_BOOTS, boots) == CFG_OK)
            timed_commit();
        boot_rc = last_rc;
    }
    phase = 1;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_CMD, 1000u * MS, &got);
        uint32_t c = key_cmd;
        key_cmd = 0;
        if (!pmap.valid || !c)
            continue;
        if (c == KEY_A) {
            theme ^= 1u;
            (void)cfg_set_u32(&st, K_THEME, theme);
            timed_commit();
        } else if (c == KEY_UP) {
            phase = 2;
            loop_n = 0;
            while (!key_cmd) {
                counter++;
                (void)cfg_set_u32(&st, K_COUNTER, counter);
                timed_commit();
                loop_n++;
                if (last_rc != CFG_OK)
                    break;
                k_sleep(2u * MS);                /* the display task (lower priority) keeps drawing */
            }
            key_cmd = 0;
            phase = 1;
        } else if (c == KEY_DOWN) {
            phase = 3;
            t_n = 0; t_min = 0; t_max = 0; t_avg = 0;
            for (int i = 0; i < 100; i++) {
                (void)cfg_set_u32(&st, 4u, (uint32_t)i + st.seq);   /* key 4: scratch value, always new */
                timed_commit();
                if (last_rc != CFG_OK)
                    break;
            }
            phase = 1;
        } else if (c == KEY_B) {
            uint32_t below = part_munix_base(&pmap) - 1u;
            static uint32_t before[128], probe[128];
            int same = -1;
            if (sd_read(&card, below, 1, before) == 0) {
                for (int i = 0; i < 128; i++) probe[i] = 0x4D554E58u;   /* "MUNX" */
                guard_rc = sd_write(&card, below, 1, probe);
                if (sd_read(&card, below, 1, sec) == 0)
                    same = __builtin_memcmp(before, sec, 512) == 0;
            }
            guard_same = same;
        } else if (c == KEY_LEFT) {
            check_outside(0);
        }
    }
}

static const char *rc_name(int r)
{
    switch (r) {
    case CFG_OK: return "OK";
    case CFG_FRESH: return "FRESH";
    case CFG_ENOSPC: return "NO SPACE";
    case CFG_EIO: return "IO ERROR";
    case CFG_EVERIFY: return "VERIFY FAILED";
    case CFG_ERDONLY: return "READ-ONLY";
    case 99: return "-";
    default: return "ERROR";
    }
}

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}

static void draw(void)
{
    struct line l;
    row_y = 6;
    l_init(&l); l_str(&l, "M12B SETTINGS STORE  ");
    l_str(&l, phase == 0 ? "STARTING" : phase == 2 ? "COMMIT LOOP" : phase == 3 ? "TIMING" : "READY");
    row(&l, phase == 1 ? GREEN : YELLOW);
    l_init(&l); l_str(&l, "CARD "); l_str(&l, card_ok ? (card.ccs ? "OK BLOCK-ADDR" : "OK BYTE-ADDR") : "NOT FOUND");
    l_str(&l, "  MAP "); l_str(&l, pmap.valid ? "OK" : pmap.why ? pmap.why : "-");
    row(&l, card_ok && pmap.valid ? WHITE : RED);
    if (!pmap.valid) {
        l_init(&l); l_str(&l, "NO WRITE GUARD: NOTHING WILL BE WRITTEN"); row(&l, RED);
        return;
    }
    l_init(&l); l_str(&l, "AREA "); l_hex(&l, part_munix_base(&pmap), 5); l_str(&l, "-"); l_hex(&l, pmap.cfg_end - 1u, 5);
    l_str(&l, "  SLOTS "); l_dec(&l, PART_CFG_SLOTS, 0); l_str(&l, "x"); l_dec(&l, PART_CFG_SLOT_SECT, 0);
    row(&l, GREY);
    row_y += 4;
    l_init(&l); l_str(&l, "OPEN "); l_str(&l, rc_name(open_rc)); l_str(&l, "  BOOT COMMIT "); l_str(&l, rc_name(boot_rc));
    row(&l, open_rc == CFG_OK || open_rc == CFG_FRESH ? WHITE : RED);
    l_init(&l); l_str(&l, "SEQ "); l_dec(&l, st.seq, 0); l_str(&l, "  SLOT "); l_dec(&l, st.good, 0);
    l_str(&l, "  NEXT "); l_dec(&l, st.next, 0); l_str(&l, "  BYTES "); l_dec(&l, st.len, 0); row(&l, WHITE);
    l_init(&l); l_str(&l, "AT OPEN: TORN/BAD SLOTS "); l_dec(&l, st.skipped_bad, 0); l_str(&l, "  UNREADABLE "); l_dec(&l, st.unreadable, 0);
    row(&l, st.skipped_bad || st.unreadable ? YELLOW : WHITE);
    l_init(&l); l_str(&l, "COMMITS "); l_dec(&l, st.commits, 0); l_str(&l, "  RETRIES "); l_dec(&l, st.verify_retries, 0);
    l_str(&l, "  LAST "); l_str(&l, rc_name(last_rc)); row(&l, st.verify_retries ? YELLOW : WHITE);
    row_y += 4;
    l_init(&l); l_str(&l, "BOOTS "); l_dec(&l, boots, 0); l_str(&l, "  THEME "); l_str(&l, theme ? "LIGHT" : "DARK");
    row(&l, CYAN);
    l_init(&l); l_str(&l, "COUNTER "); l_dec(&l, counter, 0);
    if (phase == 2) { l_str(&l, "  THIS LOOP "); l_dec(&l, loop_n, 0); }
    row(&l, CYAN);
    l_init(&l); l_str(&l, "COMMIT US MIN "); l_dec(&l, t_min, 0); l_str(&l, " AVG "); l_dec(&l, t_avg, 0);
    l_str(&l, " MAX "); l_dec(&l, t_max, 0); l_str(&l, " N "); l_dec(&l, t_n, 0); row(&l, WHITE);
    row_y += 4;
    l_init(&l); l_str(&l, "SECTORS WRITTEN "); l_dec(&l, mshc_writes_done(), 0); l_str(&l, "  REFUSED "); l_dec(&l, mshc_refused(), 0);
    row(&l, WHITE);
    l_init(&l); l_str(&l, "GUARD (B) ");
    if (guard_rc == 99) l_str(&l, "NOT RUN");
    else {
        l_str(&l, guard_rc == MSHC_EREFUSED ? "REFUSED" : "NOT REFUSED");
        l_str(&l, guard_same == 1 ? ", SECTOR SAME" : guard_same == 0 ? ", SECTOR CHANGED" : ", READ FAILED");
    }
    row(&l, guard_rc == 99 ? GREY : guard_rc == MSHC_EREFUSED && guard_same == 1 ? GREEN : RED);
    l_init(&l); l_str(&l, "BELOW "); l_hex(&l, crc_below, 8); l_str(&l, crc_below == crc_below0 ? " SAME" : " CHANGED");
    l_str(&l, "  ABOVE "); l_hex(&l, crc_above, 8); l_str(&l, crc_above == crc_above0 ? " SAME" : " CHANGED");
    row(&l, crc_below == crc_below0 && crc_above == crc_above0 ? WHITE : RED);
    l_init(&l); l_str(&l, "CHECKS "); l_dec(&l, crc_checks, 0); l_str(&l, "  (LEFT: CHECK AGAIN)"); row(&l, GREY);
    row_y += 4;
    l_init(&l); l_str(&l, "A THEME  UP LOOP  DOWN TIMING  B GUARD"); row(&l, GREY);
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
            /* Power is left alone: holding it ~8 s cuts the power (the power-cut test) */
            if (e.type != INPUT_PRESS || e.key == INPUT_KEY_POWER)
                continue;
            if (phase == 2) {                    /* any other key ends the loop */
                key_cmd = e.key;
            } else if (phase == 1 && !key_cmd) {
                key_cmd = e.key;
                k_signal(&t_test, BIT_CMD);
            }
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
