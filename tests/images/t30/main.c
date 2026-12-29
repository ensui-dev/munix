/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T30: files written on the internal volume (services/storage/fsw.c through services/inflash with its option files, as the
 * library will; decision D-017). Nothing is written before A or UP is pressed.
 *   A     the plan: every sector of the storage read (a checksum for each 128 KB); the folder FS_HOME, a file of 2 MiB written and
 *         read back, written over, single sectors of it; one of 8 MiB made and deleted in steps, as the library's; both deleted;
 *         every sector read again. What changed must lie in those files, in the folder or in the entries for them.
 *   UP    power-cut loop: make a file, write, delete, over and over until a key. Cut the power during it, then compare
 *         the storage with a copy from before on a computer
 * The write guard lets nothing through outside the volume and MUNIX's own area, nor to the volume's boot sector.
 */
#include <stdint.h>
#include "config.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/system.h"
#include "munix/board.h"
#include "munix/screen.h"
#include "munix/disp.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/inflash.h"
#include "munix/fswcheck.h"
#include "writespeed.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_CMD   2u
#define BIT_DRAW  4u
#define BIT_UP    8u
#define WHITE 0xFFFFu
#define GREY  0x9CF3u
#define GREEN 0x07E0u
#define RED   0xFA28u
#define AMBER 0xFD20u
#define SMALL 4096u                              /* sectors: 2 MiB */
#define LARGE 16384u                             /* 8 MiB */
_Static_assert(CFG_BUF_T30_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static struct k_task t_test, t_ui, t_list;
static uint32_t sect[128] __attribute__((aligned(8))), buf[128 * 128] __attribute__((aligned(8))), win[128 * 8] __attribute__((aligned(8)));
static int dma_ok(const void *p) { uintptr_t a = (uintptr_t)p; return a >= 0x03000000u && a < 0x03090000u; }
static const char *volatile said = "";
static void log_msg(const char *s) { said = s; }
static const struct inflash_conf conf = { .host = MSHC_EMMC, .dma_ok = dma_ok, .log = log_msg, .sect = sect };
static struct inflash f = { .conf = &conf };
static uint32_t s_blk[256] __attribute__((aligned(8)));
static struct fs_vol vol;
static struct fsw w;
static struct fs_entry home;

enum { S_START, S_READY, S_BEFORE, S_WRITE, S_AFTER, S_LOOP, S_STOP };
static volatile int phase;
static volatile uint32_t key, done;              /* done: per mille of a pass over the storage */
enum { FOLDER, MAKE, FILL, OVER, SINGLE, DELETE, STEPS, STEPS_DEL, READ, STEPN };
static volatile int rc[STEPN];                   /* 99 = not run */
static volatile uint32_t us_make, us_fill, us_step, us_del, wrong, ms_single, us_slow, ms_scan, left, rounds;
static volatile int loop_rc;
static uint32_t us_since(k_time_t t0) { return (uint32_t)((port_now() - t0) / K_TICKS_PER_US); }

/* ---- the whole storage in checksums: one per BLOCK, and one per sector where the volume's tables are ------------------ */
#define BLOCK 256u
#define BLOCKS 4096u
#define TABLE 8192u                              /* the AP30: 6,848, two FATs for clusters of one sector */
static uint32_t sum[BLOCKS], tab[TABLE];
static uint8_t own[BLOCKS / 8u];                 /* blocks with something of ours: files, the folder, the tables */
static volatile uint32_t ch_own, ch_else, ch_tab, first_else, tab_own;
static volatile uint32_t ch_2nd;                 /* on a marked volume: sectors of the second FAT, which may have been behind and is
                                                    brought up to date for the clusters used here */
static volatile int is_marked;                   /* marked as not cleanly removed, and found safe */
static uint32_t vol0;                            /* the volume's boot sector on the storage */
static void ours(uint32_t lba, uint32_t n)
{
    for (uint32_t b = lba / BLOCK; n && b <= (lba + n - 1u) / BLOCK && b < BLOCKS; b++) own[b / 8u] |= (uint8_t)(1u << (b & 7u));
}
static void ours_cluster(uint32_t c) { ours(vol.data_lba + (c - 2u) * vol.spc, vol.spc); }
static uint32_t mix(uint32_t h, const uint32_t *p) { for (int i = 0; i < 128; i++) h = (h ^ p[i]) * 16777619u; return h ^ h >> 15; }
/* before: the sums are kept; after: compared */
static int scan(int after)
{
    uint32_t n = f.card.sectors, tables = vol.data_lba - vol0;
    k_time_t t0 = port_now();
    if (n > BLOCK * BLOCKS || tables > TABLE) return -90;
    ch_own = ch_else = ch_tab = ch_2nd = 0;
    uint32_t second = vol.type == FS_FAT32 ? vol.fat_lba + vol.fat_sectors : 0u;
    for (uint32_t b = 0; b * BLOCK < n; b++) {
        uint32_t h = 2166136261u;
        for (uint32_t s = b * BLOCK; s < (b + 1u) * BLOCK && s < n; s += 64u) {
            uint32_t k = n - s < 64u ? n - s : 64u;
            if (inflash_read(&f, s, k, buf)) return -91;
            for (uint32_t i = 0; i < k; i++) {
                h = mix(h, buf + 128u * i);
                if (s + i < vol0 || s + i - vol0 >= tables) continue;
                uint32_t *t = &tab[s + i - vol0], v = mix(2166136261u, buf + 128u * i);
                if (after && *t != v) {
                    if (is_marked && second && s + i >= second && s + i - second < vol.fat_sectors) ch_2nd++;
                    else ch_tab++;
                }
                *t = v;
            }
        }
        if (after && sum[b] != h) {
            if (own[b / 8u] >> (b & 7u) & 1u) ch_own++;
            else if (!ch_else++) first_else = b * BLOCK;
        }
        sum[b] = h;
        done = (uint32_t)((uint64_t)b * BLOCK * 1000u / n);
        if (!(b & 31u)) k_signal(&t_ui, BIT_DRAW);
    }
    ms_scan = us_since(t0) / 1000u;
    return 0;
}

/* ---- the files ------------------------------------------------------------------------------------------------------- */
static uint32_t pattern(uint32_t s, uint32_t i, uint32_t round) { return (s << 7 | i) * 2654435761u ^ round; }
static int check(const struct fsw_file *q, uint32_t round)
{
    for (uint32_t s = 0; s < q->sectors; s += 16u) {
        if (inflash_read(&f, q->lba + s, 16, buf)) return -91;
        for (uint32_t i = 0; i < 2048u; i++) if (buf[i] != pattern(s, i, round)) { wrong++; i |= 127u; }
    }
    return 0;
}
static int fill(const struct fsw_file *q, uint32_t round)
{
    uint32_t us = 0;
    for (uint32_t s = 0; s < q->sectors; s += 16u) {
        for (uint32_t i = 0; i < 2048u; i++) buf[i] = pattern(s, i, round);
        k_time_t t0 = port_now();
        int e = fsw_over(&w, q, s, 16, buf);
        us += us_since(t0);
        if (e) return e;
    }
    us_fill = us;
    return check(q, round);
}
static int singles(const struct fsw_file *q, uint32_t round)
{
    uint32_t all = 0;
    us_slow = 0;
    for (uint32_t k = 0; k < 1024u; k++) {
        uint32_t s = k * 1021u % q->sectors;
        for (uint32_t i = 0; i < 128u; i++) buf[i] = pattern(s & ~15u, (s & 15u) << 7 | i, round);
        k_time_t t0 = port_now();
        int e = fsw_over(&w, q, s, 1, buf);
        uint32_t us = us_since(t0);
        if (e) return e;
        all += us;
        if (us > us_slow) us_slow = us;
    }
    ms_single = all / 1000u;
    return check(q, round);
}

/* the volume opened for writing; one marked as not cleanly removed is looked at first (munix/fswcheck.h). home: the folder
   that is there already, or a cluster of 0. The files in it are ours too */
static struct fsw_check chk;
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
    is_marked = !e;
    return e;
}
static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
/* the folder, if it is there: 1, else 0 */
static int find_home(void)
{
    static struct fs_dir d;
    static struct fs_entry x;
    int r = fs_opendir(&vol, &d, 0);
    home.cluster = 0;
    while (!r && (r = fs_readdir(&d, &x)) > 0) {
        r = 0;
        if ((x.attr & FS_ATTR_DIR) && same(x.name, FS_HOME)) { home = x; return 1; }
    }
    return r;
}
/* the first write key: what a cut left is deleted, the folder is made. In scan's marks */
static int open_folder(void)
{
    fsw_write_fn wr = inflash_writer(&f);
    int e = find_home();
    e = e < 0 ? e : wr ? open_volume(wr, &home, buf, 17) : -92;
    tab_own = 0;
    if (!e) {
        e = fsw_mkdir(&w, 0, FS_HOME, &home);
        if (!e) tab_own = (is_marked ? 1u : w.nfats) + (w.info_lba != 0);     /* its cluster in every table, the count of free ones */
        if (e == FSW_EEXIST) e = 0;
    }
    if (e) return e;
    if (find_home() != 1) return -93;
    ours_cluster(home.cluster);
    if (vol.type == FS_FAT32) {
        uint32_t c = vol.root;
        for (int n = 0; n < 64 && c >= 2u; n++) { ours_cluster(c); if (fs_next_cluster(&vol, c, &c) || c >= 0x0FFFFFF8u) break; }
    } else ours_cluster(vol.root);
    ours(vol0, vol.data_lba - vol0);
    left += fsw_delete(&w, &home, "T30.BIN") == 0;
    left += fsw_delete_steps(&w, &home, "T30BIG.BIN") == 0;
    return 0;
}
/* reads and writes of several sizes, timed on the large file */
static struct wspeed speed[WSPEED_N] = WSPEED_ROWS;
static struct fsw_file big;
static uint32_t now_us(void) { return (uint32_t)(port_now() / K_TICKS_PER_US); }
static int speed_io(int write, uint32_t s, uint32_t n) { return write ? fsw_over(&w, &big, s, n, buf) : inflash_read(&f, big.lba + s, n, buf); }
static int speeds(const struct fsw_file *q)
{
    int e = 0;
    big = *q;
    for (int i = 0; i < WSPEED_N && !e; i++) { wspeed_run(&speed[i], LARGE, speed_io, now_us); e = speed[i].rc; }
    return e;
}
static void plan(void)
{
    static struct fsw_file q;
    for (int i = 0; i < STEPN; i++) rc[i] = 99;
    for (uint32_t i = 0; i < sizeof own; i++) own[i] = 0;
    wrong = 0;
    phase = S_BEFORE;
    if ((rc[READ] = scan(0)) != 0) return;
    rc[READ] = 99;
    phase = S_WRITE;
    if ((rc[FOLDER] = open_folder()) != 0) return;
    k_time_t t0 = port_now();
    rc[MAKE] = fsw_create(&w, &home, "T30.BIN", SMALL, &q);
    us_make = us_since(t0);
    if (!rc[MAKE]) {
        ours(q.lba, q.sectors);
        rc[FILL] = fill(&q, 1);
        if (!rc[FILL]) rc[OVER] = fill(&q, 2);
        if (!rc[OVER]) rc[SINGLE] = singles(&q, 2);
        t0 = port_now();
        rc[DELETE] = fsw_delete(&w, &home, "T30.BIN");
        us_del = us_since(t0);
    }
    t0 = port_now();
    rc[STEPS] = fsw_create_steps(&w, &home, "T30BIG.BIN", LARGE, &q);
    us_step = us_since(t0);
    if (!rc[STEPS]) {
        ours(q.lba, q.sectors);
        rc[STEPS] = fill(&q, 3);
        if (!rc[STEPS]) rc[STEPS] = speeds(&q);
        rc[STEPS_DEL] = fsw_delete_steps(&w, &home, "T30BIG.BIN");
    }
    phase = S_AFTER;
    rc[READ] = scan(1);
}
static void loop(void)
{
    static struct fsw_file q;
    phase = S_LOOP;
    rounds = 0;
    loop_rc = open_folder();
    while (!key && !loop_rc) {
        loop_rc = fsw_create(&w, &home, "T30.BIN", 16, &q);
        if (!loop_rc) loop_rc = fsw_over(&w, &q, 0, 16, buf);
        if (!loop_rc) loop_rc = fsw_delete(&w, &home, "T30.BIN");
        rounds++;
        k_sleep(2u * MS);
    }
}

static void test_entry(void *arg)
{
    (void)arg;
    for (int i = 0; i < STEPN; i++) rc[i] = 99;
    uint32_t up = 0;
    while (!(up & BIT_UP)) (void)k_wait(BIT_UP, 1000u * MS, &up);     /* screen_start() starts the DMA controller */
    mshc_sleep_while_waiting(1);
    mshc_use_dma_for(MSHC_EMMC, 2);
    if (inflash_up(&f, s_blk, 256, 13) || inflash_mount(&f, &vol)) { phase = S_STOP; for (;;) k_sleep(1000u * MS); }
    vol0 = f.map.user + f.user.start;
    phase = S_READY;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_CMD, K_FOREVER, &got);
        uint32_t c = key;
        key = 0;
        if (c == KEY_A) plan();
        else if (c == KEY_UP) loop();
        key = 0;
        phase = S_READY;
        k_signal(&t_ui, BIT_DRAW);
    }
}

/* somebody else reads all the time: the volume's top folder. Only our own may appear */
static volatile uint32_t lists, lists_bad;
static uint32_t top_sum;
static void list_entry(void *arg)
{
    (void)arg;
    static struct fs_dir d;
    static struct fs_entry e;
    for (;;) {
        k_sleep(20u * MS);
        if (phase == S_START || phase == S_STOP) continue;
        uint32_t h = 2166136261u;
        int r = fs_opendir(&vol, &d, 0);
        while (!r && (r = fs_readdir(&d, &e)) > 0) {
            r = 0;
            if (same(e.name, FS_HOME)) continue;
            for (const char *c = e.name; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
            h = (h ^ (uint32_t)e.size ^ e.cluster) * 16777619u;
        }
        if (!lists) top_sum = h;
        else if (r < 0 || h != top_sum) lists_bad++;
        lists++;
    }
}

/* ---- the page -------------------------------------------------------------------------------------------------------- */
struct line { char s[50]; int n; };
static void put(struct line *l, const char *s) { while (*s && l->n < 48) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void num(struct line *l, uint32_t v) { char b[12]; put(l, con_dec(b, v, 0)); }
static int y;
static void out(struct line *l, uint16_t c) { disp_text(10, y, l->s, c, 0, 1); y += 11; l->n = 0; l->s[0] = 0; }
static void result(struct line *l, int r)
{
    if (r == 99) put(l, "-");
    else if (!r) put(l, "OK");
    else { put(l, "ERROR -"); num(l, (uint32_t)-r); }
}
static void step(const char *name, int i, uint32_t v, const char *unit)
{
    struct line l = { { 0 }, 0 };
    put(&l, name);
    while (l.n < 24) put(&l, " ");
    result(&l, rc[i]);
    if (!rc[i] && unit) { put(&l, "  "); num(&l, v); put(&l, unit); }
    out(&l, rc[i] == 99 ? GREY : rc[i] ? RED : GREEN);
}
static void times(void)
{
    struct line l = { { 0 }, 0 };
    put(&l, WSPEED_HEAD); out(&l, GREY);
    for (int i = 0; i < WSPEED_N; i++) {
        const struct wspeed *r = &speed[i];
        if (!r->done) continue;
        char t[49];
        wspeed_text(r, t);
        put(&l, t);
        out(&l, r->rc ? RED : WHITE);
        if (!r->late) continue;
        put(&l, "  PAUSE AT");
        for (uint32_t k = 0; k < r->late && k < 8u; k++) { put(&l, " "); num(&l, r->at[k]); }
        out(&l, GREY);
    }
    if (!speed[0].done) { put(&l, "THE PLAN (A) MEASURES THIS"); out(&l, GREY); }
}
static volatile int page;                        /* 1: the times by size. LEFT, RIGHT */
static void draw(void)
{
    static const char *const at[] = { "STARTING", "READY", "READING ALL, BEFORE", "WRITING", "READING ALL, AFTER", "LOOP: B ENDS IT", "STOPPED" };
    struct line l = { { 0 }, 0 };
    int p = phase;
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);
    y = 8;
    put(&l, "T30 INTERNAL FILES  "); put(&l, at[p]);
    if (p == S_BEFORE || p == S_AFTER) { put(&l, " "); num(&l, done / 10u); put(&l, "%"); }
    out(&l, p == S_READY ? GREEN : AMBER);
    if (p == S_STOP) { put(&l, said); out(&l, RED); put(&l, "NOTHING WAS WRITTEN"); out(&l, WHITE); }
    else if (page) times();
    else if (p != S_START) {
        put(&l, vol.type == FS_EXFAT ? "EXFAT " : "FAT32 "); put(&l, vol.label); put(&l, "  MB "); num(&l, f.user.sectors / 2048u);
        put(&l, "  CLUSTER BYTES "); num(&l, vol.spc * 512u); out(&l, WHITE);
        y += 4;
        step("HIDDEN FOLDER", FOLDER, 0, 0);
        put(&l, is_marked ? "NOT EJECTED ONCE; CHECKED, SAFE. MS " : "NOT MARKED, OR NOT LOOKED AT YET");
        if (is_marked) { num(&l, ms_check); put(&l, " CL "); num(&l, met); }
        out(&l, is_marked ? AMBER : GREY);
        step("MAKE 2 MB", MAKE, us_make, " US");
        step("WRITE + READ", FILL, 0, 0);
        step("WRITE OVER", OVER, us_fill / 1000u, " MS");
        step("1024 SINGLE SECTORS", SINGLE, ms_single, " MS");
        step("DELETE", DELETE, us_del, " US");
        step("8 MB IN STEPS", STEPS, us_step / 1000u, " MS");
        step("DELETE IN STEPS", STEPS_DEL, 0, 0);
        step("ALL READ AGAIN", READ, ms_scan / 1000u, " S");
        y += 4;
        put(&l, "WRONG SECTORS "); num(&l, wrong); put(&l, "  SLOWEST WRITE US "); num(&l, us_slow); out(&l, wrong ? RED : WHITE);
        if (!rc[READ]) {
            put(&l, "CHANGED: OURS "); num(&l, ch_own); put(&l, "  TABLES "); num(&l, ch_tab); put(&l, " OF "); num(&l, tab_own);
            if (ch_2nd) { put(&l, "  2ND FAT "); num(&l, ch_2nd); }
            out(&l, ch_tab > tab_own ? RED : WHITE);
            put(&l, "CHANGED ELSEWHERE "); num(&l, ch_else);
            if (ch_else) { put(&l, "  FIRST AT "); num(&l, first_else); }
            out(&l, ch_else ? RED : GREEN);
        } else y += 22;
        put(&l, "WRITTEN "); num(&l, mshc_writes_done()); put(&l, "  REFUSED "); num(&l, mshc_refused());
        put(&l, "  LEFT BY A CUT "); num(&l, left); out(&l, mshc_refused() ? RED : WHITE);
        put(&l, "TOP FOLDER LISTED "); num(&l, lists); put(&l, "  DIFFERENT "); num(&l, lists_bad); out(&l, lists_bad ? RED : WHITE);
        put(&l, "LOOP "); num(&l, rounds); put(&l, " "); result(&l, loop_rc); out(&l, loop_rc ? RED : WHITE);
        y += 4;
        put(&l, "A: PLAN (KEEP POWER)  UP: CUT LOOP  RIGHT: TIMES"); out(&l, GREY);
    }
    disp_flush();
}
static void ui_entry(void *arg)
{
    (void)arg;
    screen_start((uint16_t *)CFG_BUF_T30_FB_BASE, 0, 14);
    k_signal(&t_test, BIT_UP);
    draw();
    disp_wait();
    k_sleep(SCREEN_SHOWN_MS * MS);
    board_backlight(60);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT | BIT_DRAW, 500u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {                  /* Power is left alone: held for 8 s it cuts the power */
            if (e.type != INPUT_PRESS || e.key == INPUT_KEY_POWER) continue;
            if (e.key == KEY_LEFT || e.key == KEY_RIGHT) page = !page;
            else if (phase == S_LOOP) key = KEY_B;
            else if (phase == S_READY && !key && (e.key == KEY_A || e.key == KEY_UP)) { key = e.key; k_signal(&t_test, BIT_CMD); }
        }
        draw();
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8))), s_ui[768] __attribute__((aligned(8))), s_list[512] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 11 };
static const struct k_task_def list_def = { "list", list_entry, 0, s_list, 512, 12 };
void firmware_start(uint32_t core_hz)
{
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    k_task_create(&t_test, &test_def);
    k_task_create(&t_ui, &ui_def);
    k_task_create(&t_list, &list_def);
    input_init(core_hz, 24, &tm, &t_ui, BIT_INPUT);
}
