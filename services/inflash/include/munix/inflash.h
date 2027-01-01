/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The storage chip inside the device (munix/part.h: what lies where). Every access runs in its block server's task, so
 * that reads and writes from several tasks never meet in the driver.
 *
 *   inflash_up(&f, stack, words, prio)     identified, its map read, the server started
 *   inflash_slot(&f, fw2)                  the files in the firmware slot that was booted (munix/res.h)
 *   inflash_own(&f, &io, &lba)             MUNIX's own area, for a settings store (munix/cfgstore.h)
 *   inflash_mount(&f, &vol)                the user's volume
 *
 * Writing: nothing can be written before inflash_own() or, with the option files, inflash_writer(). Both set the
 * driver's guard first, which asks munix/part.h about every write: MUNIX's own area only; with the option also inside
 * the mounted volume, never its boot sector. The firmware slots and the loader are never let through. Without the
 * driver's option writes there is no write code at all, and both say no.
 */
#ifndef MUNIX_INFLASH_H
#define MUNIX_INFLASH_H

#include <stdint.h>
#include "config.h"
#include "munix/blk.h"
#include "munix/cfgstore.h"
#include "munix/fs.h"
#include "munix/fsw.h"
#include "munix/part.h"
#include "munix/res.h"
#include "munix/sdcard.h"
#include "munix/volwr.h"

#if defined(CFG_INFLASH_FILES) && CFG_INFLASH_FILES
#define INFLASH_FILES 1
#else
#define INFLASH_FILES 0
#endif

struct inflash_conf {
    unsigned host;                               /* the controller (MSHC_*) */
    int (*dma_ok)(const void *buf);              /* 1 = the DMA controller reaches this buffer */
    void (*log)(const char *text);
    uint32_t *sect;                              /* 512 bytes the DMA controller reaches, during the calls below */
};

struct inflash {                                 /* zeroed, conf set */
    const struct inflash_conf *conf;
    struct sd_card card, pio;                    /* the same chip: data by DMA, and by the CPU for other buffers */
    struct blk_srv srv;
    struct blk_watch watch;                      /* told how long each read and write took */
    struct part_int0 map;                        /* .valid: inflash_up() went well */
    struct part_sd0 user;                        /* .valid: the volume is mounted; its place counts from map.user */
    struct res_store files;
    int files_err;                               /* 0: files can be used (RES_E*) */
    uint32_t slot_lba;
    volatile uint32_t errors;                    /* reads that failed */
    uint8_t up;                                  /* the server runs and the map is valid */
    struct fs_share share;
#if INFLASH_FILES
    struct volwr vol;                            /* .shut before switching off; .busy: the last write is under way */
#endif
};

int inflash_up(struct inflash *f, uint32_t *stack, uint32_t stack_words, uint8_t prio);      /* 0 = ok */
int inflash_slot(struct inflash *f, int fw2);    /* 0 = ok, else RES_E* */
/* 1: io and lba are MUNIX's own area (PART_MUNIX_SECTORS, laid out in munix/part.h); 0: it can't be written */
int inflash_own(struct inflash *f, struct cfg_io *io, uint32_t *lba);
int inflash_mount(struct inflash *f, struct fs_vol *v);           /* 0 = ok; v is zeroed first */
/* how fsw.h writes to the mounted volume (its ctx: f); NULL: not in this image, or nothing mounted */
fsw_write_fn inflash_writer(struct inflash *f);
/* the reading function for everybody (ctx = f), any task but the server's: 0 = ok */
int inflash_read(void *ctx, uint32_t lba, uint32_t n, void *dst);
/* the same for the image's own files (decoders, apps, fonts): tried a second time if the first gives nothing */
int inflash_file_read(void *ctx, uint32_t lba, uint32_t n, void *dst);

#endif
