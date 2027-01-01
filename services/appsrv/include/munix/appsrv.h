/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The app server (specs services.md § 1-2, D-031): the services apps reach through their capabilities, several on
 * one endpoint and one task. Each capability slot is granted with a badge (slot + 1, munix/ksys.h), so every request
 * says which service it is for and an app reaches only what it was granted. A service is a handler added for its
 * slot by its own component (services/appsrv/display, input, player, browser, settings, system); an image links the
 * ones it offers. Services that block for long (the browser reads the card) run in a second server with its own
 * task, so they never hold up a flush.
 */
#ifndef MUNIX_APPSRV_H
#define MUNIX_APPSRV_H

#include <stdint.h>
#include "munix/kernel.h"
#include "munix/sysno.h"

struct appsrv;
struct appsrv_caller {
    struct appsrv *srv;
    struct k_task *task;                         /* the calling task (an app, or a privileged task of the system) */
    uint32_t tok;
};
/* a service: the request (badge removed from w[0]) in m, the reply into m; returns the status (APP_OK / SYS_E*) */
typedef int32_t (*appsrv_fn)(void *ctx, const struct appsrv_caller *c, k_msg_t *m);

struct appsrv {
    struct k_endpoint ep;
    appsrv_fn fn[SYS_CAPS];
    void *ctx[SYS_CAPS];
    uint32_t perm[SYS_CAPS];                     /* the permission bit each served slot needs */
    struct k_task *front;                        /* the front app: display and input serve only it */
    uint32_t events;                             /* APP_EV_* the app granted last may get */
    uint32_t calls, refused;
    volatile uint8_t busy;                       /* a request is being served, also when its app was stopped meanwhile */
};

void appsrv_init(struct appsrv *s);
/* serve capability slot cap (= permission bit cap, munix/mapp.h) with fn */
void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx);
/* grant app every slot this server serves that perms allows; returns the permission bits granted */
uint32_t appsrv_grant(struct appsrv *s, struct k_task *app, uint32_t perms);
void appsrv_set_front(struct appsrv *s, struct k_task *t);
/* wake the front app with sys_wait bits (APP_EV_*): news of the player, the system or the library only if its
   permissions let it ask for them */
void appsrv_signal(const struct appsrv *s, uint32_t bits);
/* one request; the server task's body calls it, and so can a privileged task of the system directly (badge in w0) */
int32_t appsrv_dispatch(struct appsrv *s, const struct appsrv_caller *c, k_msg_t *m);
/* the server task: k_task_def.arg = struct appsrv * */
void appsrv_task(void *arg);

/* for handlers: 1 if [p, p + n) is the caller's to give (an app's: inside its region). Such memory is checked and used
   within one request, never kept. What a decision rests on (lengths, indexes, names, ids) is copied first, and nothing
   written there is read back: a transfer may change it meanwhile */
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n);
int appsrv_is_front(const struct appsrv_caller *c);

#endif
