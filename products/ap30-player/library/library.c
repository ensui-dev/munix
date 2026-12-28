/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's music library: looks through the microSD, keeps the index on the internal volume and plays its lists
   (munix/library_task.h, munix/library_play.h). It works in the USB class's transfer buffers, or in RAM of its own when
   the image has no USB. */
#include "munix/appsrv_browser.h"
#include "munix/coreb_module.h"
#include "munix/hooks.h"
#include "munix/library_play.h"
#include "munix/settings.h"
#include "ap30_player.h"
#include "config.h"
#ifdef CFG_BUF_USBDISK_MSC_BASE
#include "munix/usbdisk.h"
#define WORK usbdisk_buffer()
#else
static uint32_t own[LIBAPP_WORK / 4u] __attribute__((aligned(8)));
static struct lend own_lend = { .p = own, .bytes = sizeof own };
#define WORK (&own_lend)
#endif

static struct library lib;

/* a slow card can hold up the player's reads (measured in ap30emu with simulated breaks): written while a track plays only
   beside one that needs little */
static int load(void)
{
    const struct pl_status *p = ap30_status();
    if (!player_st.out_on || player_st.paused) return LIBRARY_QUIET;
    return p->rate && p->rate <= 48000u && (p->bits <= 16u || p->fmt == FMT_MP3 || p->fmt == FMT_OPUS) ? LIBRARY_LIGHT : LIBRARY_BUSY;
}
static const uint32_t *before(void) { return ap30_settings()->v.res_src; }
_Static_assert(LIBRARY_PLAY_DEPTH <= SET_RES_DEPTH && LIBRARY_PLAY_WORDS == SET_SRC_WORDS, "what the settings keep of a list");

static void start(void)
{
    static struct library_conf conf = { .prio = 5, .load = load, .computer = ap30_computer, .may_change = ap30_may_change };
    static const struct library_play_conf play = { &lib, ap30_playing_where, ap30_playing_folder, before };
    static const struct ap30_lists lists = { library_play_open, library_play_rows, library_play_request, library_play_kept };
    struct brapp *b = ap30_browser();
    conf.home = ap30_internal(&conf.write);
    if (!conf.write) return;                     /* no files are written in this image: apps find no library */
    conf.srv = b->srv;
    conf.card = ap30_card();
    conf.work = WORK;
    if (library_start(&lib, &conf)) { ap30_log("LIBRARY: NO MEMORY"); return; }
    library_chain(&lib, b->more, b->more_ctx);
    brapp_more(b, library_serve, &lib);
    library_play_start(&play);                   /* before the player asks for a list */
    ap30_play_lists(&lists);
}
SVC_PART(library, PART_LATE, start);             /* after the themes: they replace the chain of requests, this goes on with it */
