/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The display for apps (APP_CAP_DISPLAY; munix/app.h, specs services.md § 3) over the display service: the window
 * calls of ABI 1.0 (drawn into the frame buffer, clipped to the app's window, flushed), and for the fullscreen app
 * the frame-buffer lease with its display page (the flush counters mirrored from the display, the shared UI tables).
 * The system never draws over a live lease; dispapp_revoke takes the screen back (a crash, the kill chord, recovery).
 */
#ifndef MUNIX_APPSRV_DISP_H
#define MUNIX_APPSRV_DISP_H

#include "munix/appsrv.h"
#include "munix/app.h"

struct dispapp {
    struct appsrv *srv;
    int win_x, win_y, win_w, win_h;              /* the front app's window, in screen pixels */
    struct k_task *may_lease;                    /* the fullscreen front app, or NULL */
    struct k_task *holder;                       /* holds the lease, or NULL */
    uint32_t format, board_id;
    uint8_t held, held_dirty;                    /* the screen is off: flushes are taken but not sent */
    uint8_t went_off, fresh;                     /* off since the last flush; leased, but nothing flushed yet */
    void (*spare)(void);                         /* may be NULL: the app has released the dark screen, and nobody draws:
                                                    its buffer can go (disp_lend()); called in the server's task */
    struct app_display_page page;
    uint32_t draws, flushes;
};

void dispapp_init(struct dispapp *d, struct appsrv *srv, uint32_t format, uint32_t board_id, uint32_t tables_id,
                  const void *tables);
/* at each launch: the new front app's window, and whether it may lease (fullscreen) */
void dispapp_window(struct dispapp *d, int x, int y, int w, int h, struct k_task *may_lease);
/* the system takes the screen back: the lease ends and the app is told (APP_EV_LEASE) */
void dispapp_revoke(struct dispapp *d);
/* the screen goes off (1) or comes back (0; the power manager's display_hold): while held, an app's flushes return
   at once and send nothing (the panel sleeps or is dark); on release the whole screen is sent once if any came */
void dispapp_hold(struct dispapp *d, int hold);
/* the screen is on again and its buffer is back (disp_back()): the app that released it is told to lease (APP_EV_LEASE) */
void dispapp_again(struct dispapp *d);
/* 1: what shows is the app's picture of now; 0: its first one after the buffer was lent is still to come (the light can
   wait for it, but not for ever) */
int dispapp_drawn(const struct dispapp *d);

#endif
