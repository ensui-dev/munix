/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Block server (M10b part 2): one task owns a block device's read function; others read through it with a
 * synchronous call, so reads from several tasks never overlap in the driver. The server runs at the priority of
 * its most urgent caller (endpoint priority inheritance), so a high-priority reader (the player) waits at most for
 * the one read in progress. Kernel tasks only: the destination pointer is not checked.
 */
#ifndef MUNIX_BLK_H
#define MUNIX_BLK_H

#include <stdint.h>
#include "munix/kernel.h"

struct blk_srv {
    struct k_endpoint ep;
    struct k_task task;
    int (*read)(void *ctx, uint32_t lba, uint32_t n, void *dst);
    int (*write)(void *ctx, uint32_t lba, uint32_t n, const void *src);   /* NULL: reads only */
    void *ctx;
    volatile uint32_t calls, errors;
    uint32_t more;                               /* for read, in the server's task: blk_read_on's */
};

/* before or after k_start(): creates the server task (prio = its own priority when idle) */
int blk_srv_start(struct blk_srv *b, uint32_t *stack, uint32_t stack_words, uint8_t prio,
                  int (*read)(void *ctx, uint32_t lba, uint32_t n, void *dst), void *ctx);
/* read n sectors at lba into dst through the server; 0 = ok, else the read function's error. BLK_ENODATA: the medium
   is there and answers, but had no data for this place within the time limit (about 0.2 s, each time it is asked) */
#define BLK_ENODATA (-6)
int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst);
/* the same for a run of reads, one after the other: the caller reads `more` sectors right after these. The device may keep them
   coming then; others may read in between all the same */
int blk_read_on(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst, uint32_t more);
/* the device's write function (the caller's guard and driver decide what may be written); before any blk_write */
void blk_srv_writer(struct blk_srv *b, int (*write)(void *ctx, uint32_t lba, uint32_t n, const void *src));
/* write n sectors from src at lba through the server, in turn with its reads; 0 = ok, -1 without a writer */
int blk_write(struct blk_srv *b, uint32_t lba, uint32_t n, const void *src);
/* fn(arg) in the server's task, in turn with the reads: for state that belongs to the device (a volume's FAT window:
   munix/fs.h struct fs_share). fn may call the device's read function itself, once and shortly, as every other reader
   waits for it; never blk_read (it would wait for itself). It runs on the server's stack: at most 128 bytes of its own
   beside the read function's. Only the volumes' own steps (munix/fs.h fs_mount_step, fs_chain_step, fsw_write_step): the
   server refuses any other fn. fn's result, or -1 when it could not run */
int blk_run(struct blk_srv *b, int (*fn)(void *arg), void *arg);

/* How long a device takes for its reads and writes, for whoever sets fn (munix/pace.h: pace_saw). A device's own read and
   write functions tell it after each command that worked: every way to the device ends there, blk_run's too */
struct blk_watch {                               /* zeroed: nobody wants to know */
    void (*volatile fn)(void *ctx, unsigned write, uint32_t us, uint32_t now_ms);     /* set after ctx */
    void *ctx;
};
static inline void blk_took(const struct blk_watch *w, unsigned write, k_time_t from)
{
    void (*fn)(void *, unsigned, uint32_t, uint32_t) = w->fn;
    k_time_t t = fn ? k_now() : 0;
    if (fn) fn(w->ctx, write, (uint32_t)((t - from) / K_TICKS_PER_US), (uint32_t)(t / K_TICKS_PER_MS));
}
static inline void blk_watch(struct blk_watch *w, void (*fn)(void *ctx, unsigned write, uint32_t us, uint32_t now_ms), void *ctx)
{
    w->ctx = ctx;
    __asm volatile("" ::: "memory");
    w->fn = fn;
}

#endif
