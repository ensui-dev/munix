/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What apps from the card keep there (munix/appsrv_data.h). Served on the folders' task, which may wait for the card, and in the memory the
   library works in: that is what makes the two take turns at the card's folders. */
#include "munix/app_loader.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_data.h"
#include "munix/hooks.h"
#include "munix/library_task.h"
#include "munix/mapp.h"
#include "ap30_player.h"
#include "ap30_workram.h"

_Static_assert(AP30_WORKRAM_BYTES >= DATASRV_WORK, "the work memory");
struct ram { struct appdata_who who; struct datasrv_held held; struct datasrv srv; struct svc_hook hook; uint8_t over; };      /* not in the base's data: that is full */
_Static_assert(CFG_BUF_AP30_APPDATA_SIZE >= sizeof(struct ram), "its buffer");
#define R ((struct ram *)CFG_BUF_AP30_APPDATA_BASE)
#define data (R->srv)

static void (*before)(void);                     /* the library's task has other short work too */
static void also(void)
{
    if (before) before();
    datasrv_flush(&data);
}
/* switching off, with the music off: the library's task writes it now, or not at all */
static int busy(void *ctx) { return !((struct ram *)ctx)->over && datasrv_waits(&data); }
static void stopping(void *ctx) { ((struct ram *)ctx)->over = 1; }
#if !CFG_LIBRARY_TASK_CARD_BESIDE_MUSIC
static int playing(void) { return player_st.out_on && !player_st.paused; }
#endif

static void starts(const struct app_image *img)
{
    __builtin_memcpy(R->who.id, img->h.id, sizeof R->who.id);
    __builtin_memcpy(R->who.sha, img->h.sha256, sizeof R->who.sha);
    data.yes = 0;
}

static SVC_ONCE void start(void)
{
    __builtin_memset(R, 0, sizeof *R);
    data.write = ap30_card_write();
    if (!data.write) return;
    data.card = ap30_card();
    data.work = ap30_workram();
    data.files = ap30_slot();
    data.who = &R->who;
    data.computer = ap30_computer;
#if !CFG_LIBRARY_TASK_CARD_BESIDE_MUSIC
    data.playing = playing;
#endif
    data.pace = ap30_pace;
    ap30_app_starts = starts;
    data.held = &R->held;
    before = ap30_library()->also;
    ap30_library()->also = also;
    R->hook.ctx = R;
    R->hook.busy = busy;
    R->hook.stopping = stopping;
    hooks_add(&R->hook);
    appsrv_add(ap30_browser()->srv, APP_CAP_DATA, datasrv_serve, &data);
}
SVC_PART(library_data, PART_LATE, start);        /* by its name after the library, whose task writes what had to wait */
