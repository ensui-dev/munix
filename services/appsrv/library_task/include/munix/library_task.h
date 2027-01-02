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

struct library_conf {
    struct appsrv *srv;                          /* told APP_EV_LIBRARY */
    struct fs_vol *card;                         /* what the library is about */
    fsw_write_fn card_write;                     /* its index is kept there, and at home when it can't be; 0: only at home */
    struct fs_vol *home;                         /* where its index is kept, 0: nowhere (LIB_P_HOME) */
    fsw_write_fn write;                          /* to the home, in its device's task (munix/fsw.h). 0: not at all, only with a
                                                    card_write */
    struct lend *work;                           /* LIBAPP_WORK bytes, 8-byte aligned, only while it looks or builds: RAM of
                                                    somebody who can wait for it, or its own */
    uint8_t prio;                                /* below everything that plays or draws */
    int (*playing)(void);                        /* music plays, from wherever: no file is made then */
    struct pace *(*pace)(const struct fs_vol *v);    /* when the index may be written beside it (munix/pace.h), for the device v
                                                    lies on; asked before each write. 0: not while anything plays */
    int (*computer)(void);                       /* a computer reads the card */
    int (*may_change)(const struct k_task *t);   /* t may change what plays and what is kept */
    int (*cant)(unsigned format, uint32_t rate, unsigned ch);    /* munix/libread.h; 0 also while it isn't known yet */
    int (*trouble)(void);                        /* why the card has no volume (struct libapp_ops). 0: "no card" is all we say */
    void (*checker)(struct fsw_checker *c, void *room, uint32_t bytes);      /* (struct libapp_ops.) 0: such a card isn't written to */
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

/* What a firmware on trial wants to know, all since the start; only with the option library-task.times (off by default).
   A look for changes or a reading that something interrupted counts from where it went on; its rests are in it */
struct library_times {                           /* 28 bytes */
    uint32_t ended;                              /* goes up when one of either has ended, also in a failure */
    uint32_t songs;                              /* in the lists then */
    uint32_t look_ms;                            /* the last look that found nothing changed */
    uint32_t read_ms, sort_ms;                   /* the last reading that wrote the lists, and its part from the last song on */
    uint32_t write_ms;                           /* the longest single write to the home */
    uint32_t stack;                              /* bytes of the task's stack that were never used */
};
void library_times(struct library_times *t);     /* from any task; not from an interrupt */

#endif
