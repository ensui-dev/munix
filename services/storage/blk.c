/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Block server: munix/blk.h. Request: w0 = lba, w1 = sectors, w2 = destination (or source), w3 = 1 for a write;
   reply: w0 = the result. */
#include "munix/blk.h"

static void blk_entry(void *arg)
{
    struct blk_srv *b = (struct blk_srv *)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&b->ep, &m, &tok) != K_OK)
            continue;
        int r = m.w[3] ? (b->write ? b->write(b->ctx, m.w[0], m.w[1], (const void *)(uintptr_t)m.w[2]) : -1)
                       : b->read(b->ctx, m.w[0], m.w[1], (void *)(uintptr_t)m.w[2]);
        b->calls++;
        if (r)
            b->errors++;
        m.w[0] = (uint32_t)r;
        (void)k_reply(tok, &m);
    }
}

int blk_srv_start(struct blk_srv *b, uint32_t *stack, uint32_t stack_words, uint8_t prio,
                  int (*read)(void *ctx, uint32_t lba, uint32_t n, void *dst), void *ctx)
{
    b->read = read;
    b->write = 0;
    b->ctx = ctx;
    b->calls = b->errors = 0;
    k_ep_init(&b->ep);
    struct k_task_def d = { .name = "blk", .entry = blk_entry, .arg = b, .stack = stack, .stack_words = stack_words,
                            .prio = prio };
    return k_task_create(&b->task, &d) ? 0 : -1;
}

int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst)
{
    k_msg_t req = { { lba, n, (uint32_t)(uintptr_t)dst, 0, 0, 0 } }, rep;
    if (k_call(&b->ep, &req, &rep) != K_OK)
        return -1;
    return (int)rep.w[0];
}

void blk_srv_writer(struct blk_srv *b, int (*write)(void *ctx, uint32_t lba, uint32_t n, const void *src))
{
    b->write = write;
}

int blk_write(struct blk_srv *b, uint32_t lba, uint32_t n, const void *src)
{
    k_msg_t req = { { lba, n, (uint32_t)(uintptr_t)src, 1u, 0, 0 } }, rep;
    if (k_call(&b->ep, &req, &rep) != K_OK)
        return -1;
    return (int)rep.w[0];
}
