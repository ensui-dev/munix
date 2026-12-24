/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The font service for apps (APP_CAP_FONT; munix/svc_font.h, specs ui.md § Text beyond ASCII): FNT_INFO and
 * FNT_GLYPHS over a MUNIX font file (munix/fontfile.h) the system opened. Its requests read the volume the file is
 * on, so the service belongs in its own server and task (munix/appsrv.h). The system tells it when the font set
 * changes (fontapp_set: a file found, a card swapped), which bumps the change counter apps see.
 */
#ifndef MUNIX_APPSRV_FONT_H
#define MUNIX_APPSRV_FONT_H

#include "munix/appsrv.h"
#include "munix/fontfile.h"
#include "munix/svc_font.h"

struct fontapp {
    struct appsrv *srv;
    struct fontfile *ff;                         /* NULL: no font file */
    uint32_t gen;                                /* FNT_INFO's change counter */
    volatile uint8_t busy;                       /* a request is being served (it may be reading the volume) */
    volatile uint8_t rescan;                     /* look for the font file again before the next request */
    void (*find)(void *ctx);
    void *find_ctx;
};

void fontapp_init(struct fontapp *a, struct appsrv *srv);
/* the font file now (NULL: none, e.g. the card it was on is gone). Before closing or replacing the file the service
   reads, call fontapp_set(a, NULL) and wait until fontapp_busy() is 0. */
void fontapp_set(struct fontapp *a, struct fontfile *ff);
int fontapp_busy(const struct fontapp *a);
/* the system's font lookup, run in the server's task (where the volumes' FAT caches may be read): find(ctx) may call
   fontapp_set. fontapp_rescan (from any task, e.g. after a card came back) has it run before the next request. */
void fontapp_finder(struct fontapp *a, void (*find)(void *ctx), void *ctx);
void fontapp_rescan(struct fontapp *a);

#endif
