/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M6a: storage, read-only (specs test_images.md § T4; storage.md). Answers ST-1 (internal chip SD or MMC), ST-3
 * (throughput, PIO), ST-5 (content of physical 0..0x3F and 0x1C00..0x1FFF), AU-A9 (= ST-3).
 *
 * Runs once at boot, then shows the results on pages (Left / Right):
 *  1 summary   2 internal registers   3 microSD registers + MBR   4 ST-5 CRCs   5 benchmark internal
 *  6 benchmark microSD   7 integrity CRCs
 * Internal flash: identification at 400 kHz 1-bit, content checks (FW1 header at physical 0x2000, IDB copy 0 at
 * physical 64), then 4-bit 24 MHz and High Speed 48 MHz, each with a benchmark; ST-5 reads; CRC32 of the FW2 slot
 * (the host compares it with the official image) and of our own image in FW1. microSD (if a card is in): the
 * same identification and benchmark, and its MBR.
 *
 * Nothing is ever written: the driver has no write path and refuses every command off the allow-list (see
 * munix/rk_mshc.h). At the end both cards are put back in the idle state (CMD0). Leave with the 8 s wheel hold
 * (cable in), as test_images.md § T4 asks.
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

#define MS K_TICKS_PER_MS
#define TICKS_PER_US 24u
#define BIT_INPUT 1u

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D364131u                /* "M6A1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M6A_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- sector buffer: 256 sectors in SYSRAM0 (NOLOAD buffer) -------------------------- */
#define BUF_SECT 256u
static uint8_t *const buf = (uint8_t *)CFG_BUF_M6A_SECTORS_BASE;
_Static_assert(CFG_BUF_M6A_SECTORS_SIZE >= BUF_SECT * 512u, "sector buffer");

/* ---- CRC-32 (zlib polynomial, as Python's zlib.crc32) ------------------------------- */
static uint32_t crc_tab[256];
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
}
static uint32_t crc_upd(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--)
        crc = crc_tab[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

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
static void l_chr(struct line *l, char c) { if (l->n < LINE_CH) { l->s[l->n++] = c; l->s[l->n] = 0; } }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_err(struct line *l, int e)
{
    static const char *const n[] = { "OK", "REFUSED", "TIMEOUT", "CRC", "DATA", "PARAM" };
    l_str(l, e <= 0 && e >= -5 ? n[-e] : "?");
}

#define LOG_N 12u
static char logbuf[LOG_N][LINE_CH + 1];
static uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void log_line(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

/* ---- results -------------------------------------------------------------------------- */
struct bench {
    uint32_t clk;
    uint8_t width, hs, done;
    int err;
    uint32_t n17, us17;                          /* CMD17 count, mean us */
    uint32_t us18[4];                            /* CMD18 of 8 / 64 / 256 / 256x4 sectors, us (0 = not run) */
};
static const uint32_t run_len[4] = { 8, 64, 256, 1024 };

static struct sd_card card[2];                   /* [0] internal (EMMC host), [1] microSD (SDMMC host) */
static struct mshc_regs at_entry[2];
static int ident_err[2] = { 1, 1 };
static int sd_present;
static struct bench bn[2][3];
static int fw1_magic = -1, idb_magic = -1, idb_nano = -1;
static uint32_t idb_zone_mib;
static uint32_t st5_lo_crc[8], st5_hi_crc[8], st5_hi_zero, st5_hi_ff, st5_lo_zero, st5_lo_ff;
static uint8_t st5_lo_head[16], st5_hi_head[16];
static int st5_err = 1;
static uint32_t crc_fw2, crc_fw2_us, crc_fw1img;
static int crc_err = 1;
static uint8_t mbr[4][16];
static int mbr_sig = -1;
static volatile int all_done;

/* ---- timing ----------------------------------------------------------------------------- */
static uint32_t us_since(k_time_t t0) { return (uint32_t)((port_now() - t0) / TICKS_PER_US); }

/* read n sectors in chunks of at most 256 (one command each); yields between commands so the idle task (watchdog)
   runs; returns 0 or the first error */
static int read_run(struct sd_card *c, uint32_t lba, uint32_t n, uint32_t *crc, uint32_t *us)
{
    uint32_t t = 0;
    while (n) {
        uint32_t lim = c->clk_hz < 1000000u ? 8u : BUF_SECT;   /* 400 kHz: short commands (watchdog) */
        uint32_t k = n > lim ? lim : n;
        k_time_t t0 = port_now();
        int e = sd_read(c, lba, k, buf);
        t += us_since(t0);
        if (e)
            return e;
        if (crc)
            *crc = crc_upd(*crc, buf, k * 512u);
        lba += k;
        n -= k;
        k_sleep(10u * MS);   /* real idle time: the watchdog is fed by the idle task */
    }
    if (us)
        *us = t;
    return 0;
}

/* benchmark at the card's current mode; lba0 = start of a region with real data */
static void bench(struct sd_card *c, struct bench *b, uint32_t lba0, int slow)
{
    b->clk = c->clk_hz;
    b->width = c->width;
    b->hs = c->hs;
    b->n17 = slow ? 8u : 64u;
    uint32_t total = 0;
    for (uint32_t i = 0; i < b->n17; i++) {
        k_time_t t0 = port_now();
        int e = sd_read(c, lba0 + i * 97u, 1, buf);
        total += us_since(t0);
        if (e) { b->err = e; return; }
        if ((i & 7u) == 7u)
            k_sleep(10u * MS);   /* real idle time: the watchdog is fed by the idle task */
    }
    b->us17 = total / b->n17;
    for (int r = 0; r < 4; r++) {
        if (slow && run_len[r] > 8u)            /* 400 kHz 1-bit: ~11 ms per sector; one command stays short */
            break;
        uint32_t us;
        int e = read_run(c, lba0 + 0x1000u * (uint32_t)(r + 1), run_len[r], 0, &us);
        if (e) { b->err = e; return; }
        b->us18[r] = us;
    }
    b->done = 1;
}

static void log_ident(const char *who, struct sd_card *c, int e)
{
    struct line l;
    l_init(&l);
    l_str(&l, who);
    l_str(&l, " IDENT ");
    l_err(&l, e);
    if (e) {
        l_str(&l, " CMD");
        l_dec(&l, c->err_cmd & 0x7Fu, 1);
        if (c->err_cmd & 0x80u) l_str(&l, "(A)");
        l_str(&l, " RINT ");
        l_hex(&l, c->err_rint, 4);
    } else {
        l_str(&l, c->is_sd ? " SD" : " MMC");
        l_str(&l, " ");
        l_dec(&l, c->sectors / 2048u, 1);
        l_str(&l, " MIB");
    }
    log_line(&l);
}

/* ---- the test sequence --------------------------------------------------------------------- */
#define PHYS_FW1   0x2000u
#define PHYS_FW2   0x11000u
#define SLOT_SECT  0xE000u                       /* the 28 MiB the updater writes (image without its CRC) */

static void run_internal(void)
{
    struct sd_card *c = &card[0];
    phase(0x10);
    int e = sd_identify(c, MSHC_EMMC);
    ident_err[0] = e;
    log_ident("INT", c, e);
    if (e)
        return;

    /* content checks at 400 kHz, 1-bit: the addressing is right if these match */
    phase(0x11);
    if (sd_read(c, PHYS_FW1, 1, buf) == 0) {
        static const char mg[8] = { 'R', 'K', 'n', 'a', 'n', 'o', 'F', 'W' };
        fw1_magic = 1;
        for (int i = 0; i < 8; i++)
            if (buf[0x1F8 + i] != (uint8_t)mg[i]) fw1_magic = 0;
    }
    if (sd_read(c, 64, 2, buf) == 0) {
        uint32_t w = (uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 | (uint32_t)buf[3] << 24;
        idb_magic = w == 0xFCDC8C3Bu;
        idb_zone_mib = (uint32_t)buf[512 + 2] | (uint32_t)buf[512 + 3] << 8;
        idb_nano = buf[512 + 0x0A] == 'N' && buf[512 + 0x0B] == 'A' && buf[512 + 0x0C] == 'N' && buf[512 + 0x0D] == 'O';
    }
    log_msg(fw1_magic == 1 && idb_magic == 1 ? "INT FW1 HEADER + IDB MAGIC OK" : "INT CONTENT CHECK FAILED");

    phase(0x12);
    bench(c, &bn[0][0], PHYS_FW2, 1);
    log_msg("INT BENCH 400 KHZ 1-BIT DONE");

    phase(0x13);
    if (c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        bench(c, &bn[0][1], PHYS_FW2, 0);
        log_msg("INT BENCH 4-BIT DEFAULT SPEED DONE");
        phase(0x14);
        if (sd_set_high_speed(c) == 0) {
            sd_set_clock(c, 50000000u);
            bench(c, &bn[0][2], PHYS_FW2, 0);
            log_msg("INT BENCH HIGH SPEED DONE");
        } else {
            log_msg("INT HIGH SPEED NOT TAKEN");
        }
    } else {
        log_msg(c->is_sd ? "INT 4-BIT NOT TAKEN" : "INT MMC: 1-BIT ONLY (NO SWITCH)");
    }

    /* ST-5: physical 0..0x3F (CRC per 8 sectors) and 0x1C00..0x1FFF (CRC per 128) */
    phase(0x15);
    st5_err = 0;
    for (int i = 0; i < 8 && !st5_err; i++) {
        if ((st5_err = sd_read(c, (uint32_t)i * 8u, 8, buf)))
            break;
        st5_lo_crc[i] = crc_upd(0, buf, 8 * 512u);
        if (i == 0)
            for (int k = 0; k < 16; k++) st5_lo_head[k] = buf[k];
        for (int s = 0; s < 8; s++) {
            int z = 1, f = 1;
            for (int k = 0; k < 512; k++) { if (buf[s * 512 + k]) z = 0; if (buf[s * 512 + k] != 0xFFu) f = 0; }
            st5_lo_zero += (uint32_t)z;
            st5_lo_ff += (uint32_t)f;
        }
    }
    for (int i = 0; i < 8 && !st5_err; i++) {
        st5_hi_crc[i] = 0;
        if ((st5_err = read_run(c, 0x1C00u + (uint32_t)i * 128u, 128, &st5_hi_crc[i], 0)))
            break;
        /* (the zero / FF counts below see all 128 sectors only when one command read them: card clock >= 1 MHz) */
        if (i == 0)
            for (int k = 0; k < 16; k++) st5_hi_head[k] = buf[k];
        for (int s = 0; s < 128; s++) {
            int z = 1, f = 1;
            for (int k = 0; k < 512; k++) { if (buf[s * 512 + k]) z = 0; if (buf[s * 512 + k] != 0xFFu) f = 0; }
            st5_hi_zero += (uint32_t)z;
            st5_hi_ff += (uint32_t)f;
        }
        k_sleep(10u * MS);   /* real idle time: the watchdog is fed by the idle task */
    }
    log_msg(st5_err ? "INT ST-5 READ FAILED" : "INT ST-5 DONE");

    /* integrity: CRC32 of the FW2 slot (28 MiB) and of our image in FW1 (first 1 MiB) */
    phase(0x16);
    crc_fw2 = 0;
    if (c->clk_hz < 20000000u) {                 /* 28 MiB at 400 kHz would take ten minutes */
        log_msg("INT CRC SKIPPED: CARD CLOCK BELOW 20 MHZ");
        return;
    }
    crc_err = read_run(c, PHYS_FW2, SLOT_SECT, &crc_fw2, &crc_fw2_us);
    if (!crc_err) {
        crc_fw1img = 0;
        crc_err = read_run(c, PHYS_FW1, 0x800u, &crc_fw1img, 0);
    }
    log_msg(crc_err ? "INT CRC READ FAILED" : "INT CRCS DONE");
}

static void run_microsd(void)
{
    struct sd_card *c = &card[1];
    sd_present = gpio_read(BOARD_PIN_CARD_DETECT) == 0;   /* active low (M5) */
    if (!sd_present) {
        log_msg("MICROSD: NO CARD");
        return;
    }
    phase(0x20);
    int e = sd_identify(c, MSHC_SDMMC);
    ident_err[1] = e;
    log_ident("SD", c, e);
    if (e)
        return;
    if (sd_read(c, 0, 1, buf) == 0) {
        mbr_sig = buf[510] == 0x55u && buf[511] == 0xAAu;
        for (int p = 0; p < 4; p++)
            for (int k = 0; k < 16; k++)
                mbr[p][k] = buf[446 + p * 16 + k];
    }
    phase(0x21);
    bench(c, &bn[1][0], 0x800u, 1);
    if (c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        bench(c, &bn[1][1], 0x800u, 0);
        phase(0x22);
        if (sd_set_high_speed(c) == 0) {
            sd_set_clock(c, 50000000u);
            bench(c, &bn[1][2], 0x800u, 0);
        }
    }
    log_msg("SD BENCH DONE");
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    crc_init();
    mshc_snapshot(MSHC_EMMC, &at_entry[0]);
    mshc_snapshot(MSHC_SDMMC, &at_entry[1]);
    run_internal();
    run_microsd();
    phase(0x30);
    if (card[0].present) sd_go_idle(&card[0]);
    if (card[1].present) sd_go_idle(&card[1]);
    phase(0x31);
    log_msg("DONE: BOTH CARDS IDLE. LEAVE: HOLD WHEEL ~8 S");
    all_done = 1;
    for (;;)
        k_sleep(1000u * MS);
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
static void hexbytes(struct line *l, const uint8_t *p, int n) { for (int i = 0; i < n; i++) l_hex(l, p[i], 2); }

#define NPAGES 7
static int page;

static void draw_regs(const char *who, struct sd_card *c, int e)
{
    struct line l;
    if (e) {
        l_init(&l); l_str(&l, who); l_str(&l, ": NOT IDENTIFIED ("); l_err(&l, e); l_str(&l, ")"); row(&l, RED);
        return;
    }
    l_init(&l); l_str(&l, who); l_str(&l, c->is_sd ? " SD" : " MMC"); l_str(&l, c->sd_v2 ? " V2" : "");
    l_str(&l, " OCR "); l_hex(&l, c->ocr, 8); l_str(&l, " RCA "); l_hex(&l, c->rca, 4); row(&l, WHITE);
    for (int i = 3; i >= 0; i -= 2) {
        l_init(&l); l_str(&l, i == 3 ? "CID " : "    "); l_hex(&l, c->cid[i], 8); l_chr(&l, ' '); l_hex(&l, c->cid[i - 1], 8);
        row(&l, WHITE);
    }
    for (int i = 3; i >= 0; i -= 2) {
        l_init(&l); l_str(&l, i == 3 ? "CSD " : "    "); l_hex(&l, c->csd[i], 8); l_chr(&l, ' '); l_hex(&l, c->csd[i - 1], 8);
        row(&l, WHITE);
    }
    /* CID fields (SD layout; MMC differs, see the hex) */
    l_init(&l);
    l_str(&l, "MID "); l_hex(&l, sd_bits(c->cid, 127, 120), 2);
    l_str(&l, " OID "); l_chr(&l, (char)sd_bits(c->cid, 119, 112)); l_chr(&l, (char)sd_bits(c->cid, 111, 104));
    l_str(&l, " PNM ");
    for (unsigned b = 103; b >= 71 && b <= 103; b -= 8) {
        char ch = (char)sd_bits(c->cid, b, b - 7u);
        l_chr(&l, ch >= 32 && ch < 127 ? ch : '.');
    }
    row(&l, WHITE);
    l_init(&l);
    l_str(&l, "PRV "); l_hex(&l, sd_bits(c->cid, 63, 56), 2);
    l_str(&l, " PSN "); l_hex(&l, sd_bits(c->cid, 55, 24), 8);
    l_str(&l, " MDT "); l_hex(&l, sd_bits(c->cid, 19, 8), 3);
    row(&l, WHITE);
    l_init(&l); l_str(&l, "SECTORS "); l_dec(&l, c->sectors, 1); l_str(&l, " ("); l_dec(&l, c->sectors / 2048u, 1);
    l_str(&l, " MIB) "); l_str(&l, c->ccs ? "BLOCK ADDR" : "BYTE ADDR"); row(&l, WHITE);
    l_init(&l); l_str(&l, c->is_sd ? "SCR " : "ECSD192 "); hexbytes(&l, c->is_sd ? c->scr : c->sdstat, 8); row(&l, WHITE);
    l_init(&l); l_str(&l, c->is_sd ? "SDST " : "ECSD200 "); hexbytes(&l, c->sdstat + (c->is_sd ? 0 : 8), 16); row(&l, WHITE);
    l_init(&l); l_str(&l, "NOW "); l_dec(&l, c->width, 1); l_str(&l, "-BIT "); l_dec(&l, c->clk_hz / 1000u, 1);
    l_str(&l, " KHZ"); l_str(&l, c->hs ? " HS" : ""); row(&l, WHITE);
}

static void draw_bench(const char *who, struct bench *b3)
{
    struct line l;
    l_init(&l); l_str(&l, who); l_str(&l, " PIO: CMD17 MEAN US; CMD18 KB/S"); row(&l, CYAN);
    row_s("MODE          CMD17   8 SECT  64     256    1024", GREY);
    for (int m = 0; m < 3; m++) {
        struct bench *b = &b3[m];
        l_init(&l);
        if (!b->clk) { l_str(&l, "(NOT RUN)"); row(&l, GREY); continue; }
        l_dec(&l, b->clk / 1000u, 5); l_str(&l, "K "); l_dec(&l, b->width, 1); l_str(&l, b->hs ? "B HS " : "B    ");
        l_dec(&l, b->us17, 6); l_str(&l, "  ");
        for (int r = 0; r < 4; r++) {
            if (b->us18[r]) l_dec(&l, (uint32_t)((uint64_t)run_len[r] * 512u * 1000000u / 1024u / b->us18[r]), 5);
            else l_str(&l, "    -");
            l_str(&l, "  ");
        }
        row(&l, b->err ? RED : WHITE);
        if (b->err) { l_init(&l); l_str(&l, "  ERROR "); l_err(&l, b->err); row(&l, RED); }
    }
    row_s("CMD18 US:", GREY);
    for (int m = 0; m < 3; m++) {
        if (!b3[m].clk) continue;
        l_init(&l); l_str(&l, "  ");
        for (int r = 0; r < 4; r++) { l_dec(&l, b3[m].us18[r], 7); l_chr(&l, ' '); }
        row(&l, WHITE);
    }
}

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M6A STORAGE (READ-ONLY)  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/7");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, all_done ? "  DONE" : "  RUNNING"); l_str(&l, " REFUSED ");
    l_dec(&l, mshc_refused(), 1); row(&l, all_done ? GREEN : YELLOW);

    if (page == 0) {
        struct mshc_regs *r = &at_entry[0];
        row_s("EMMC HOST AS THE LOADER LEFT IT:", CYAN);
        l_init(&l); l_str(&l, "CTRL "); l_hex(&l, r->ctrl, 8); l_str(&l, " CLKDIV "); l_hex(&l, r->clkdiv, 2);
        l_str(&l, " ENA "); l_hex(&l, r->clkena, 1); l_str(&l, " CTYPE "); l_hex(&l, r->ctype, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "STATUS "); l_hex(&l, r->status, 8); l_str(&l, " RINT "); l_hex(&l, r->rintsts, 8);
        row(&l, WHITE);
        l_init(&l); l_str(&l, "FIFOTH "); l_hex(&l, r->fifoth, 8); l_str(&l, " PWREN "); l_hex(&l, r->pwren, 1);
        l_str(&l, " TMOUT "); l_hex(&l, r->tmout, 8); row(&l, WHITE);
        l_init(&l); l_str(&l, "CRU SEL7 "); l_hex(&l, r->cru_clksel7, 4); l_str(&l, " GATE1 "); l_hex(&l, r->cru_gate1, 4);
        l_str(&l, " GATE6 "); l_hex(&l, r->cru_gate6, 4); row(&l, WHITE);
        l_init(&l); l_str(&l, "FW1 HDR "); l_str(&l, fw1_magic == 1 ? "OK" : fw1_magic == 0 ? "BAD" : "-");
        l_str(&l, "  IDB MAGIC "); l_str(&l, idb_magic == 1 ? "OK" : idb_magic == 0 ? "BAD" : "-");
        l_str(&l, idb_nano == 1 ? " NANO" : ""); l_str(&l, " ZONE "); l_dec(&l, idb_zone_mib, 1); l_str(&l, " MIB");
        row(&l, fw1_magic == 1 && idb_magic == 1 ? GREEN : RED);
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else if (page == 1) {
        draw_regs("INT", &card[0], ident_err[0]);
    } else if (page == 2) {
        if (!sd_present) { row_s("NO MICROSD CARD AT BOOT", GREY); return; }
        draw_regs("SD", &card[1], ident_err[1]);
        l_init(&l); l_str(&l, "MBR SIG "); l_str(&l, mbr_sig == 1 ? "55AA" : mbr_sig == 0 ? "NONE" : "-"); row(&l, WHITE);
        for (int p = 0; p < 4; p++) {
            const uint8_t *e = mbr[p];
            uint32_t st = (uint32_t)e[8] | (uint32_t)e[9] << 8 | (uint32_t)e[10] << 16 | (uint32_t)e[11] << 24;
            uint32_t n = (uint32_t)e[12] | (uint32_t)e[13] << 8 | (uint32_t)e[14] << 16 | (uint32_t)e[15] << 24;
            l_init(&l); l_str(&l, "P"); l_dec(&l, (uint32_t)p + 1u, 1); l_str(&l, " TYPE "); l_hex(&l, e[4], 2);
            l_str(&l, " START "); l_dec(&l, st, 1); l_str(&l, " SIZE "); l_dec(&l, n / 2048u, 1); l_str(&l, " MIB");
            row(&l, WHITE);
        }
    } else if (page == 3) {
        if (st5_err) { row_s("ST-5: NOT READ", RED); return; }
        row_s("PHYS 0x0000-0x003F, CRC32 PER 8 SECTORS:", CYAN);
        for (int i = 0; i < 8; i += 4) {
            l_init(&l); for (int k = 0; k < 4; k++) { l_hex(&l, st5_lo_crc[i + k], 8); l_chr(&l, ' '); } row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "ZERO "); l_dec(&l, st5_lo_zero, 1); l_str(&l, " FF "); l_dec(&l, st5_lo_ff, 1);
        l_str(&l, " OF 64  S0 "); hexbytes(&l, st5_lo_head, 8); row(&l, WHITE);
        row_s("PHYS 0x1C00-0x1FFF, CRC32 PER 128 SECTORS:", CYAN);
        for (int i = 0; i < 8; i += 4) {
            l_init(&l); for (int k = 0; k < 4; k++) { l_hex(&l, st5_hi_crc[i + k], 8); l_chr(&l, ' '); } row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "ZERO "); l_dec(&l, st5_hi_zero, 1); l_str(&l, " FF "); l_dec(&l, st5_hi_ff, 1);
        l_str(&l, " OF 1024  S0 "); hexbytes(&l, st5_hi_head, 8); row(&l, WHITE);
    } else if (page == 4) {
        draw_bench("INT", bn[0]);
    } else if (page == 5) {
        if (!sd_present) { row_s("NO MICROSD CARD AT BOOT", GREY); return; }
        draw_bench("SD", bn[1]);
    } else {
        if (crc_err) { row_s("CRCS: NOT READ", RED); return; }
        row_s("CRC32 (ZLIB) OF PHYSICAL SECTOR RANGES:", CYAN);
        l_init(&l); l_str(&l, "FW2 0x11000 +0xE000: "); l_hex(&l, crc_fw2, 8); row(&l, WHITE);
        l_init(&l); l_str(&l, "  TIME "); l_dec(&l, crc_fw2_us / 1000u, 1); l_str(&l, " MS  ");
        if (crc_fw2_us) l_dec(&l, (uint32_t)((uint64_t)SLOT_SECT * 512u * 1000u / 1024u / (crc_fw2_us / 1000u + 1u)), 1);
        l_str(&l, " KB/S"); row(&l, WHITE);
        l_init(&l); l_str(&l, "FW1 0x2000 +0x800:   "); l_hex(&l, crc_fw1img, 8); row(&l, WHITE);
        row_s("HOST: CRC32 OF THE OFFICIAL FW2 BYTES AND OF", GREY);
        row_s("THE FIRST 1 MIB OF M6A.IMG MUST MATCH.", GREY);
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
    uint32_t shown_log = 0xFFFFFFFFu;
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
        if (page != shown_page || all_done != shown_done || (page == 0 && log_head != shown_log && t - last > 300u)) {
            draw_page();
            shown_page = page;
            shown_done = all_done;
            shown_log = log_head;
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
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);          /* GPIO0_11 card detect: GPIO */
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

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
