/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The folder browser for apps (APP_CAP_MUSIC; munix/svc_browser.h, specs services.md § 6) over services/browser:
 * one session, owned by the app that opened a volume's root. Its requests read the card, so this service belongs in
 * its own server and task (munix/appsrv.h). brapp_folder gives the player the session's folder for PL_OPEN.
 */
#ifndef MUNIX_APPSRV_BROWSER_H
#define MUNIX_APPSRV_BROWSER_H

#include "munix/appsrv.h"
#include "munix/browser.h"

struct brapp {
    struct appsrv *srv;
    struct browser br;
    struct k_task *owner;                        /* the session's app, or NULL */
    struct fs_vol *vol[2];                       /* 0 the microSD, 1 the internal user volume (NULL: absent) */
};

void brapp_init(struct brapp *b, struct appsrv *srv, struct fs_vol *microsd, struct fs_vol *internal);
/* the session ends (its app ended, a card was swapped) */
void brapp_reset(struct brapp *b);
/* the folder t's session lists, for player_open; 0 = t has no session */
int brapp_folder(struct brapp *b, const struct k_task *t, struct fs_entry *dir);

#endif
