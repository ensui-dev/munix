/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T25: files written on a microSD card (services/storage/fsw.c; decision D-017). For a SPARE card.
 * Nothing is written unless the card's top folder holds a folder MUNIXT25, made on a computer: a card with music does
 * not have one. The write guard allows the card's volume without its boot sector; the internal flash has no guard, so
 * nothing can be written there.
 *
 * Keys:
 *   A     the plan: a file of 2 MiB created, written, read back; written over, read back; deleted; a folder created
 *   UP    power-cut loop: create, write 8 sectors, delete, over and over until a key; cut the power during it, then
 *         start again (what is left of the file is reported and deleted) and check the card on a computer
 *   DOWN  one file of 8 MiB (as large as the library's index) is created and left there, for the computer to look at
 *   B     100,000 writes into that file, as the index has them, and how many paused; any key ends it
 *
 * The volume is mounted as in the player: a block server's task owns it, and a second task lists the card's top folder
 * all the time, also during the writes. What it finds there must never change.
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
#include "munix/rk_dmac.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"
#include "munix/fswcheck.h"
#include "writespeed.h"
#include "writerow.h"
#include "munix/blk.h"

#if !MSHC_WRITES
#error "T25 needs the mshc option writes"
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
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }

#define FILE_SECT 4096u                          /* 2 MiB */
#define KEEP_SECT 16384u                         /* 8 MiB */
#define PLAN "PLAN.BIN"
#define LOOP "LOOP.BIN"
#define KEEP "KEEP.BIN"

static struct sd_card card;
static struct part_sd0 pmap;
static struct fs_vol vol;
static struct fs_dir dirp;
static struct fs_entry ent, home;                /* home: MUNIXT25 */
static struct fsw w;
static struct blk_srv blk;
static uint32_t sec[128 * 8], back[128 * 8];
#define WIDE MSHC_WRITE_MAX                      /* as large as a write can be */
#define wide ((uint32_t *)CFG_BUF_T25_WIDE_BASE)
_Static_assert(CFG_BUF_T25_WIDE_SIZE >= 512u * WIDE && WIDE >= 17u && KEEP_SECT % WIDE == 0, "wide");
#define win back

enum { S_START, S_READY, S_PLAN, S_LOOP, S_KEEP, S_ROW, S_STOP };
static volatile int phase;
static const char *volatile why = "";            /* S_STOP: what is missing */
static volatile int rc[8];                       /* the plan's steps, 99 = not run */
static volatile uint32_t t_create, t_mkdir, t_delete, t_write, t_max, bad_sectors, loop_n, left_over;
static volatile uint32_t t_seq, m_seq, t_far, m_far;   /* 1,024 single sectors, in a row and scattered: ms, the slowest in us */
static volatile uint32_t m_after, late_w, late_r;   /* the slowest read right after one of them, us; how many of each took over 20 ms */
static volatile int loop_rc, keep_rc = 99;
static volatile uint32_t key_cmd;
static volatile uint32_t lists, lists_bad, top_sum; /* the second task: listings, those that differ from the first */
static volatile int list_rc;

static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct part_sd0 *m = (const struct part_sd0 *)ctx;
    return m->valid && n && lba > m->start && lba - m->start < m->sectors && n <= m->sectors - (lba - m->start);
}
/* in the server's task */
static int io_read(void *ctx, uint32_t lba, uint32_t n, void *buf) { return sd_read((struct sd_card *)ctx, lba, n, buf); }
static int io_write(void *ctx, uint32_t lba, uint32_t n, const void *buf) { return sd_write((struct sd_card *)ctx, lba, n, buf); }
/* in everybody else's */
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *buf) { (void)ctx; return blk_read(&blk, lba, n, buf); }
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share share = { vol_step, &blk, io_read, &card };
static uint32_t us_since(k_time_t t0) { return (uint32_t)((port_now() - t0) / K_TICKS_PER_US); }
static uint32_t pattern(uint32_t s, uint32_t i, uint32_t round) { return (s << 7 | i) * 2654435761u ^ round; }

static int check(const struct fsw_file *f, uint32_t round);
/* the whole file written, then read back */
static int fill(const struct fsw_file *f, uint32_t round)
{
    k_time_t all = port_now();
    for (uint32_t s = 0; s < f->sectors; s += 8u) {
        for (uint32_t i = 0; i < 1024u; i++) sec[i] = pattern(s, i, round);
        k_time_t t0 = port_now();
        int e = fsw_over(&w, f, s, 8, sec);
        uint32_t us = us_since(t0);
        if (e) return e;
        if (us > t_max) t_max = us;
    }
    t_write = us_since(all);
    return check(f, round);
}
static int check(const struct fsw_file *f, uint32_t round)
{
    for (uint32_t s = 0; s < f->sectors; s += 8u) {
        int e = dev_read(0, f->lba + s, 8, back);
        if (e) return e;
        for (uint32_t i = 0; i < 1024u; i++)
            if (back[i] != pattern(s, i, round)) { bad_sectors++; i |= 127u; }
    }
    return 0;
}

/* SINGLES single sectors of the file written, step apart: what an index that is built a sector at a time costs. The
   contents are those fill(round) left, so its next reading still holds. After each, a sector elsewhere in the file is
   read, as the player's next read would be: a card may do its housekeeping then */
#define SINGLES 1024u
static int singles(const struct fsw_file *f, uint32_t step, uint32_t round, volatile uint32_t *ms, volatile uint32_t *slowest)
{
    uint32_t sum = 0, top = 0;
    for (uint32_t k = 0; k < SINGLES; k++) {
        uint32_t s = k * step % f->sectors;
        for (uint32_t i = 0; i < 128u; i++) sec[i] = pattern(s & ~7u, (s & 7u) << 7 | i, round);
        k_time_t t0 = port_now();
        int e = fsw_over(&w, f, s, 1, sec);
        uint32_t us = us_since(t0);
        if (e) return e;
        sum += us;
        if (us > top) top = us;
        if (us > 20000u) late_w++;
        t0 = port_now();
        e = blk_read(&blk, f->lba + (s + f->sectors / 2u) % f->sectors, 1, sec);
        us = us_since(t0);
        if (e) return e;
        if (us > m_after) m_after = us;
        if (us > 20000u) late_r++;
    }
    *ms = sum / 1000u;
    *slowest = top;
    return 0;
}

static void plan(void)
{
    static struct fsw_file f;
    for (int i = 0; i < 8; i++) rc[i] = 99;
    bad_sectors = t_max = 0;
    k_time_t t0 = port_now();
    rc[0] = fsw_create(&w, &home, PLAN, FILE_SECT, &f);
    t_create = us_since(t0);
    if (rc[0]) return;
    rc[1] = fill(&f, 1);
    rc[2] = fsw_find(&w, &home, PLAN, &f);
    if (!rc[2]) rc[3] = fill(&f, 2);
    m_after = late_w = late_r = 0;
    if (!rc[3]) rc[7] = singles(&f, 1, 2, &t_seq, &m_seq);
    if (!rc[7]) rc[7] = singles(&f, 1021, 2, &t_far, &m_far);
    if (!rc[7]) rc[7] = check(&f, 2);
    t0 = port_now();
    rc[4] = fsw_delete(&w, &home, PLAN);
    t_delete = us_since(t0);
    rc[5] = fsw_find(&w, &home, PLAN, &f) == FSW_ENOENT ? 0 : -1;
    t0 = port_now();
    int e = fsw_mkdir(&w, &home, "FOLDER", 0);
    t_mkdir = us_since(t0);
    rc[6] = e == FSW_EEXIST ? 0 : e;
}

static uint32_t s_blk[256] __attribute__((aligned(8)));
/* the volume opened for writing; one marked as not cleanly removed is looked at first (munix/fswcheck.h). home: the folder
   that is there already, or a cluster of 0. The files in it are ours too */
static struct fsw_check chk;
static volatile int marked;                      /* 1: marked, and found safe */
static volatile uint32_t ms_check, met;
static int open_volume(fsw_write_fn wr, const struct fs_entry *in, uint32_t *room, uint32_t n)
{
    static struct fs_dir d;
    static struct fs_entry x;
    int e = fsw_open(&w, &vol, wr, win, 8);
    if (e != FSW_EDIRTY) return e;
    k_time_t t0 = port_now();
    e = fsw_check_start(&chk, &w, &vol, room, n);
    if (!e && in->cluster) {
        e = fsw_check_own(&chk, in);
        int r = e ? e : fs_opendir(&vol, &d, in);
        while (!r && (r = fs_readdir(&d, &x)) > 0) r = x.attr & FS_ATTR_DIR ? 0 : fsw_check_own(&chk, &x);
        if (r < 0) e = r;
    }
    while (!e && (e = fsw_check_step(&chk, 4)) > 0) e = 0;
    ms_check = us_since(t0) / 1000u;
    met = chk.seen;
    marked = !e;
    return e;
}
static const char *start(void)
{
    if (sd_identify(&card, MSHC_SDMMC)) return "NO CARD";
    card.dma = 1;                                /* as the player reads its card */
    if (card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    if (sd_read(&card, 0, 1, sec) || !part_map_sd0(&pmap, (const uint8_t *)sec, card.sectors)) return "NO VOLUME";
    if (blk_srv_start(&blk, s_blk, 256, 12, io_read, &card)) return "NO MEMORY";
    if (fs_mount_shared(&vol, &share, dev_read, 0, pmap.start, pmap.sectors)) return "NOT FAT32 OR EXFAT";
    int r = fs_opendir(&vol, &dirp, 0), found = 0;
    while (!r && (r = fs_readdir(&dirp, &ent)) > 0) {
        r = 0;
        if ((ent.attr & FS_ATTR_DIR) && !__builtin_memcmp(ent.name, "MUNIXT25", 9)) { home = ent; found = 1; break; }
    }
    if (!found) return "NO FOLDER MUNIXT25 ON THIS CARD";
    r = open_volume(io_write, &home, wide, 17);
    if (r) return r == FSW_EDIRTY ? "MARKED, AND NOT SAFE: CHECK IT ON A PC" : "THIS VOLUME CAN'T BE WRITTEN";
    mshc_set_write_guard(MSHC_SDMMC, guard, &pmap);
    if (fsw_delete(&w, &home, LOOP) == 0) left_over++;
    if (fsw_delete(&w, &home, PLAN) == 0) left_over++;
    return 0;
}

/* KEEP.BIN: made in steps as the library's index is, written in pieces of WIDE sectors, read back; then reads and writes of
   several sizes are timed on it, which leave anything in it */
static volatile uint32_t us_keep, ms_wide, us_wide;
static struct wspeed speed[WSPEED_N] = WSPEED_ROWS;
static volatile uint8_t quiet;                   /* the second task lists nothing while the times are taken */
/* single sectors all over the volume's first 16 GB: mostly what has been on the card for long. KEEP.BIN was written a moment
   before, and a card may answer faster there */
#define OLD_SECT (16u << 21)
static struct wspeed speed_old = { .what = "R 1 IN 16 GB ", .n = 1, .count = 512, .step = 65521 };
static int old_io(int write, uint32_t s, uint32_t n) { return write ? -1 : dev_read(0, pmap.start + s, n, wide); }
static struct fsw_file kept;
static uint32_t now_us(void) { return (uint32_t)(port_now() / K_TICKS_PER_US); }
static int speed_io(int write, uint32_t s, uint32_t n) { return write ? fsw_over(&w, &kept, s, n, wide) : dev_read(0, kept.lba + s, n, wide); }
static int keep(void)
{
    static struct fsw_file f;
    k_time_t t0 = port_now();
    int e = fsw_create_steps(&w, &home, KEEP, KEEP_SECT, &f);
    us_keep = us_since(t0);
    if (e == FSW_EEXIST) {                       /* from an earlier run: used again */
        us_keep = 0;
        e = fsw_find(&w, &home, KEEP, &f);
        if (!e && f.sectors != KEEP_SECT) e = FSW_EEXIST;
    }
    if (e) return e;
    uint32_t all = 0, top = 0;
    for (uint32_t s = 0; s < f.sectors; s += WIDE) {
        for (uint32_t i = 0; i < 128u * WIDE; i++) wide[i] = pattern((s + i / 128u) & ~7u, ((s + i / 128u) & 7u) << 7 | (i & 127u), 3);
        t0 = port_now();
        e = fsw_over(&w, &f, s, WIDE, wide);
        uint32_t us = us_since(t0);
        if (e) return e;
        all += us;
        if (us > top) top = us;
    }
    ms_wide = all / 1000u;
    us_wide = top;
    if ((e = check(&f, 3)) != 0) return e;
    kept = f;
    quiet = 1;
    k_sleep(300u * MS);                          /* a listing under way ends */
    for (int i = 0; i < WSPEED_N && !e; i++) { wspeed_run(&speed[i], KEEP_SECT, speed_io, now_us); e = speed[i].rc; }
    if (!e) { wspeed_run(&speed_old, pmap.sectors < OLD_SECT ? pmap.sectors : OLD_SECT, old_io, now_us); e = speed_old.rc; }
    quiet = 0;
    return e;
}

/* the long row (writerow.h) */
static struct wrow row1, row8;
static struct wrow_top longest[WROW_TOP];
static volatile uint32_t row_s;
static volatile int row_rc = 99;
static int long_row(void)
{
    int e = fsw_find(&w, &home, KEEP, &kept);
    if (e || kept.sectors != KEEP_SECT) return e ? e : FSW_ENOENT;
    row1 = row8 = (struct wrow){ 0 };
    for (uint32_t i = 0; i < WROW_TOP; i++) longest[i] = (struct wrow_top){ 0 };
    quiet = 1;
    k_sleep(300u * MS);
    k_time_t all = port_now();
    for (uint32_t i = 0; i < WROW_WRITES && !e && !key_cmd; i++) {
        uint32_t n, s = wrow_place(i, KEEP_SECT, &n), t0 = now_us();
        e = fsw_over(&w, &kept, s, n, wide);
        if (e) break;
        wrow_add(n == 1u ? &row1 : &row8, longest, i, now_us() - t0);
        row_s = (uint32_t)((port_now() - all) / K_TICKS_PER_MS / 1000u);
        if (i % WROW_REST == WROW_REST - 1u) k_sleep(1000u * MS);
    }
    quiet = 0;
    return e;
}

static void test_entry(void *arg)
{
    (void)arg;
    static struct fsw_file f;
    for (int i = 0; i < 8; i++) rc[i] = 99;
    k_sleep(300u * MS);
    rk_dmac1_init();
    mshc_sleep_while_waiting(1);
    mshc_use_dma_for(MSHC_SDMMC, 2);
    const char *e = start();
    if (e) { why = e; phase = S_STOP; for (;;) k_sleep(1000u * MS); }
    phase = S_READY;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_CMD, 1000u * MS, &got);
        uint32_t c = key_cmd;
        key_cmd = 0;
        if (c == KEY_A) {
            phase = S_PLAN;
            plan();
        } else if (c == KEY_UP) {
            phase = S_LOOP;
            loop_n = 0;
            loop_rc = 0;
            while (!key_cmd && !loop_rc) {
                loop_rc = fsw_create(&w, &home, LOOP, 8, &f);
                if (!loop_rc) loop_rc = fsw_over(&w, &f, 0, 8, sec);
                if (!loop_rc) loop_rc = fsw_delete(&w, &home, LOOP);
                loop_n++;
                k_sleep(2u * MS);
            }
            key_cmd = 0;
        } else if (c == KEY_DOWN) {
            phase = S_KEEP;
            keep_rc = keep();
        } else if (c == KEY_B) {
            phase = S_ROW;
            row_rc = 99;
            row_rc = long_row();
            key_cmd = 0;
        }
        phase = S_READY;
    }
}

/* the top folder over and over: names, sizes and first clusters into one sum */
static void list_entry(void *arg)
{
    (void)arg;
    static struct fs_dir d;
    static struct fs_entry e;
    for (;;) {
        if (phase == S_START || phase == S_STOP || quiet) { k_sleep(50u * MS); continue; }
        uint32_t h = 2166136261u;
        int r = fs_opendir(&vol, &d, 0);
        while (!r && (r = fs_readdir(&d, &e)) > 0) {
            for (const char *c = e.name; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
            h = (h ^ (uint32_t)e.size ^ e.cluster) * 16777619u;
            r = 0;
        }
        if (r < 0) list_rc = r;
        else if (!lists) top_sum = h;
        else if (h != top_sum) lists_bad++;
        lists++;
        k_sleep(3u * MS);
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

static void l_rc(struct line *l, int r)
{
    if (r == 99) l_str(l, "-");
    else if (!r) l_str(l, "OK");
    else { l_str(l, "ERROR -"); l_dec(l, (uint32_t)-r, 0); }
}
static void step(const char *name, int i, const char *what, uint32_t us)
{
    struct line l;
    l_init(&l); l_str(&l, name); l_rc(&l, rc[i]);
    if (what && rc[i] == 0) { l_str(&l, what); l_dec(&l, us, 0); }
    row(&l, rc[i] == 99 ? GREY : rc[i] ? RED : GREEN);
}

static volatile int page;                        /* 1: the times by size, 2: the long row. LEFT, RIGHT */
static void draw(void)
{
    struct line l;
    row_y = 6;
    static const char *const names[] = { "STARTING", "READY", "WRITING", "LOOP: ANY KEY ENDS IT", "WRITING", "LONG ROW: ANY KEY ENDS IT", "STOPPED" };
    l_init(&l); l_str(&l, "T25 CARD WRITES  "); l_str(&l, names[phase]); row(&l, phase == S_READY ? GREEN : YELLOW);
    if (phase == S_STOP) {
        l_init(&l); l_str(&l, why); row(&l, RED);
        l_init(&l); l_str(&l, "NOTHING WAS WRITTEN"); row(&l, WHITE);
        return;
    }
    if (phase == S_START) return;
    if (page == 2) {
        char t[96];
        l_init(&l); l_str(&l, WROW_HEAD); row(&l, GREY);
        for (int i = 0; i < 2; i++) {
            wrow_text(i ? &row8 : &row1, i ? 8u : 1u, t);
            l_init(&l); l_str(&l, t); row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "OF 100000, SECONDS "); l_dec(&l, row_s, 0); l_str(&l, "  "); l_rc(&l, row_rc);
        row(&l, row_rc && row_rc != 99 ? RED : CYAN);
        l_init(&l); l_str(&l, "THE LONGEST, US, AND WHICH WRITE"); row(&l, GREY);
        for (uint32_t i = 0; i < WROW_TOP; i++) {
            l_init(&l);
            if (longest[i].us) { l_dec(&l, longest[i].us, 0); l_str(&l, "  NO. "); l_dec(&l, longest[i].at, 0); }
            row(&l, WHITE);
        }
        l_init(&l); l_str(&l, row_rc == FSW_ENOENT ? "DOWN FIRST: IT NEEDS THE KEPT FILE" : "B STARTS IT"); row(&l, GREY);
        return;
    }
    if (page) {
        l_init(&l); l_str(&l, WSPEED_HEAD); row(&l, GREY);
        for (int i = 0; i <= WSPEED_N; i++) {
            const struct wspeed *r = i < WSPEED_N ? &speed[i] : &speed_old;
            if (!r->done) continue;
            char t[49];
            wspeed_text(r, t);
            l_init(&l); l_str(&l, t);
            row(&l, r->rc ? RED : WHITE);
            if (!r->late) continue;
            l_init(&l); l_str(&l, "  PAUSE AT");
            for (uint32_t k = 0; k < r->late && k < 8u; k++) { l_str(&l, " "); l_dec(&l, r->at[k], 0); }
            row(&l, GREY);
        }
        if (!speed[0].done) { l_init(&l); l_str(&l, "DOWN MEASURES THIS"); row(&l, GREY); }
        l_init(&l); l_str(&l, "CARD CLOCK KHZ "); l_dec(&l, card.clk_hz / 1000u, 0); l_str(&l, card.hs ? "  HIGH SPEED" : "  DEFAULT SPEED");
        l_str(&l, "  DMA"); row(&l, GREY);
        return;
    }
    l_init(&l); l_str(&l, vol.type == FS_EXFAT ? "EXFAT" : "FAT32"); l_str(&l, "  CLUSTER KB "); l_dec(&l, vol.spc / 2u, 0);
    l_str(&l, "  SERIAL "); l_hex(&l, vol.serial, 8); row(&l, WHITE);
    l_init(&l); l_str(&l, "LEFT FROM LAST TIME, DELETED: "); l_dec(&l, left_over, 0);
    if (marked) { l_str(&l, "  CHECKED MS "); l_dec(&l, ms_check, 0); }
    row(&l, left_over ? YELLOW : WHITE);
    row_y += 4;
    step("CREATE 2 MB     ", 0, "  US ", t_create);
    step("WRITE + READ    ", 1, 0, 0);
    step("FIND            ", 2, 0, 0);
    step("WRITE OVER      ", 3, "  US ", t_write);
    step("SINGLE SECTORS  ", 7, 0, 0);
    l_init(&l); l_str(&l, " 1024 IN A ROW MS "); l_dec(&l, t_seq, 0); l_str(&l, "  SLOWEST US "); l_dec(&l, m_seq, 0); row(&l, GREY);
    l_init(&l); l_str(&l, " 1024 SCATTERED MS "); l_dec(&l, t_far, 0); l_str(&l, "  SLOWEST US "); l_dec(&l, m_far, 0); row(&l, GREY);
    l_init(&l); l_str(&l, " READ AFTER, SLOWEST US "); l_dec(&l, m_after, 0); l_str(&l, "  >20 MS W "); l_dec(&l, late_w, 0);
    l_str(&l, " R "); l_dec(&l, late_r, 0); row(&l, GREY);
    step("DELETE          ", 4, "  US ", t_delete);
    step("IS GONE         ", 5, 0, 0);
    step("NEW FOLDER      ", 6, "  US ", t_mkdir);
    l_init(&l); l_str(&l, "WRONG SECTORS "); l_dec(&l, bad_sectors, 0); l_str(&l, "  SLOWEST 4 KB US "); l_dec(&l, t_max, 0);
    row(&l, bad_sectors ? RED : WHITE);
    row_y += 4;
    l_init(&l); l_str(&l, "LOOP ROUNDS "); l_dec(&l, loop_n, 0); l_str(&l, "  "); l_rc(&l, loop_rc); row(&l, loop_rc ? RED : CYAN);
    l_init(&l); l_str(&l, "KEPT FILE "); l_rc(&l, keep_rc);
    if (!keep_rc) { l_str(&l, "  MADE US "); l_dec(&l, us_keep, 0); }
    row(&l, keep_rc && keep_rc != 99 ? RED : CYAN);
    l_init(&l);
    if (!keep_rc) {
        l_str(&l, " 8 MB MS "); l_dec(&l, ms_wide, 0); l_str(&l, "  SLOWEST "); l_dec(&l, WIDE / 2u, 0);
        l_str(&l, " KB US "); l_dec(&l, us_wide, 0);
    }
    row(&l, GREY);
    l_init(&l); l_str(&l, "SECTORS WRITTEN "); l_dec(&l, mshc_writes_done(), 0); l_str(&l, "  REFUSED "); l_dec(&l, mshc_refused(), 0);
    row(&l, WHITE);
    l_init(&l); l_str(&l, "SERVER STACK UNUSED BYTES "); l_dec(&l, k_stack_unused(&blk.task), 0); row(&l, WHITE);
    l_init(&l); l_str(&l, "TOP FOLDER LISTED "); l_dec(&l, lists, 0); l_str(&l, "  DIFFERENT "); l_dec(&l, lists_bad, 0);
    l_str(&l, "  "); l_rc(&l, list_rc); row(&l, lists_bad || list_rc ? RED : WHITE);
    row_y += 4;
    l_init(&l); l_str(&l, "A PLAN  UP CUT LOOP  DOWN KEEP  B ROW  RIGHT"); row(&l, GREY);
}

static struct k_task t_test, t_ui, t_list;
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
            if (phase == S_LOOP || phase == S_ROW) {  /* any other key ends it */
                key_cmd = e.key;
            } else if (e.key == KEY_LEFT || e.key == KEY_RIGHT) {
                page = (page + (e.key == KEY_RIGHT ? 1 : 2)) % 3;
                panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
            } else if (phase == S_READY && !key_cmd) {
                if (e.key == KEY_B) { page = 2; panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK); }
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
static uint32_t s_list[512] __attribute__((aligned(8)));
static const struct k_task_def list_def = { "list", list_entry, 0, s_list, 512, 11 };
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
    k_task_create(&t_list, &list_def);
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
