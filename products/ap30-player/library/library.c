/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's music library: looks through the microSD, keeps the index on that card, or on the internal volume where
   the card can't be written to, and plays its lists (munix/library_task.h, munix/library_play.h). It builds the index in
   the player's work memory, which is also the USB class's transfer buffers (ap30_workram.h). */
#include "munix/appsrv_browser.h"
#include "munix/coreb_module.h"
#include "munix/hooks.h"
#include "munix/library_play.h"
#include "munix/piece.h"
#include "munix/settings.h"
#include "munix/rk_mshc.h"
#include "munix/extsort.h"
#include "ap30_player.h"
#include "ap30_workram.h"
_Static_assert(AP30_WORKRAM_BYTES >= LIBAPP_WORK, "the library's work memory");
#if MSHC_WRITES
_Static_assert(MSHC_WRITE_MAX >= XS_WIDE, "the library writes this many sectors at once");
#endif

_Static_assert((int)PLAYER_CANT_FORMAT == LIB_N_FORMAT && (int)PLAYER_CANT_SOUND == LIB_N_SOUND, "the same reasons");
_Static_assert(AP30_CARD_SILENT == 1 && AP30_CARD_UNKNOWN == 2 && AP30_CARD_NEW == 3, "libapp_ops.trouble");
static struct library lib;
struct library *ap30_library(void) { return &lib; }

static int playing(void) { return player_st.out_on && !player_st.paused; }
static const uint32_t *before(void) { return ap30_settings()->v.res_src; }
_Static_assert(LIBRARY_PLAY_DEPTH <= SET_RES_DEPTH && LIBRARY_PLAY_WORDS == SET_SRC_WORDS, "what the settings keep of a list");

static void checker(struct fsw_checker *c, void *room, uint32_t bytes)
{
    const struct piece *p = piece_load(ap30_slot(), "fswcheck", room, bytes, 3);
    if (!p) return;
    c->start = PIECE_FN(p, 0, int (*)(struct fsw_check *, struct fsw *, struct fs_vol *, uint32_t *, uint32_t));
    c->own = PIECE_FN(p, 1, int (*)(struct fsw_check *, const struct fs_entry *));
    c->step = PIECE_FN(p, 2, int (*)(struct fsw_check *, uint32_t));
}

static void start(void)
{
    static struct library_conf conf = { .prio = 5, .playing = playing, .pace = ap30_pace, .computer = ap30_computer,
                                         .may_change = ap30_may_change, .cant = player_cant, .trouble = ap30_card_trouble, .checker = checker };
    static const struct library_play_conf play = { &lib, ap30_playing_where, ap30_playing_folder, before };
    static const struct ap30_lists lists = { library_play_open, library_play_rows, library_play_request, library_play_kept,
                                             library_play_waiting };
    struct brapp *b = ap30_browser();
    conf.home = ap30_internal(&conf.write);      /* (a writer for one of the two is enough) */
    conf.card_write = ap30_card_write();         /* 0: the index stays on the internal volume */
    if (!conf.write && !conf.card_write) return; /* no files are written in this image: apps find no library */
    conf.srv = b->srv;
    conf.card = ap30_card();
    conf.work = ap30_workram();
    if (library_start(&lib, &conf)) { ap30_log("LIBRARY: NO MEMORY"); return; }
    library_chain(&lib, b->more, b->more_ctx);
    brapp_more(b, library_serve, &lib);
    library_play_start(&play);                   /* before the player asks for a list */
    ap30_play_lists(&lists);
}
SVC_PART(library, PART_LATE, start);             /* after the themes: they replace the chain of requests, this goes on with it */
