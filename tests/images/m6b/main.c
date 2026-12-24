/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M6b: storage read-only, part 2 (specs test_images.md § T4; storage.md § Partition and flash map, § Interfaces).
 *  - internal flash: partition map from IDB copy 0 (brick rule 5 validation) and the write guard's answers for a
 *    set of ranges (shown, never used: there is no write path);
 *  - the internal user volume (part 2: MBR, then FAT32) and the microSD volume (MBR partition 1, FAT32 or exFAT):
 *    mounted, root directories listed, the largest root file (<= 64 MiB) read through its cluster runs with DMA,
 *    CRC32 shown for the host to compare;
 *  - DMA vs PIO: 2 MiB reads from the FW2 slot of the internal flash and from the card.
 * Pages (Left / Right): 1 summary + log, 2 partition map + guard, 3 internal root, 4 microSD root, 5 files + speed.
 * Nothing is written. Leave with the 8 s wheel hold, cable in.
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
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"

#define MS K_TICKS_PER_MS
#define TICKS_PER_US 24u
#define BIT_INPUT 1u
#define DMA_CH 1u

#define PERSIST_MAGIC 0x4D364231u                /* "M6B1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M6B_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

#define BUF_SECT 256u
static uint8_t *const buf = (uint8_t *)CFG_BUF_M6B_SECTORS_BASE;
_Static_assert(CFG_BUF_M6B_SECTORS_SIZE >= BUF_SECT * 512u, "sector buffer");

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

/* ---- lines / log ---------------------------------------------------------------------- */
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
static void l_err(struct line *l, int e) { l_str(l, e ? "ERR " : "OK"); if (e) { l_str(l, e < 0 ? "-" : ""); l_dec(l, (uint32_t)(e < 0 ? -e : e), 1); } }
static void l_size(struct line *l, uint64_t b)   /* bytes -> 4 digits + unit */
{
    if (b < 10000u) { l_dec(l, (uint32_t)b, 4); l_str(l, "B"); }
    else if (b < 10000u * 1024u) { l_dec(l, (uint32_t)(b / 1024u), 4); l_str(l, "K"); }
    else { l_dec(l, (uint32_t)(b / (1024u * 1024u)), 4); l_str(l, "M"); }
}

#define LOG_N 14u
static char logbuf[LOG_N][LINE_CH + 1];
static uint32_t log_head;
static void log_line(struct line *l) { uint32_t i = log_head % LOG_N; for (int k = 0; k <= l->n; k++) logbuf[i][k] = l->s[k]; log_head++; }
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static uint32_t us_since(k_time_t t0) { return (uint32_t)((port_now() - t0) / TICKS_PER_US); }

/* ---- block devices for the file system ------------------------------------------------- */
static struct sd_card card[2];                   /* [0] internal, [1] microSD */

static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct sd_card *c = (struct sd_card *)ctx;
    uint8_t *p = (uint8_t *)dst;
    while (n) {
        uint32_t k = n > BUF_SECT ? BUF_SECT : n;
        if (sd_read(c, lba, k, p))
            return -1;
        lba += k;
        n -= k;
        p += k * 512u;
    }
    return 0;
}

/* ---- results ----------------------------------------------------------------------------- */
struct listing {
    int err;                                     /* 1 = not run */
    uint8_t type;
    uint32_t start, sectors, spc, clusters;
    char label[12];
    uint32_t n;                                  /* entries shown */
    uint32_t total;                              /* entries in the root */
    char name[13][40];
    uint8_t dir[13];
    uint64_t size[13];
    /* the largest root file */
    char big[64];
    uint64_t big_size;
    uint32_t big_runs, big_crc, big_us;
    int big_err;
};
static struct listing ls[2] = { { .err = 1, .big_err = 1 }, { .err = 1, .big_err = 1 } };
static struct part_int0 pmap;
static int pmap_err = 1;
static struct part_sd0 user_mbr, sd_mbr;
static int ident_err[2] = { 1, 1 };
static int sd_present;
static uint32_t pio_kbs[2], dma_kbs[2];
static int dma_err[2] = { 1, 1 };
static volatile int all_done;

static const struct { uint32_t lba, n; uint8_t upd; } guard_q[] = {
    { 0, 1, 1 }, { 64, 1, 1 }, { 0x1FF0, 0x20, 1 }, { 0x2000, 16, 0 }, { 0x2000, 16, 1 },
    { 0x11000, 1, 0 }, { 0x20000, 16, 0 }, { 0x84000, 8, 0 },
};

/* ---- steps ---------------------------------------------------------------------------------- */
static void identify(unsigned i, unsigned host)
{
    struct sd_card *c = &card[i];
    int e = sd_identify(c, host);
    ident_err[i] = e;
    if (!e && c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        if (sd_set_high_speed(c) == 0)
            sd_set_clock(c, 50000000u);
    }
    struct line l;
    l_init(&l);
    l_str(&l, i ? "SD IDENT " : "INT IDENT ");
    l_err(&l, e);
    if (!e) { l_str(&l, " "); l_dec(&l, c->width, 1); l_str(&l, "-BIT "); l_dec(&l, c->clk_hz / 1000000u, 1); l_str(&l, " MHZ"); }
    log_line(&l);
}

/* speed: 16 x 256 sectors from lba0, PIO then DMA */
static void speed(unsigned i, uint32_t lba0)
{
    struct sd_card *c = &card[i];
    for (int mode = 0; mode < 2; mode++) {
        c->dma = (uint8_t)mode;
        uint32_t us = 0;
        int e = 0;
        for (uint32_t k = 0; k < 16u && !e; k++) {
            k_time_t t0 = port_now();
            e = sd_read(c, lba0 + k * BUF_SECT, BUF_SECT, buf);
            us += us_since(t0);
            k_sleep(10u * MS);
        }
        uint32_t kbs = e || !us ? 0u : (uint32_t)((uint64_t)16u * BUF_SECT * 512u * 1000000u / 1024u / us);
        if (mode) { dma_kbs[i] = kbs; dma_err[i] = e; } else { pio_kbs[i] = kbs; }
    }
    c->dma = dma_err[i] ? 0u : 1u;               /* the file system reads below use DMA if it worked */
    if (dma_err[i])
        log_msg(i ? "SD DMA FAILED: PIO FROM HERE" : "INT DMA FAILED: PIO FROM HERE");
}

static struct fs_vol vol[2];
static struct fs_extent runs[256];

static void list_and_read(unsigned i, uint32_t start, uint32_t sectors)
{
    struct listing *L = &ls[i];
    struct fs_vol *v = &vol[i];
    L->err = fs_mount(v, dev_read, &card[i], start, sectors);
    struct line l;
    l_init(&l);
    l_str(&l, i ? "SD MOUNT " : "INT MOUNT ");
    l_err(&l, L->err);
    if (!L->err) l_str(&l, v->type == FS_EXFAT ? " EXFAT" : " FAT32");
    log_line(&l);
    if (L->err)
        return;
    L->type = v->type;
    L->start = start;
    L->sectors = sectors;
    L->spc = v->spc;
    L->clusters = v->clusters;
    for (int k = 0; k < 12; k++) L->label[k] = v->label[k];
    static struct fs_dir d;                     /* (static, as the entries: 4 KiB each with the 8-sector directory
                                                   window, more than the test task's stack holds) */
    static struct fs_entry e, big, firstdir;
    big.size = 0;
    firstdir.cluster = 0;
    char prefix[48] = { 0 };
    if ((L->err = fs_opendir(v, &d, 0)))
        return;
    int r;
    while ((r = fs_readdir(&d, &e)) == 1) {
        if (L->n < 13u) {
            int k = 0;
            for (; e.name[k] && k < 39; k++) L->name[L->n][k] = e.name[k];
            L->name[L->n][k] = 0;
            L->dir[L->n] = (e.attr & FS_ATTR_DIR) ? 1u : 0u;
            L->size[L->n] = e.size;
            L->n++;
        }
        L->total++;
        if (!(e.attr & FS_ATTR_DIR) && e.size > big.size && e.size <= 64u * 1024u * 1024u)
            big = e;
        if ((e.attr & FS_ATTR_DIR) && !firstdir.cluster)
            firstdir = e;
        if ((L->total & 15u) == 0u)
            k_sleep(10u * MS);
    }
    if (r < 0) { L->err = r; return; }
    if (!big.size && firstdir.cluster) {         /* only folders in the root: look one level down */
        static struct fs_dir d2;
        if (fs_opendir(v, &d2, &firstdir) == 0) {
            while (fs_readdir(&d2, &e) == 1)
                if (!(e.attr & FS_ATTR_DIR) && e.size > big.size && e.size <= 64u * 1024u * 1024u)
                    big = e;
            int k = 0;
            for (; k < 40 && firstdir.name[k]; k++) prefix[k] = firstdir.name[k];
            prefix[k++] = '/';
            prefix[k] = 0;
        }
    }
    if (!big.size) { L->big_err = 2; return; }
    {
        int k = 0, j = 0;
        for (; prefix[j] && k < 63; j++) L->big[k++] = prefix[j];
        for (j = 0; big.name[j] && k < 63; j++) L->big[k++] = big.name[j];
        L->big[k] = 0;
    }
    L->big_size = big.size;
    uint32_t n, total;
    int er = fs_extents(v, &big, runs, 256, &n, &total);
    L->big_runs = total;
    if (er) { L->big_err = er; return; }
    uint32_t crc = 0, us = 0;
    uint64_t left = big.size;
    for (uint32_t x = 0; x < n && left; x++) {
        uint32_t lba = runs[x].lba, s = runs[x].sectors;
        while (s && left) {
            uint32_t k = s > BUF_SECT ? BUF_SECT : s;
            k_time_t t0 = port_now();
            if (sd_read(&card[i], lba, k, buf)) { L->big_err = FS_EIO; return; }
            us += us_since(t0);
            uint64_t take = (uint64_t)k * 512u < left ? (uint64_t)k * 512u : left;
            crc = crc_upd(crc, buf, (uint32_t)take);
            left -= take;
            lba += k;
            s -= k;
            k_sleep(10u * MS);
        }
    }
    L->big_crc = crc;
    L->big_us = us;
    L->big_err = 0;
    log_msg(i ? "SD FILE CRC DONE" : "INT FILE CRC DONE");
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    crc_init();
    rk_dmac1_init();
    mshc_use_dma((int)DMA_CH);

    /* internal flash */
    phase(0x10);
    identify(0, MSHC_EMMC);
    if (!ident_err[0]) {
        phase(0x11);
        uint32_t idb[256];
        if (sd_read(&card[0], 64, 2, idb) == 0) {
            pmap_err = !part_map_int0(&pmap, (const uint8_t *)idb, (const uint8_t *)idb + 512, card[0].sectors);
            struct line l; l_init(&l); l_str(&l, "INT MAP "); l_str(&l, pmap.why); log_line(&l);
        }
        phase(0x12);
        speed(0, 0x11000u);
        log_msg("INT PIO / DMA SPEED DONE");
        if (!pmap_err) {
            phase(0x13);
            uint32_t s0[128];
            if (sd_read(&card[0], pmap.user, 1, s0) == 0 &&
                part_map_sd0(&user_mbr, (const uint8_t *)s0, pmap.user_end - pmap.user))
                list_and_read(0, pmap.user + user_mbr.start, user_mbr.sectors);
            else
                log_msg("INT USER VOLUME: NO MBR / VOLUME");
        }
    }

    /* microSD */
    sd_present = gpio_read(BOARD_PIN_CARD_DETECT) == 0;
    if (sd_present) {
        phase(0x20);
        identify(1, MSHC_SDMMC);
        if (!ident_err[1]) {
            phase(0x21);
            speed(1, 0x10000u);
            log_msg("SD PIO / DMA SPEED DONE");
            phase(0x22);
            uint32_t s0[128];
            if (sd_read(&card[1], 0, 1, s0) == 0 && part_map_sd0(&sd_mbr, (const uint8_t *)s0, card[1].sectors))
                list_and_read(1, sd_mbr.start, sd_mbr.sectors);
            else
                log_msg("SD: NO MBR / VOLUME");
        }
    } else {
        log_msg("MICROSD: NO CARD");
    }
    phase(0x30);
    if (card[0].present) sd_go_idle(&card[0]);
    if (card[1].present) sd_go_idle(&card[1]);
    phase(0x31);
    log_msg("DONE: CARDS IDLE. LEAVE: HOLD WHEEL ~8 S");
    all_done = 1;
    for (;;)
        k_sleep(1000u * MS);
}

/* ---- drawing ------------------------------------------------------------------------------------ */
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

#define NPAGES 5
static int page;

static void draw_listing(const char *who, struct listing *L, int ierr)
{
    struct line l;
    if (ierr) { l_init(&l); l_str(&l, who); l_str(&l, ": NOT IDENTIFIED"); row(&l, RED); return; }
    if (L->err) { l_init(&l); l_str(&l, who); l_str(&l, ": NOT MOUNTED "); l_err(&l, L->err == 1 ? 0 : L->err); row(&l, RED); return; }
    l_init(&l); l_str(&l, who); l_str(&l, L->type == FS_EXFAT ? " EXFAT" : " FAT32"); l_str(&l, " AT ");
    l_dec(&l, L->start, 1); l_str(&l, " "); l_dec(&l, L->sectors / 2048u, 1); l_str(&l, " MIB");
    row(&l, CYAN);
    l_init(&l); l_str(&l, "CLUSTER "); l_dec(&l, L->spc * 512u, 1); l_str(&l, " B  X "); l_dec(&l, L->clusters, 1);
    if (L->type == FS_FAT32) { l_str(&l, " "); l_str(&l, L->label); }
    row(&l, WHITE);
    l_init(&l); l_str(&l, "ROOT: "); l_dec(&l, L->total, 1); l_str(&l, " ENTRIES"); row(&l, WHITE);
    for (uint32_t k = 0; k < L->n; k++) {
        l_init(&l);
        if (L->dir[k]) l_str(&l, "  <DIR> "); else { l_size(&l, L->size[k]); l_str(&l, "  "); }
        l_str(&l, L->name[k]);
        row(&l, L->dir[k] ? YELLOW : WHITE);
    }
}

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M6B STORAGE  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/5");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, all_done ? "  DONE" : "  RUNNING"); l_str(&l, " REFUSED ");
    l_dec(&l, mshc_refused(), 1); row(&l, all_done ? GREEN : YELLOW);
    if (page == 0) {
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else if (page == 1) {
        if (pmap_err) { l_init(&l); l_str(&l, "INT MAP INVALID: "); l_str(&l, pmap.why ? pmap.why : "-"); row(&l, RED); }
        else {
            row_s("INT MAP (PHYSICAL SECTORS), IDB ZONE 60 MIB:", CYAN);
            l_init(&l); l_str(&l, "FW1 "); l_hex(&l, pmap.fw1, 6); l_str(&l, " FW2 "); l_hex(&l, pmap.fw2, 6);
            l_str(&l, " SYS END "); l_hex(&l, pmap.sys_end, 6); row(&l, WHITE);
            l_init(&l); l_str(&l, "CFG "); l_hex(&l, pmap.cfg, 6); l_str(&l, "-"); l_hex(&l, pmap.cfg_end, 6); row(&l, WHITE);
            l_init(&l); l_str(&l, "USER "); l_hex(&l, pmap.user, 6); l_str(&l, "-"); l_hex(&l, pmap.user_end, 6);
            l_str(&l, " MBR P1 +"); l_dec(&l, user_mbr.start, 1); l_str(&l, " T "); l_hex(&l, user_mbr.type, 2); row(&l, WHITE);
        }
        row_s("WRITE GUARD (ANSWERS ONLY; NO WRITE PATH):", CYAN);
        for (unsigned k = 0; k < sizeof guard_q / sizeof guard_q[0]; k++) {
            l_init(&l); l_hex(&l, guard_q[k].lba, 6); l_str(&l, " +"); l_dec(&l, guard_q[k].n, 2);
            l_str(&l, guard_q[k].upd ? " UPDATE " : " NORMAL ");
            int a = part_write_allowed(&pmap, guard_q[k].lba, guard_q[k].n, guard_q[k].upd);
            l_str(&l, a ? "ALLOW" : "DENY");
            row(&l, a ? WHITE : GREY);
        }
        if (sd_present && !ident_err[1]) {
            l_init(&l); l_str(&l, "SD MBR P1 T "); l_hex(&l, sd_mbr.type, 2); l_str(&l, " AT "); l_dec(&l, sd_mbr.start, 1);
            row(&l, WHITE);
        }
    } else if (page == 2) {
        draw_listing("INT USER", &ls[0], ident_err[0]);
    } else if (page == 3) {
        if (!sd_present) { row_s("NO MICROSD CARD AT BOOT", GREY); return; }
        draw_listing("SD", &ls[1], ident_err[1]);
    } else {
        row_s("2 MIB READS (16 X 256 SECTORS), KB/S:", CYAN);
        for (int i = 0; i < 2; i++) {
            if (ident_err[i]) continue;
            l_init(&l); l_str(&l, i ? "SD  " : "INT "); l_str(&l, "PIO "); l_dec(&l, pio_kbs[i], 5);
            l_str(&l, "  DMA "); if (dma_err[i]) l_str(&l, "ERROR"); else l_dec(&l, dma_kbs[i], 5);
            row(&l, WHITE);
        }
        for (int i = 0; i < 2; i++) {
            struct listing *L = &ls[i];
            if (L->err) continue;
            l_init(&l); l_str(&l, i ? "SD LARGEST FILE (ROOT OR 1ST FOLDER):" : "INT LARGEST FILE (ROOT OR 1ST FOLDER):"); row(&l, CYAN);
            if (L->big_err == 2) { row_s("  (NO FILE)", GREY); continue; }
            l_init(&l); l_str(&l, "  "); l_str(&l, L->big); row(&l, WHITE);
            l_init(&l); l_str(&l, "  "); l_dec(&l, (uint32_t)L->big_size, 1); l_str(&l, " B  RUNS "); l_dec(&l, L->big_runs, 1);
            row(&l, WHITE);
            l_init(&l); l_str(&l, "  CRC32 ");
            if (L->big_err) l_err(&l, L->big_err); else {
                l_hex(&l, L->big_crc, 8); l_str(&l, "  ");
                if (L->big_us) l_dec(&l, (uint32_t)(L->big_size * 1000u / 1024u / (L->big_us / 1000u + 1u)), 1);
                l_str(&l, " KB/S");
            }
            row(&l, L->big_err ? RED : GREEN);
        }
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
    uint32_t shown_log = 0xFFFFFFFFu, last = 0;
    int shown_page = -1, shown_done = -1;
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
        if (page != shown_page || all_done != shown_done || (page == 0 && log_head != shown_log && t - last > 500u)) {
            draw_page();
            shown_page = page;
            shown_done = all_done;
            shown_log = log_head;
            last = t;
        }
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 12 };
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
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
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
