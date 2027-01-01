/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The storage chip inside the device: munix/inflash.h. */
#include "munix/inflash.h"
#include "munix/rk_mshc.h"

#if INFLASH_FILES && !MSHC_WRITES
#error "inflash.files needs soc-rknanod-mshc.writes"
#endif
#define IDB_COPY0 64u                            /* the boot area's first copy: its two first sectors hold the map */

static int no(const struct inflash *f, const char *why) { f->conf->log(why); return -1; }

/* in the server's task. The DMA controller doesn't reach every RAM: those buffers go by the CPU */
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct inflash *f = ctx;
    k_time_t t0 = k_now();
    int e = sd_read(f->conf->dma_ok(dst) ? &f->card : &f->pio, lba, n, dst);
    if (!e) blk_took(&f->watch, 0, t0);
    return e;
}
static int in_server(void *ctx, int (*step)(void *), void *arg) { return blk_run(ctx, step, arg); }

int inflash_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct inflash *f = ctx;
    if (f->up && blk_read(&f->srv, lba, n, dst) == 0) return 0;
    f->errors++;
    return -1;
}

/* the image's own files: a read the storage gave no answer to is tried once more (sd_read does so itself only for errors
   in the data, as a card may have been pulled; this storage can't be) */
int inflash_file_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    return inflash_read(ctx, lba, n, dst) ? inflash_read(ctx, lba, n, dst) : 0;
}

int inflash_up(struct inflash *f, uint32_t *stack, uint32_t stack_words, uint8_t prio)
{
    static uint32_t idb[256] __attribute__((aligned(8)));
    f->up = 0;
    f->map.valid = f->user.valid = 0;
    f->files_err = RES_ENONE;
    int e;
    while ((e = sd_identify(&f->card, f->conf->host)) == MSHC_EBUSY) k_wd_checkin();
    if (e) return no(f, "INTERNAL FLASH: IDENTIFY FAILED");
    if (sd_set_width4(&f->card) == 0) {
        sd_set_clock(&f->card, 25000000u);
        if (sd_set_high_speed(&f->card) == 0) sd_set_clock(&f->card, 50000000u);
    }
    f->card.dma = 1;
    if (sd_read(&f->card, IDB_COPY0, 2, idb) ||
        !part_map_int0(&f->map, (const uint8_t *)idb, (const uint8_t *)idb + 512, f->card.sectors)) {
        f->map.valid = 0;
        return no(f, "INTERNAL FLASH: NO SLOT MAP");
    }
    f->pio = f->card;
    f->pio.dma = 0;
    if (blk_srv_start(&f->srv, stack, stack_words, prio, dev_read, f)) {
        f->map.valid = 0;
        return no(f, "INTERNAL FLASH: NO BLOCK SERVER");
    }
    f->up = 1;
    return 0;
}

int inflash_slot(struct inflash *f, int fw2)
{
    if (!f->up) return RES_ENONE;
    f->slot_lba = fw2 ? f->map.fw2 : f->map.fw1;
    return f->files_err = res_open(&f->files, inflash_file_read, f, f->slot_lba, f->conf->sect);
}

int inflash_mount(struct inflash *f, struct fs_vol *v)
{
    __builtin_memset(v, 0, sizeof *v);           /* it may lie in RAM that isn't zeroed at the start */
    f->user.valid = 0;
    if (!f->up || f->map.user_end <= f->map.user) return -1;
    /* the user area holds a partition table with the volume behind it, or a volume from its first sector on */
    struct part_sd0 um;
    f->share = (struct fs_share){ in_server, &f->srv, dev_read, f };
    if (inflash_read(f, f->map.user, 1, f->conf->sect) ||
        !part_map_sd0(&um, (const uint8_t *)f->conf->sect, f->map.user_end - f->map.user) ||
        fs_mount_shared(v, &f->share, inflash_read, f, f->map.user + um.start, um.sectors))
        return no(f, "INTERNAL: NO VOLUME");
    f->user = um;
    return 0;
}

#if MSHC_WRITES
/* the driver asks before every write, whoever it comes from */
static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct inflash *f = ctx;
#if INFLASH_FILES
    return part_write_allowed_files(&f->map, &f->user, lba, n) == PART_ALLOW;
#else
    return part_write_allowed_munix(&f->map, lba, n) == PART_ALLOW;
#endif
}
static int dev_write(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    struct inflash *f = ctx;
    k_time_t t0 = k_now();
    int e = sd_write(f->conf->dma_ok(src) ? &f->card : &f->pio, lba, n, src);
    if (!e) blk_took(&f->watch, 1, t0);
    return e;
}
static int own_read(void *ctx, uint32_t lba, uint32_t n, void *b) { return inflash_read(ctx, lba, n, b); }
static int own_write(void *ctx, uint32_t lba, uint32_t n, const void *b)
{
    return blk_write(&((struct inflash *)ctx)->srv, lba, n, b);
}

int inflash_own(struct inflash *f, struct cfg_io *io, uint32_t *lba)
{
    if (!f->up) return 0;
    mshc_set_write_guard(f->conf->host, guard, f);
    blk_srv_writer(&f->srv, dev_write);
    *io = (struct cfg_io){ f, own_read, own_write };
    *lba = part_munix_base(&f->map);
    return 1;
}
#else
int inflash_own(struct inflash *f, struct cfg_io *io, uint32_t *lba) { (void)f; (void)io; (void)lba; return 0; }
#endif

#if INFLASH_FILES
/* a step of the server's task (fsw.h): inside the volume, whatever the caller believes; the guard asks once more */
static int file_write(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    return volwr_write(&((struct inflash *)ctx)->vol, lba, n, src);
}
fsw_write_fn inflash_writer(struct inflash *f)
{
    if (!f->up || !f->user.valid) return 0;
    mshc_set_write_guard(f->conf->host, guard, f);
    f->vol.raw = dev_write;
    f->vol.ctx = f;
    f->vol.start = f->map.user + f->user.start;
    f->vol.sectors = f->user.sectors;
    return file_write;
}
#else
fsw_write_fn inflash_writer(struct inflash *f) { (void)f; return 0; }
#endif
