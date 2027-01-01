/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/inflash on a chip made here, with the real map and the real write rules (part.c, volwr.c): what can be read, and
   above all which sectors a write can reach. The driver here asks the guard as the real one does. */
#include <stdio.h>
#include <string.h>
#include "munix/inflash.h"
#include "munix/rk_mshc.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
#define CARD 983040u
#define USER 0x84000u                             /* 0x2000 + 60 MiB + 200 MiB */
#define OWN (USER - 2048u)
#define VOL (USER + 0x40u)

static int id_e, w4_e, hs_e, rd_e, map_ok = 1, srv_e, mount_e, res_e, said, dma_reads, cpu_reads;
static uint32_t hz, last_lba, last_n, res_lba, mnt_start, mnt_n, card_n = CARD, vol_n = 400000u;
static uint32_t sect[128], cpu_buf[128], buf[1024];
static int programs, beats;                      /* the chip is busy with a write for so many tries; watchdog check-ins */
void k_wd_checkin(void) { beats++; }
int sd_identify(struct sd_card *c, unsigned host) { if (programs) { programs--; return MSHC_EBUSY; } memset(c, 0, sizeof *c); c->host = host; c->sectors = card_n; CHECK(host == 1); return id_e; }
int sd_set_width4(struct sd_card *c) { (void)c; return w4_e; }
int sd_set_high_speed(struct sd_card *c) { (void)c; return hs_e; }
uint32_t sd_set_clock(struct sd_card *c, uint32_t h) { (void)c; return hz = h; }
static uint64_t ticks;
k_time_t k_now(void) { return ticks; }
/* what the device says it took (struct blk_watch) */
static uint32_t took_us[2], took_n[2], took_ms;
static void took(void *ctx, unsigned write, uint32_t us, uint32_t at) { CHECK(ctx == &ticks && write < 2u); took_us[write] = us; took_n[write]++; took_ms = at; }
static int rd_bad = -1;                          /* how many reads fail with rd_e; -1: all */
int sd_read(struct sd_card *c, uint32_t lba, uint32_t n, void *b)
{
    if (c->dma) dma_reads++; else cpu_reads++;
    last_lba = lba; last_n = n; ticks += 300u * K_TICKS_PER_US;
    if (rd_e && (rd_bad < 0 || rd_bad-- > 0)) return rd_e;
    uint8_t *p = b;
    memset(p, 0, n * 512u);
    if (lba == 64 && n == 2 && map_ok) { memcpy(p, "\x3B\x8C\xDC\xFC", 4); p[512 + 2] = 60; memcpy(p + 512 + 10, "NANO", 4); }
    if (lba == USER && vol_n) {                  /* a partition table, FAT32 at + 0x40 */
        p[510] = 0x55; p[511] = 0xAA; p[446 + 4] = 0x0C; p[446 + 8] = 0x40;
        for (int i = 0; i < 4; i++) p[446 + 12 + i] = (uint8_t)(vol_n >> (8 * i));
    }
    return 0;
}
#if MSHC_WRITES
static int raw_writes, (*allow)(void *, uint32_t, uint32_t); static void *allow_ctx;
void mshc_set_write_guard(unsigned id, int (*a)(void *, uint32_t, uint32_t), void *c) { CHECK(id == 1); allow = a; allow_ctx = c; }
int sd_write(struct sd_card *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c; (void)b;
    if (!allow || !allow(allow_ctx, lba, n)) return -9;
    raw_writes++; last_lba = lba; last_n = n; ticks += 95000u * K_TICKS_PER_US;
    return 0;
}
#endif
int blk_srv_start(struct blk_srv *b, uint32_t *st, uint32_t w, uint8_t prio, int (*r)(void *, uint32_t, uint32_t, void *), void *ctx)
{
    CHECK(st == buf && w == 256 && prio == 12);
    b->read = r; b->ctx = ctx; return srv_e;
}
int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *d) { return b->read(b->ctx, lba, n, d); }
void blk_srv_writer(struct blk_srv *b, int (*w)(void *, uint32_t, uint32_t, const void *)) { b->write = w; }
int blk_write(struct blk_srv *b, uint32_t lba, uint32_t n, const void *s) { return b->write ? b->write(b->ctx, lba, n, s) : -1; }
int blk_run(struct blk_srv *b, int (*fn)(void *), void *arg) { CHECK(b->read); return fn(arg); }
int res_open(struct res_store *s, res_read_fn read, void *ctx, uint32_t lba, void *sc) { (void)s; CHECK(sc == sect && !read(ctx, lba, 1, sc)); res_lba = lba; return res_e; }
static int step(void *a) { return *(int *)a + 1; }
int fs_mount_shared(struct fs_vol *v, const struct fs_share *s, fs_read_fn read, void *ctx, uint32_t start, uint32_t n)
{
    int x = 4;
    CHECK(v->gen == 0 && v->clusters == 0 && s->run(s->ctx, step, &x) == 5 && s->raw(s->raw_ctx, start, 1, sect) == 0 && read(ctx, start, 1, sect) == 0);
    v->share = s; mnt_start = start; mnt_n = n; return mount_e;
}
static int dma_ok(const void *p) { return p != cpu_buf; }
static void log_it(const char *t) { (void)t; said++; }
static const struct inflash_conf conf = { 1, dma_ok, log_it, sect };
static struct inflash f = { .conf = &conf };
static struct fs_vol v;
static int up(void) { return inflash_up(&f, buf, 256, 12); }

int main(void)
{
    /* still programming an earlier write: asked again until it is free, with the watchdog told each time */
    programs = 5; CHECK(up() == 0 && !programs && beats == 5);
    memset(&f, 0, sizeof f); f.conf = &conf; said = dma_reads = cpu_reads = 0; hz = 0;
    struct cfg_io io; uint32_t lba = 7;
    /* nothing before it is up */
    CHECK(inflash_read(&f, 0, 1, buf) == -1 && f.errors == 1 && inflash_slot(&f, 0) && inflash_mount(&f, &v) == -1);
    CHECK(!inflash_own(&f, &io, &lba) && lba == 7 && !inflash_writer(&f));
    CHECK(up() == 0 && f.up && f.map.valid && hz == 50000000u && f.files_err && !f.user.valid && !said);
    CHECK(f.map.user == USER && f.map.user_end == CARD);
    /* reads: by DMA where it reaches, else by the CPU; a failure is counted and said */
    dma_reads = cpu_reads = 0;
    CHECK(inflash_read(&f, 5, 3, buf) == 0 && dma_reads == 1 && !cpu_reads && last_lba == 5 && last_n == 3);
    CHECK(inflash_read(&f, 6, 1, cpu_buf) == 0 && dma_reads == 1 && cpu_reads == 1 && f.errors == 1);
    CHECK(!took_n[0]); blk_watch(&f.watch, took, &ticks);
    rd_e = -2; CHECK(inflash_read(&f, 6, 1, buf) == -1 && f.errors == 2 && !took_n[0]); rd_e = 0;
    CHECK(inflash_read(&f, 6, 1, buf) == 0 && took_n[0] == 1 && took_us[0] == 300u && !took_n[1]);
    /* the image's own files: one read without an answer doesn't count for them, two do */
    uint32_t was = f.errors;
    rd_e = -2; rd_bad = 1; CHECK(inflash_file_read(&f, 6, 1, buf) == 0 && f.errors == was + 1u && last_lba == 6 && last_n == 1);
    rd_bad = 2; CHECK(inflash_file_read(&f, 6, 1, buf) == -1 && f.errors == was + 3u);
    rd_e = 0; rd_bad = -1; CHECK(inflash_file_read(&f, 6, 1, buf) == 0 && f.errors == was + 3u);
    /* the slot that was booted */
    CHECK(inflash_slot(&f, 0) == 0 && res_lba == 0x2000 && f.slot_lba == 0x2000 && !f.files_err);
    CHECK(inflash_slot(&f, 1) == 0 && res_lba == 0x11000);
    res_e = -3; CHECK(inflash_slot(&f, 0) == -3 && f.files_err == -3); res_e = 0;
    /* the volume; the struct may hold anything before */
    memset(&v, 0xA5, sizeof v);
    CHECK(inflash_mount(&f, &v) == 0 && f.user.valid && mnt_start == VOL && mnt_n == vol_n && v.share->raw_ctx == &f);
    mount_e = -1; CHECK(inflash_mount(&f, &v) == -1 && !f.user.valid && said == 1); mount_e = 0;
    vol_n = 0; CHECK(inflash_mount(&f, &v) == -1 && !f.user.valid); vol_n = 400000u;
    rd_e = -1; CHECK(inflash_mount(&f, &v) == -1 && !f.user.valid); rd_e = 0;
#if !MSHC_WRITES
    CHECK(!inflash_own(&f, &io, &lba) && !inflash_writer(&f) && !f.srv.write);
#else
    /* the own area, before a volume is mounted: that and nothing else */
    CHECK(!allow && blk_write(&f.srv, OWN, 1, buf) == -1);
    CHECK(inflash_own(&f, &io, &lba) == 1 && lba == OWN && io.ctx == &f && io.read(io.ctx, lba, 2, buf) == 0 && last_lba == OWN);
    CHECK(io.write(io.ctx, OWN, 2, buf) == 0 && raw_writes == 1 && io.write(io.ctx, USER - 1, 1, buf) == 0);
    CHECK(took_n[1] == 2 && took_us[1] == 95000u);
    static const uint32_t edge[] = { 0, 1, 63, 64, 0x1FFF, 0x2000, 0x10FFF, 0x11000, 0x1FFFF, 0x20000, 0x5441F, OWN - 1 };
    raw_writes = 0;
    for (unsigned i = 0; i < sizeof edge / sizeof *edge; i++) CHECK(io.write(io.ctx, edge[i], 1, buf) != 0);
    CHECK(io.write(io.ctx, OWN - 1, 2, buf) && io.write(io.ctx, USER - 1, 2, buf) && io.write(io.ctx, USER, 1, buf) && io.write(io.ctx, OWN, 0, buf));
    CHECK(io.write(io.ctx, VOL + 1, 1, buf) && io.write(io.ctx, 0xFFFFFFFFu, 2, buf) && !raw_writes);
    CHECK(!inflash_writer(&f));                  /* nothing is mounted (the last try failed) */
    CHECK(inflash_mount(&f, &v) == 0);
    fsw_write_fn w = inflash_writer(&f);
#if INFLASH_FILES
    /* files: inside the volume, never its boot sector or the partition table; the own area not by this way */
    CHECK(f.vol.start == VOL && f.vol.sectors == vol_n);
    CHECK(w && w(v.share->raw_ctx, VOL + 1, 1, buf) == 0 && w(&f, VOL + vol_n - 1, 1, buf) == 0 && raw_writes == 2);
    CHECK(w(&f, USER, 1, buf) && w(&f, VOL, 1, buf) && w(&f, VOL + vol_n - 1, 2, buf) && w(&f, VOL + vol_n, 1, buf) && w(&f, OWN, 1, buf) && w(&f, 0x2000, 1, buf));
    CHECK(raw_writes == 2 && io.write(io.ctx, OWN, 1, buf) == 0 && io.write(io.ctx, VOL, 1, buf) && raw_writes == 3);
    f.vol.start = 0x2000; CHECK(w(&f, 0x2001, 1, buf) && raw_writes == 3); f.vol.start = VOL;     /* a wrong bound: the driver's guard */
    f.vol.shut = 1; CHECK(w(&f, VOL + 1, 1, buf) && raw_writes == 3); f.vol.shut = 0;
    vol_n = 0; CHECK(inflash_mount(&f, &v) == -1 && w(&f, VOL + 1, 1, buf) && raw_writes == 3 && !inflash_writer(&f)); vol_n = 400000u;
    /* files without the own area opened first */
    CHECK(inflash_mount(&f, &v) == 0 && f.user.valid && up() == 0 && !f.user.valid && !inflash_writer(&f));     /* up again: not mounted */
    CHECK(inflash_mount(&f, &v) == 0); allow = 0;
    CHECK((w = inflash_writer(&f)) != 0 && w(&f, VOL + 9, 1, buf) == 0 && raw_writes == 4);
#else
    CHECK(!w && io.write(io.ctx, VOL + 1, 1, buf) && !raw_writes);
#endif
    /* a chip that is no longer what it was: nothing gets through any more */
    raw_writes = 0; map_ok = 0; CHECK(up() == -1 && !f.up && io.write(io.ctx, OWN, 1, buf) && !raw_writes && !inflash_own(&f, &io, &lba)); map_ok = 1;
#endif
    /* what can fail at the start */
    said = 0;
    id_e = -1; CHECK(up() == -1 && !f.up && !f.map.valid && said == 1); id_e = 0;
    rd_e = -1; CHECK(up() == -1 && !f.up && !f.map.valid); rd_e = 0;
    srv_e = -1; CHECK(up() == -1 && !f.up && !f.map.valid && said == 3); srv_e = 0;
    card_n = USER + 2048u; CHECK(up() == -1 && !f.up); card_n = CARD;
    hs_e = -1; CHECK(up() == 0 && hz == 25000000u); hs_e = 0;
    w4_e = -1; hz = 0; CHECK(up() == 0 && !hz); w4_e = 0;
    if (!bad) printf("INFLASH OK\n");
    return bad != 0;
}
