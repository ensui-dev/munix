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

struct thmapp_ref {                              /* 28 bytes a theme */
    char name[THM_NAME];
    uint32_t cluster;
    uint16_t len, app_len;
    uint8_t vol, contiguous, pad[2];
};
struct thmapp {
    struct brapp *b;
    struct thmapp_ref *ref;
    uint32_t max, n;
    uint32_t gen;                                /* the browser's volume counter the list was read under */
    uint8_t columns, listed;                     /* the frame buffer's order: files for the other are left out */
};

/* after brapp_init: ref = room for max themes (THM_MAX is enough), word-aligned; columns = 1 for a columns-rtl
   frame buffer */
void thmapp_init(struct thmapp *a, struct brapp *b, struct thmapp_ref *ref, uint32_t max, int columns);

#endif
