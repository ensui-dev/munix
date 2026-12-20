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
    void *ctx;
    volatile uint32_t calls, errors;
};

/* before or after k_start(): creates the server task (prio = its own priority when idle) */
int blk_srv_start(struct blk_srv *b, uint32_t *stack, uint32_t stack_words, uint8_t prio,
                  int (*read)(void *ctx, uint32_t lba, uint32_t n, void *dst), void *ctx);
/* read n sectors at lba into dst through the server; 0 = ok */
int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst);

#endif
