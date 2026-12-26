/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The font service for apps (APP_CAP_FONT; munix/svc_font.h, specs ui.md § Text beyond ASCII): FNT_INFO and
 * FNT_GLYPHS over the MUNIX font files (munix/fontfile.h) the system opened: the image's own (D-039: the sizes it
 * has no built-in table for, fixed after boot) and the one found on a volume (F-006, it may come and go). With
 * FNT_ALL in its index an app reads one list, the image's strikes first (a card swap moves none of theirs);
 * without it, the volume's file alone. Its requests read the volume the file is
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
    struct fontfile *img;                        /* the image's own font file; NULL: none */
    struct fontfile *ff;                         /* the volume's; NULL: none */
    uint32_t gen;                                /* FNT_INFO's change counter */
    volatile uint8_t busy;                       /* a request is being served (it may be reading the volume) */
    volatile uint8_t rescan;                     /* look for the font file again before the next request */
    void (*find)(void *ctx);
    void *find_ctx;
};

void fontapp_init(struct fontapp *a, struct appsrv *srv);
/* the image's font file, once, at boot (before the first request, or a request may see it appear) */
void fontapp_set_image(struct fontapp *a, struct fontfile *img);
/* the volume's font file now (NULL: none, e.g. the card it was on is gone). Before closing or replacing the file the service
   reads, call fontapp_set(a, NULL) and wait until fontapp_busy() is 0. */
void fontapp_set(struct fontapp *a, struct fontfile *ff);
int fontapp_busy(const struct fontapp *a);
/* the system's font lookup, run in the server's task (where the volumes' FAT caches may be read): find(ctx) may call
   fontapp_set. fontapp_rescan (from any task, e.g. after a card came back) has it run before the next request. */
void fontapp_finder(struct fontapp *a, void (*find)(void *ctx), void *ctx);
void fontapp_rescan(struct fontapp *a);

#endif
