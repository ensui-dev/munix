/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library in a firmware: its task, its memory and its place among the services (munix/appsrv_library.h does the
 * work). A firmware fills in a struct library_conf, calls library_start once and hands requests to library_serve; it has
 * none of this when it doesn't name the component.
 */
#ifndef MUNIX_LIBRARY_TASK_H
#define MUNIX_LIBRARY_TASK_H

#include "munix/appsrv_library.h"
#include "munix/kernel.h"
#include "munix/lend.h"

/* What else goes on: writing the index can hold up reads of the same storage */
enum {
    LIBRARY_QUIET = 0,                           /* nothing plays: everything may be written */
    LIBRARY_LIGHT,                               /* something plays that needs little: the index, up to 8 sectors at a time */
    LIBRARY_BUSY,                                /* nothing is written */
};

struct library_conf {
    struct appsrv *srv;                          /* told APP_EV_LIBRARY */
    struct fs_vol *card;                         /* what the library is about: only read */
    struct fs_vol *home;                         /* where its index is kept, 0: nowhere (LIB_P_HOME) */
    fsw_write_fn write;                          /* to the home, in its device's task (munix/fsw.h) */
    struct lend *work;                           /* LIBAPP_WORK bytes, 8-byte aligned, only while it looks or builds: RAM of
                                                    somebody who can wait for it, or its own */
    uint8_t prio;                                /* below everything that plays or draws */
    int (*load)(void);                           /* LIBRARY_* now */
    int (*computer)(void);                       /* a computer reads the card */
    int (*may_change)(const struct k_task *t);   /* t may change what plays and what is kept */
    int (*cant)(unsigned format, uint32_t rate, unsigned ch);    /* munix/libread.h; 0 also while it isn't known yet */
};

struct library {
    struct libapp app;
    const struct library_conf *conf;
    struct k_task task;
    uint32_t sect[LQ_BUFS * 128u] __attribute__((aligned(8)));
    void (*volatile also)(void);                 /* short work with the index (libapp_src_*) in the library's task, every
                                                    0.3 s or more often; later while an update sorts its lists */
    appsrv_fn next;                              /* other requests of the same capability */
    void *next_ctx;
};

/* one library per firmware; conf stays where it is. 0 = ok, -1: `work` is too small */
int library_start(struct library *l, const struct library_conf *conf);
/* before library_start: who answers the requests that aren't LIB_* */
static inline void library_chain(struct library *l, appsrv_fn next, void *ctx) { l->next = next; l->next_ctx = ctx; }
/* an appsrv_fn, ctx = the struct library: in the task that serves APP_CAP_MUSIC */
int32_t library_serve(void *l, const struct appsrv_caller *c, k_msg_t *m);

#endif
