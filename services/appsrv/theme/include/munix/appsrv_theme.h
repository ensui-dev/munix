/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Theme files for apps (munix/svc_theme.h) over the folder browser's service: THM_LIST and THM_READ are served through
 * brapp_more, so they run on the browser's task, over its volumes, inside its busy flag (a card swap waits for them as
 * for any browser request), and borrow its directory buffer and its sector buffer. The list is read once per change of
 * the volumes and kept in the product's memory; its content at start is never read (NOLOAD memory will do).
 */
#ifndef MUNIX_APPSRV_THEME_H
#define MUNIX_APPSRV_THEME_H

#include "munix/appsrv_browser.h"
#include "munix/svc_theme.h"
#include "munix/cfgstore.h"
#include "munix/ui_themefile.h"

struct thmapp_ref {                              /* 28 bytes a theme */
    char name[THM_NAME];
    uint32_t cluster;
    uint16_t len, app_len;
    uint8_t vol, contiguous, pad[2];
};
/* the copy of the chosen theme's file (UI backlog S-9): the whole file, in sectors of the product's that can be read
   without the volumes, for the screens shown while no app runs. A copy cut short by a power loss fails its CRCs */
#define THMAPP_KEEP_SECTORS (UI_THM_MAX / 512u)
struct thmapp_keep {
    struct cfg_io io;                            /* one sector at a time */
    uint32_t lba;                                /* THMAPP_KEEP_SECTORS from here */
    void (*chosen)(char name[THM_NAME]);         /* the setting: the chosen theme's name, zero-filled ("": none) */
    uint32_t *buf;                               /* 512 bytes, the service's own while it copies */
    uint32_t writes, errors;                     /* sectors written; copies given up (read or write failed) */
};
struct thmapp {
    struct thmapp_keep *keep;                    /* NULL: no copy */
    struct brapp *b;
    struct thmapp_ref *ref;
    uint32_t max, n;
    uint32_t gen;                                /* the browser's volume counter the list was read under */
    uint8_t columns, listed;                     /* the frame buffer's order: files for the other are left out */
};

/* after brapp_init: ref = room for max themes (THM_MAX is enough), word-aligned; columns = 1 for a columns-rtl
   frame buffer */
void thmapp_init(struct thmapp *a, struct brapp *b, struct thmapp_ref *ref, uint32_t max, int columns);

/* keep a copy of the chosen theme in k (its fields up to buf set by the product). It is brought up to date when the
   chosen file is read from its start (an app that starts or applies it) and at THMAPP_KEEP; sectors that are right
   already are not written. A chosen theme without a file on the volumes (its card is out) leaves the copy as it is, and
   THM_READ answers from it; THM_LIST lists files only */
void thmapp_keep_in(struct thmapp *a, struct thmapp_keep *k);
/* the request, on APP_CAP_MUSIC, of a task of the system (not an app's) after the setting changed */
#define THMAPP_KEEP 63u
/* the copy, read into buf (UI_THM_MAX bytes, word-aligned) and checked whole: 0 = *t is the theme called name, else -1 */
int thmapp_keep_load(const struct cfg_io *io, uint32_t lba, const char name[THM_NAME], int columns, void *buf,
                     struct ui_thm *t);

#endif
