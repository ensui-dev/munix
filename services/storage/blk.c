/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Block server: munix/blk.h. Request: w0 = lba, w1 = sectors, w2 = destination (or source), w3 = 1 for a write; w3 = 2:
   w0 = a function, w1 = its argument. Reply: w0 = the result. */
#include "munix/blk.h"
#include "munix/fs.h"

/* what may run in the device's task. Fixed in the image: a message says which one, never where to jump to. Weak: an image
   (or a test) may do without some of them */
extern __typeof__(fs_mount_step) fs_mount_step __attribute__((weak));
extern __typeof__(fs_chain_step) fs_chain_step __attribute__((weak));
extern __typeof__(fsw_write_step) fsw_write_step __attribute__((weak));
static int (*const steps[])(void *arg) = { fs_mount_step, fs_chain_step, fsw_write_step };

static int run(uint32_t fn, void *arg)
{
    for (unsigned i = 0; fn && i < sizeof steps / sizeof steps[0]; i++)
        if ((uint32_t)(uintptr_t)steps[i] == fn) return steps[i](arg);
    return -1;
}

static void blk_entry(void *arg)
{
    struct blk_srv *b = (struct blk_srv *)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&b->ep, &m, &tok) != K_OK)
            continue;
        const struct k_task *t = k_caller(tok);
        if (!t || (t->flags & K_TASK_USER)) {    /* never for an app: addresses are taken as they come (M-113) */
            m.w[0] = 0xFFFFFFFFu;
            (void)k_reply(tok, &m);
            continue;
        }
        if (m.w[3] == 2u) {
            m.w[0] = (uint32_t)run(m.w[0], (void *)(uintptr_t)m.w[1]);
            (void)k_reply(tok, &m);
            continue;
        }
        b->more = m.w[4];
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

int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst) { return blk_read_on(b, lba, n, dst, 0); }

int blk_read_on(struct blk_srv *b, uint32_t lba, uint32_t n, void *dst, uint32_t more)
{
    k_msg_t req = { { lba, n, (uint32_t)(uintptr_t)dst, 0, more, 0 } }, rep;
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

int blk_run(struct blk_srv *b, int (*fn)(void *arg), void *arg)
{
    k_msg_t req = { { (uint32_t)(uintptr_t)fn, (uint32_t)(uintptr_t)arg, 0, 2u, 0, 0 } }, rep;
    if (k_call(&b->ep, &req, &rep) != K_OK)
        return -1;
    return (int)rep.w[0];
}
