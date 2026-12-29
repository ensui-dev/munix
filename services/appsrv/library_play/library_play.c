/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Playing from the library's lists. See munix/library_play.h. */
#include "munix/library_play.h"
#include "munix/hooks.h"
#include "munix/libid.h"
#include "munix/pager.h"
#include "munix/port.h"

_Static_assert(sizeof(struct libapp_src) == sizeof(struct player_src), "a list's name");

static const struct library_play_conf *conf;
#define APP (&conf->lib->app)

/* a question of the main loop to the library's task and its answer; each side writes only in its own turn */
enum { NOTHING = 0, ASKED, ANSWERED };
static volatile uint8_t opened;                  /* changes with every list opened (the player's task) */
static struct {
    volatile uint8_t turn;
    uint8_t opened;                              /* the list it is about: places alone are the same in many */
    int at;                                      /* the song's place in the list */
    int depth;                                   /* < 0: not found */
    uint32_t path[LIBRARY_PLAY_DEPTH], id;
    uint32_t kept[LIBRARY_PLAY_WORDS];
} q;
static uint32_t kept[LIBRARY_PLAY_WORDS];        /* [0] 0: none to keep */
static uint8_t over;                             /* the list from before was taken up again, or can't be any more */

int library_play_open(const struct player_src *s, uint32_t *row, uint32_t *total)
{
    struct libapp_src l;
    __builtin_memcpy(&l, s, sizeof l);
    int e = libapp_src_open(APP, &l, row, total);
    opened++;                                    /* after: void is all that was asked before, also while the lists changed */
    return e;
}
int library_play_rows(uint32_t first, unsigned n, struct pg_slot *out) { return libapp_src_rows(APP, first, n, out, player_turn); }
int32_t library_play_request(const struct appsrv_caller *c, const k_msg_t *m)
{
    struct libapp_src l;
    struct player_src s;
    int32_t e = libapp_src(APP, c, m, &l);
    if (e != APP_OK) return e;
    __builtin_memcpy(&s, &l, sizeof s);
    player_open_list(0, &s);
    return e;
}
static struct player_track x;                    /* the main loop's, of a moment: off the stack */
static int last = -1;                            /* the song handed over (follow), of the list `of` */
static uint8_t of;
/* the song has changed: kept and the folder are the old one's until its answer has come */
static int behind(void)
{
    int at = -1;
    uint32_t f;
    return player_listing() && player_now(&at, &f, &x) && !(at == last && of == opened && player_st.folder_id);
}
int library_play_kept(const uint32_t **w)
{
    *w = player_listing() && kept[0] ? kept : 0;
    if (behind()) return -1;
    return player_listing() || over;
}

/* the library's task: kind, 0, u16 row (a hint), then the three identities */
static void answer(void)
{
    if (q.turn != ASKED) return;
    static struct fs_entry d;                    /* off the stack */
    static struct libapp_src s;
    q.depth = libapp_src_folder(APP, (uint32_t)q.at, q.path, LIBRARY_PLAY_DEPTH, &d);
    q.kept[0] = 0;
    if (q.depth >= 0) {
        q.id = pg_folder_id(0, d.cluster);
        if (libapp_src_at(APP, (uint32_t)q.at, &s) == APP_OK) {
            for (int i = 0; i < 2; i++) { q.kept[1 + i] = s.a[i]; q.kept[3 + i] = s.b[i]; q.kept[5 + i] = s.song[i]; }
            q.kept[0] = s.list | (s.row < 0xFFFFu ? s.row : 0xFFFFu) << 16;
        }
    }
    __asm volatile("" ::: "memory");
    q.turn = ANSWERED;
}

/* after a start, once the lists are there: the song of the resume point goes on in the list it played from */
static void again(void)
{
    static uint8_t asked;
    if (over || APP->view->x.cur < 0) return;
    if (asked) { over = !player_adopting(); return; }
    asked = 1;
    const uint32_t *w = conf->before();
    if (!(w[0] & 0xFFu) || !player_count() || player_listing()) return;
    struct player_src p;
    const struct libapp_src l = { .list = (uint8_t)w[0], .row = w[0] >> 16, .a = { w[1], w[2] }, .b = { w[3], w[4] },
                                  .song = { w[5], w[6] } };
    __builtin_memcpy(&p, &l, sizeof p);
    player_adopt_list(&p);
}
/* the folder of the song playing from a list, and the list as it is kept */
static void follow(void)
{
    static uint16_t lists;
    uint32_t f = 0;
    int at = -1;
    if (!player_listing()) { last = -1; kept[0] = 0; again(); return; }
    if (q.turn == ASKED || player_now(&at, &f, &x) <= 0) return;
    if (q.turn == ANSWERED) {
        q.turn = NOTHING;
        if (q.at == at && q.opened == opened && q.depth >= 0) {
            over = 1;
            __builtin_memcpy(kept, q.kept, sizeof kept);
            last = at;
            of = q.opened;
            conf->folder(q.path, (unsigned)q.depth, q.id);
            player_song_folder(at, q.id);
            return;
        }
    }
    if (at == last && of == opened && lists == APP->st.vol[0].c_lists && player_st.folder_id) return;
    lists = APP->st.vol[0].c_lists;              /* (another change meanwhile asks again) */
    last = -1;
    q.at = at;
    q.opened = opened;
    __asm volatile("" ::: "memory");
    q.turn = ASKED;
}
/* what plays, for the mark in the lists: before the page that makes an app read them again */
static void mark(void)
{
    static uint32_t hash, folder;
    uint32_t own, f;
    unsigned n;
    int at, on = player_st.vol == 0 ? player_now(&at, &f, &x) : 0;
    if (on < 0 || (on && x.hash == hash && player_st.folder_id == folder)) return;
    uint64_t id = LIB_ROOT_ID;
    const uint32_t *path = conf->where(&own, &n);
    for (unsigned i = 0; i < n; i++) id = lib_folder_id(id, path[i]);
    id = on ? lib_song_id(id, x.hash) : 0;
    hash = on ? x.hash : 0;
    folder = on ? player_st.folder_id : 0;
    uint32_t k = port_crit_enter();
    APP->now[0] = (uint32_t)id;
    APP->now[1] = (uint32_t)(id >> 32);
    port_crit_exit(k);
}
/* true from the first look at the song on, until its list is taken up or won't be */
#define WAIT_MS 3000u
int library_play_waiting(void)
{
    static uint8_t begun, ended;
    static k_time_t from;
    if (ended) return 0;
    mark();                                      /* (the first page is written before the first status) */
    const uint32_t *w = conf->before();
    unsigned s = APP->st.vol[0].state;
    /* the song of the resume point, which is the list's (mark): so not with another one chosen meanwhile, nor on the
       internal volume. And the index is about to be there, not built for the first time, failed or in a computer */
    if (!over && !player_listing() && (w[0] & 0xFFu) && !player_st.card_out && (APP->now[0] | APP->now[1]) &&
        APP->now[0] == w[5] && APP->now[1] == w[6] && (s == LIB_ST_NONE || s == LIB_ST_OPENING || s == LIB_ST_READY)) {
        if (!begun) from = k_now();
        begun = 1;
        if (k_now() - from <= (k_time_t)WAIT_MS * K_TICKS_PER_MS) return 1;
    }
    ended = begun || over || player_listing();   /* once a start, whatever comes later */
    return 0;
}
static void status(void *ctx)
{
    (void)ctx;
    follow();
    mark();
    player_hold(library_play_waiting());         /* (a song further now would be the folder's, and the list lost) */
}

void library_play_start(const struct library_play_conf *c)
{
    static struct svc_hook hook = { .status = status };
    conf = c;
    c->lib->also = answer;
    hooks_add(&hook);
}
