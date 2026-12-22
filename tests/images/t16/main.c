/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T16: cover art (services/image/jpeg.c, services/library tags pictures). Lists /COVERS on the microSD; for each
 * file finds the picture (a .JPG itself, or the embedded front cover of an .MP3 / .FLAC through the tag readers),
 * decodes it straight onto the panel in a 176 x 176 box (A: 96 x 96) and shows the picture's size, the DCT scale
 * used, the output size and the time: all of it, and the part spent reading the card. Left / Right: the file,
 * B: decode again. 200 MHz core clock, as the players. Reads the card only (read-only driver).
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
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"
#include "munix/tags.h"
#include "munix/jpeg.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define SD_DMA_CH 1u
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define DARK   RGB565(40, 40, 40)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_up(struct line *l, const char *s, int max)
{
    for (int i = 0; s[i] && i < max && l->n < LINE_CH; i++) {
        char c = s[i];
        l->s[l->n++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}

/* ---- the card -------------------------------------------------------------------------------------------- */
#define CACHE_SECT 8u                           /* card reads of 4 KiB (one command costs ~0.7 ms, storage.md) */
static uint8_t *const cache = (uint8_t *)CFG_BUF_T16_SECTORS_BASE;
_Static_assert(CFG_BUF_T16_SECTORS_SIZE >= CACHE_SECT * 512u, "sector cache");
static uint8_t *const work = (uint8_t *)CFG_BUF_T16_WORK_BASE;
static struct sd_card card;
static struct fs_vol vol;
static struct fs_dir dir;
static struct fs_entry ent;
static int sd_err = 1, mount_err = 1;

static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct sd_card *c = (struct sd_card *)ctx;
    uint8_t *p = (uint8_t *)dst;
    while (n) {
        uint32_t k = n > CACHE_SECT ? CACHE_SECT : n;
        if (sd_read(c, lba, k, p))
            return -1;
        lba += k;
        n -= k;
        p += k * 512u;
    }
    return 0;
}

#define MAXF 32
#define NAMEC 40
struct file { char name[NAMEC]; uint32_t cluster; uint32_t size; uint8_t contiguous, kind; };
enum { K_JPG = 1, K_MP3, K_FLAC };
static struct file files[MAXF];
static int nfiles;

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int ends(const char *n, const char *ext)
{
    int a = 0, b = 0;
    while (n[a]) a++;
    while (ext[b]) b++;
    if (a < b) return 0;
    for (int i = 0; i < b; i++)
        if (up(n[a - b + i]) != ext[i]) return 0;
    return 1;
}
static int name_cmp(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) - up(*b);
}

static void scan(void)
{
    struct fs_entry root = { .cluster = 0 }, sub;
    int have = 0;
    nfiles = 0;
    if (fs_opendir(&vol, &dir, &root) == 0)
        while (fs_readdir(&dir, &ent) > 0)
            if ((ent.attr & FS_ATTR_DIR) && name_cmp(ent.name, "COVERS") == 0) { sub = ent; have = 1; break; }
    if (!have || fs_opendir(&vol, &dir, &sub))
        return;
    while (nfiles < MAXF && fs_readdir(&dir, &ent) > 0) {
        if (ent.attr & FS_ATTR_DIR || !ent.size || ent.size > 0xFFFFFFF0u)
            continue;
        uint8_t k = ends(ent.name, ".JPG") || ends(ent.name, ".JPEG") ? K_JPG : ends(ent.name, ".MP3") ? K_MP3 :
                    ends(ent.name, ".FLAC") ? K_FLAC : 0;
        if (!k)
            continue;
        int i = nfiles;
        while (i > 0 && name_cmp(files[i - 1].name, ent.name) > 0) { files[i] = files[i - 1]; i--; }
        struct file *f = &files[i];
        int j = 0;
        for (; ent.name[j] && j < NAMEC - 1; j++) f->name[j] = ent.name[j];
        f->name[j] = 0;
        f->cluster = ent.cluster;
        f->size = (uint32_t)ent.size;
        f->contiguous = ent.contiguous;
        f->kind = k;
        nfiles++;
    }
}

/* ---- reading a file by offset, through an 8-sector cache over its cluster runs -------------------------- */
#define MAXRUNS 64u
static struct fs_extent runs[MAXRUNS];
static uint32_t nruns, fsize, cache_sec = 0xFFFFFFFFu;
static uint32_t read_us, reads;

static int file_open(const struct file *f)
{
    struct fs_entry e = { .cluster = f->cluster, .size = f->size, .contiguous = f->contiguous };
    uint32_t total = 0;
    cache_sec = 0xFFFFFFFFu;
    fsize = f->size;
    return fs_extents(&vol, &e, runs, MAXRUNS, &nruns, &total);
}

/* bytes at off, up to n (fewer at the end); -1 on a card error */
static int file_read(uint32_t off, uint8_t *dst, uint32_t n)
{
    uint32_t done = 0;
    if (off >= fsize) return 0;
    if (n > fsize - off) n = fsize - off;
    while (done < n) {
        uint32_t sec = (off + done) / 512u, grp = sec - sec % CACHE_SECT;
        if (grp != cache_sec) {
            /* the group's sectors through the runs (a group may span two runs) */
            k_time_t t0 = port_now();
            for (uint32_t k = 0; k < CACHE_SECT; k++) {
                uint32_t s = grp + k, lba = 0, left = 0;
                for (uint32_t i = 0; i < nruns; i++) {
                    if (s < runs[i].sectors) { lba = runs[i].lba + s; left = runs[i].sectors - s; break; }
                    s -= runs[i].sectors;
                }
                if (!left) break;               /* past the file */
                uint32_t m = CACHE_SECT - k < left ? CACHE_SECT - k : left;
                if (sd_read(&card, lba, m, cache + k * 512u)) { cache_sec = 0xFFFFFFFFu; return -1; }
                reads++;
                k += m - 1u;
            }
            read_us += (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
            cache_sec = grp;
        }
        uint32_t o = (off + done) - grp * 512u, k = CACHE_SECT * 512u - o;
        if (k > n - done) k = n - done;
        for (uint32_t i = 0; i < k; i++) dst[done + i] = cache[o + i];
        done += k;
    }
    return (int)done;
}

static int tag_rd(void *ctx, uint32_t off, void *dst, uint32_t n) { (void)ctx; return file_read(off, (uint8_t *)dst, n); }

static uint32_t pic_pos, pic_end;
static uint32_t jpeg_rd(void *ctx, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    if (n > pic_end - pic_pos) n = pic_end - pic_pos;
    int r = file_read(pic_pos, dst, n);
    if (r <= 0) return 0;
    pic_pos += (uint32_t)r;
    return (uint32_t)r;
}

/* ---- decoding onto the panel ---------------------------------------------------------------------------- */
static struct jpeg_dec jd;
static int box_x, box_y, out_h;
static int draw_row(void *ctx, uint32_t y, const uint16_t *px, uint32_t w)
{
    (void)ctx;
    if (!y)                                     /* rows arrive in order: one window for the whole picture */
        panel_window(box_x, box_y, box_x + (int)w - 1, box_y + out_h - 1);
    for (uint32_t i = 0; i < w; i++) panel_put(px[i]);
    return 0;
}

static int cur, big = 1;
static struct result {
    int rc;
    struct jpeg_info info;
    uint32_t ms_all, ms_read, reads, bytes, work;
    const char *where;
} res;

static void show(void)
{
    struct line l;
    int box = big ? 176 : 96;
    row_y = 4;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    l_init(&l); l_str(&l, "T16 COVER ART  "); l_dec(&l, (uint32_t)(nfiles ? cur + 1 : 0), 1); l_str(&l, "/");
    l_dec(&l, (uint32_t)nfiles, 1); l_str(&l, "  L/R FILE A BOX B AGAIN"); row(&l, YELLOW);
    if (sd_err || mount_err || !nfiles) {
        l_init(&l); l_str(&l, sd_err ? "NO MICROSD" : mount_err ? "NO VOLUME" : "NO /COVERS FILES (JPG MP3 FLAC)");
        row(&l, RED);
        return;
    }
    const struct file *f = &files[cur];
    l_init(&l); l_up(&l, f->name, 40); row(&l, CYAN);
    res = (struct result){ .rc = 99, .where = "-" };
    read_us = reads = 0;
    box_x = (PANEL_W - box) / 2;
    box_y = 56 + (176 - box) / 2;
    panel_fill(box_x - 1, box_y - 1, box_x + box, box_y + box, DARK);
    k_time_t t0 = port_now();
    int e = file_open(f);
    uint32_t off = 0, len = f->size;
    if (e) {
        res.rc = 100 + (e < 0 ? -e : e);
        res.where = "CLUSTERS";
    } else if (f->kind != K_JPG) {
        struct tags t;
        tags_read(tag_rd, 0, f->size, &t);
        if (!t.pic_kind) { res.rc = 98; res.where = "NO PICTURE"; }
        else if (t.pic_kind != TAGS_PIC_JPEG) { res.rc = 97; res.where = t.pic_kind == TAGS_PIC_PNG ? "PNG (NOT YET)" : "NOT JPEG"; }
        else { off = t.pic_off; len = t.pic_len; res.where = t.pic_type == 3 ? "EMBEDDED, FRONT" : "EMBEDDED"; }
    } else {
        res.where = "FILE";
    }
    if (res.rc == 99) {
        pic_pos = off;
        pic_end = off + len;
        res.rc = jpeg_info(&jd, jpeg_rd, 0, (uint16_t)box, (uint16_t)box, &res.info);
        res.work = res.rc ? 0 : jpeg_work_size(&jd, &res.info);
        if (!res.rc) {
            pic_pos = off;
            out_h = res.info.out_h;
            res.rc = jpeg_decode(&jd, jpeg_rd, 0, (uint16_t)box, (uint16_t)box, work, CFG_BUF_T16_WORK_SIZE, draw_row,
                                 0, &res.info);
        }
        res.bytes = len;
    }
    res.ms_all = (uint32_t)((port_now() - t0) / MS);
    res.ms_read = read_us / 1000u;
    res.reads = reads;
    l_init(&l); l_str(&l, res.where); l_str(&l, " "); l_dec(&l, res.bytes / 1024u, 1); l_str(&l, " KB  ");
    l_dec(&l, res.info.width, 1); l_str(&l, "X"); l_dec(&l, res.info.height, 1); l_str(&l, " /"); l_dec(&l, res.info.scale, 1);
    l_str(&l, " -> "); l_dec(&l, res.info.out_w, 1); l_str(&l, "X"); l_dec(&l, res.info.out_h, 1);
    row(&l, WHITE);
    l_init(&l);
    if (res.rc == 0) l_str(&l, "OK ");
    else if (res.rc == JPEG_EUNSUPPORTED) l_str(&l, res.info.progressive ? "PROGRESSIVE: NOT YET " : "UNSUPPORTED ");
    else if (res.rc == JPEG_ENOMEM) l_str(&l, "WORK BUFFER TOO SMALL ");
    else if (res.rc < 0) { l_str(&l, "ERROR "); l_dec(&l, (uint32_t)-res.rc, 1); l_str(&l, " "); }
    else if (res.rc >= 97) l_str(&l, "- ");
    l_dec(&l, res.ms_all, 1); l_str(&l, " MS (CARD "); l_dec(&l, res.ms_read, 1); l_str(&l, " MS, ");
    l_dec(&l, res.reads, 1); l_str(&l, " READS) WORK "); l_dec(&l, res.work / 1024u, 1); l_str(&l, "K");
    row(&l, res.rc == 0 ? GREEN : res.rc >= 97 ? GREY : RED);
}

static struct k_task t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(4, 16, 4);                    /* the 200 MHz bus timing (M4D) */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    if (gpio_read(BOARD_PIN_CARD_DETECT) == 0) {
        sd_err = sd_identify(&card, MSHC_SDMMC);
        if (!sd_err && card.is_sd && sd_set_width4(&card) == 0) {
            sd_set_clock(&card, 25000000u);
            if (sd_set_high_speed(&card) == 0)
                sd_set_clock(&card, 50000000u);
        }
        card.dma = 1;
    }
    if (!sd_err) {
        static uint32_t s0[128];
        static struct part_sd0 m;
        if (sd_read(&card, 0, 1, s0) == 0 && part_map_sd0(&m, (const uint8_t *)s0, card.sectors))
            mount_err = fs_mount(&vol, dev_read, &card, m.start, m.sectors);
        if (!mount_err)
            scan();
    }
    show();
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 1000u * MS, &got);
        struct input_event e;
        int redo = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_RIGHT && nfiles) { cur = (cur + 1) % nfiles; redo = 1; }
            if (e.key == KEY_LEFT && nfiles) { cur = (cur + nfiles - 1) % nfiles; redo = 1; }
            if (e.key == KEY_A) { big = !big; redo = 1; }
            if (e.key == KEY_B) redo = 1;
        }
        if (redo)
            show();
    }
}

static uint32_t s_ui[1536] __attribute__((aligned(8)));
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1536, 10 };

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
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);      /* card detect (GPIO0_11), as M6b */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);   /* wheel A, PLAYON, wheel B: GPIO, pulls off */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);                 /* 200 MHz, as the players; on a failed lock: the crystal */
    k_init();
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(rk_clk_sys_hz(), 24, &tm, &t_ui, BIT_INPUT);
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
