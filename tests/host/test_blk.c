/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The block server (services/storage/blk.c): who may ask, and which functions it runs in the device's task */
#include <setjmp.h>
#include <stdio.h>
#include "munix/blk.h"
#include "munix/fs.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)
static int bad, ran, foreign;
static jmp_buf over;
static struct k_task sys, app = { .flags = K_TASK_USER }, *asks = &sys;
static struct k_task_def srv;
static k_msg_t q;
static int turn;
int fs_mount_step(void *arg) { ran = 1; return *(int *)arg; }
int fsw_write_step(void *arg) { ran = 3; return *(int *)arg; }
#ifndef NO_CHAIN
int fs_chain_step(void *arg) { ran = 2; return *(int *)arg; }
#endif
static int other(void *arg) { (void)arg; foreign++; return 7; }
static int rd(void *c, uint32_t lba, uint32_t n, void *d) { (void)c; (void)d; return lba == 5u && n == 2u ? 0 : -3; }

void k_ep_init(struct k_endpoint *ep) { (void)ep; }
struct k_task *k_task_create(struct k_task *t, const struct k_task_def *d) { srv = *d; return t; }
int k_recv(struct k_endpoint *ep, k_msg_t *m, uint32_t *tok) { (void)ep; if (turn++) longjmp(over, 1); *m = q; *tok = 1; return K_OK; }
int k_reply(uint32_t tok, const k_msg_t *m) { (void)tok; q = *m; return K_OK; }
struct k_task *k_caller(uint32_t tok) { (void)tok; return asks; }
int k_call(struct k_endpoint *ep, const k_msg_t *req, k_msg_t *rep)
{
    (void)ep;
    q = *req;
    turn = 0;
    if (!setjmp(over)) srv.entry(srv.arg);
    *rep = q;
    return K_OK;
}

int main(void)
{
    static struct blk_srv b;
    static uint32_t stack[64];
    static int answer = 42;
    CHECK(!blk_srv_start(&b, stack, 64, 5, rd, 0));
    CHECK(blk_read(&b, 5, 2, stack) == 0 && blk_read(&b, 6, 2, stack) == -3 && b.calls == 2 && b.errors == 1);
    CHECK(blk_write(&b, 5, 2, stack) == -1);     /* no writer */
    CHECK(blk_run(&b, fs_mount_step, &answer) == 42 && ran == 1);
    CHECK(blk_run(&b, fsw_write_step, &answer) == 42 && ran == 3);
    ran = 0;
#ifndef NO_CHAIN
    CHECK(blk_run(&b, fs_chain_step, &answer) == 42 && ran == 2);
#endif
    ran = 0;
    CHECK(blk_run(&b, other, &answer) == -1 && !foreign);
    CHECK(blk_run(&b, 0, &answer) == -1);        /* also where one of the three isn't in the image */
    asks = &app;
    CHECK(blk_run(&b, fs_mount_step, &answer) == -1 && blk_read(&b, 5, 2, stack) == -1 && !ran);
    printf("%s\n", bad ? "BAD" : "BLK OK");
    return bad;
}
