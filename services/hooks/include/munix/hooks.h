/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Hooks into a firmware's main loop. A service adds a struct svc_hook before the loop starts; the loop calls the
 * hooks_* functions and names no service. A service that isn't in the image leaves nothing behind.
 *
 * Every function is called in the loop's own task and holds up everything else in it: keep them short, no card or flash
 * access; signal a task of your own instead. They are called in the order they were added.
 */
#ifndef MUNIX_HOOKS_H
#define MUNIX_HOOKS_H

#include <stdint.h>

struct svc_hook {
    void (*tick)(void *ctx, uint32_t t_ms);      /* about every every_ms; any of the functions may be NULL */
    void (*status)(void *ctx);                   /* the status pages are about to be written */
    void (*stopping)(void *ctx);                 /* once, before the firmware switches off: start nothing new */
    int (*busy)(void *ctx);                      /* before stopping(), shortly, and after it: nonzero while a write must still finish */
    void (*keep)(void *ctx);                     /* after stopping() and the settings: write what has to last, here and now */
    void (*setting)(void *ctx, uint16_t key);    /* a setting changed; in the task that changed it: signal your own */
    void (*card)(void *ctx, int in);             /* 0: the memory card went; whoever keeps places on it (sectors, not
                                                    files of munix/fs.h) uses none of them once this returns.
                                                    1: its volume can be read. In the task that noticed */
    void (*off)(void *ctx);                      /* the very last thing before the power goes or the device restarts */
    void *ctx;
    uint16_t every_ms;                           /* 0: at every round of the loop */
    /* the service leaves these 0 */
    uint8_t on;
    uint32_t last_ms;
    struct svc_hook *next;
};

void hooks_add(struct svc_hook *h);              /* before the loop; a second time does nothing */
void hooks_run(uint32_t t_ms);                   /* the ticks that are due */
void hooks_status(void);
void hooks_stopping(void);                       /* however often it is called, each service hears it once */
int hooks_busy(void);                            /* wait for 0, up to a limit of the firmware's own, then switch off */
void hooks_setting(uint16_t key);                /* from the settings' "changed" callback */
void hooks_keep(void);
void hooks_card(int in);
void hooks_off(void);                            /* system_power_off()'s before_restart */

/*
 * A part that starts itself. SVC_PART(name, stage, start) in one of its files is all it takes: when the component is in
 * the image, parts_start(stage) calls start(); when it isn't, nothing of it is left and no other file names it. The
 * firmware calls parts_start() once for each stage, in its main task. Order within a stage: by name.
 */
enum { PART_EARLY = 0,                           /* the settings can be read; before the first picture */
       PART_READY,                               /* storage and services run; before the first app */
       PART_LATE };                              /* the same, for parts that build on another part */
struct svc_part { void (*start)(void); uint32_t stage; };
/* before such a function's type: it runs once, at the start, so it may lie in front of the code that is watched
   (soc/rknanod/ld/sections.ld) */
#define SVC_ONCE __attribute__((section(".text.part_start")))
#define SVC_PART(name, stage, fn) \
    static const struct svc_part svc_part_##name __attribute__((used, section(".munix_part." #name))) = \
        { fn, stage }
void parts_start(unsigned stage);

#endif
