/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/appsrv/library_play/library_play.c, driven by tools/tests/test_library_play_host.py, with the
 * player, the library and the hooks played by this file: which folder and which list are handed over when songs and lists
 * change between the question, its answer and the main loop's next look; and, with an argument, how the wait for the list
 * from before a restart ends (once a start, so a process for each). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/hooks.h"
#include "munix/libid.h"
#include "munix/library_play.h"
#include "munix/pager.h"

static const char *what = "";
#define CHECK(c) do { if (!(c)) { printf("line %d: %s (%s)\n", __LINE__, #c, what); exit(1); } } while (0)

/* ---- the player: a list `open_list` (0: a folder), the song in place `at` ---- */
struct player_stats player_st;
volatile uint32_t player_tracks_seq;
static int at, listing, adopted, adopting, silent;
static k_time_t now;
k_time_t k_now(void) { return now; }
int player_listing(void) { return listing; }
int player_head(int *t, uint32_t *frame) { *t = at; if (frame) *frame = 0; return !silent; }
int player_track(int t, struct player_track *x) { memset(x, 0, sizeof *x); x->hash = 100u + (uint32_t)t; return 0; }
int player_base(void) { return 0; }
int player_count(void) { return 5; }
int player_turn(void) { return 0; }
static int hold;
void player_hold(int on) { hold = on; }
int player_adopting(void) { return adopting; }
static struct libapp_src took;                   /* what was to be adopted */
void player_adopt_list(const struct player_src *s) { memcpy(&took, s, sizeof took); adopted++; adopting = 1; }
static int chosen;
int player_chosen(void) { return chosen; }
void player_open_list(unsigned v, const struct player_src *s) { (void)v; (void)s; }
static int song_at = -1;
void player_song_folder(int place, uint32_t id) { song_at = place; player_st.folder_id = id; }

/* ---- the library: list n's song in row r lies in folder n * 100 + r ---- */
static int list_now, lost;
static void (*during)(void);                     /* what other tasks do while a list is being opened */
int32_t libapp_src_open(struct libapp *la, const struct libapp_src *s, uint32_t *row, uint32_t *total, int (*turn)(void))
{
    (void)turn;
    (void)la;
    if (during) during();
    list_now = (int)s->a[0]; *row = s->row; *total = 50;
    return APP_OK;
}
int libapp_src_rows(struct libapp *la, uint32_t f, unsigned n, struct pg_slot *o, int (*t)(void)) { (void)la; (void)f; (void)n; (void)o; (void)t; return 0; }
int32_t libapp_src(struct libapp *la, const struct appsrv_caller *c, const k_msg_t *m, struct libapp_src *s) { (void)la; (void)c; (void)m; (void)s; return APP_OK; }
int32_t libapp_src_at(struct libapp *la, uint32_t row, struct libapp_src *s)
{
    (void)la;
    *s = (struct libapp_src){ .list = 3, .row = row, .a = { (uint32_t)list_now, 0 }, .song = { row, 0 } };
    return APP_OK;
}
int libapp_src_folder(struct libapp *la, uint32_t row, uint32_t *path, uint32_t max, struct fs_entry *dir)
{
    (void)la; (void)max;
    if (lost) return -1;
    path[0] = 7; path[1] = (uint32_t)list_now * 100u + row;
    dir->cluster = path[1];
    return 2;
}

static struct svc_hook *hook;
void hooks_add(struct svc_hook *h) { hook = h; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t k) { (void)k; }

static uint32_t folder, folder_id, folders;
static void on_folder(const uint32_t *path, unsigned depth, uint32_t id)
{
    CHECK(depth == 2 && path[0] == 7 && id == pg_folder_id(0, path[1]));
    folder = path[1]; folder_id = id; folders++;
}
static unsigned deep;
static const uint32_t *where(uint32_t *own, unsigned *depth) { *own = 9; *depth = deep; return own; }
static uint32_t stored[LIBRARY_PLAY_WORDS];
static const uint32_t *before(void) { return stored; }

static struct library lib;
static struct libapp_view view;
static void open_list(int n, int row)            /* what the player does when a list is started */
{
    union { struct libapp_src l; struct player_src p; } s = { .l = { .list = 3, .a = { (uint32_t)n, 0 }, .row = (uint32_t)row } };
    uint32_t r, t;
    CHECK(library_play_open(&s.p, &r, &t) == APP_OK && (int)r == row);
    listing = 1; at = row; player_st.folder_id = 0;
}
static void loop(void) { hook->status(hook->ctx); }
static void task(void) { lib.also(); }
static void asked(void) { loop(); task(); }      /* answered, and not looked at yet */
static void settled(int n, int row)
{
    const uint32_t *w;
    CHECK(folder == (uint32_t)(n * 100 + row) && song_at == row && player_st.folder_id == folder_id);
    CHECK(library_play_kept(&w) == 1 && w && (w[0] & 255u) == 3 && w[0] >> 16 == (uint32_t)row && w[1] == (uint32_t)n && w[5] == (uint32_t)row);
}
static int known(void) { const uint32_t *w; return library_play_kept(&w); }
static void rest(void) { for (int i = 0; i < 4; i++) { loop(); task(); } }

/* ---- the wait for the list from before a restart */
static void ms(uint32_t n) { now += (k_time_t)n * K_TICKS_PER_MS; }
static int waits(void) { loop(); int w = library_play_waiting(); CHECK(hold == w); return w; }
static void state(int s) { lib.app.st.vol[0].state = (uint8_t)s; view.x.cur = s == LIB_ST_READY ? 0 : -1; }
static void never_again(void)
{
    static const uint8_t all[] = { LIB_ST_NONE, LIB_ST_OPENING, LIB_ST_FIRST, LIB_ST_READY };
    player_st.card_out = 0; player_st.vol = 0; at = 2; deep = 0; silent = listing = 0;
    for (unsigned i = 0; i < 8; i++) { state(all[i % 4u]); ms(5); CHECK(!waits()); }
}
static uint64_t song_id(int place) { return lib_song_id(LIB_ROOT_ID, 100u + (uint32_t)place); }
/* the list kept is asked for with the song in this place, for the n-th time */
static void taken(int n, int place)
{
    CHECK(adopted == n && adopting && took.list == 3 && took.row == 14 && took.a[0] == 1);
    CHECK(took.song[0] == (uint32_t)song_id(place) && took.song[1] == (uint32_t)(song_id(place) >> 32));
}
/* what is stored meanwhile: the list as it was, with the song in this place (and stored, as the main loop does) */
static void stays(int place)
{
    const uint32_t *w = 0;
    CHECK(library_play_kept(&w) == 1 && w && w[0] == (3u | 14u << 16) && w[1] == 1);
    CHECK(w[5] == (uint32_t)song_id(place) && w[6] == (uint32_t)(song_id(place) >> 32));
    memcpy(stored, w, sizeof stored);
}
/* reading the card takes longer than the wait: what becomes of the list when it is there at last */
static void later(const char *how)
{
    const uint32_t *w;
    state(LIB_ST_FIRST);
    for (int i = 0; i < 40; i++) { ms(500); CHECK(!waits() && !adopted); stays(2); }
    if (!strcmp(how, "later: opened something")) {
        chosen = 1; CHECK(library_play_kept(&w) == 0);           /* nothing until the next look */
        loop(); CHECK(library_play_kept(&w) == 1 && !w);
        state(LIB_ST_READY); rest(); CHECK(!adopted && library_play_kept(&w) == 1 && !w);
        return;
    }
    if (!strcmp(how, "later: opened at that moment")) {
        state(LIB_ST_READY); loop(); taken(1, 2);
        chosen = 1; adopting = 0; rest(); CHECK(adopted == 1 && library_play_kept(&w) == 1 && !w);
        return;
    }
    if (!strcmp(how, "later: another card")) {
        player_st.card_swaps = 1; at = 4; loop(); CHECK(library_play_kept(&w) == 0);
        state(LIB_ST_READY); loop(); taken(1, 2);        /* the very song or none */
        adopting = 0; rest(); CHECK(adopted == 1 && library_play_kept(&w) == 1 && !w);
        return;
    }
    if (strcmp(how, "later: the same song")) { at = 4; stays(4); loop(); stays(4); }
    state(LIB_ST_READY);
    loop(); taken(1, at);
    rest(); CHECK(adopted == 1); stays(at);                             /* it still waits for its moment */
    if (!strcmp(how, "later: changed at that moment")) {
        at = 1; adopting = 0; loop(); loop(); taken(2, 1);
    }
    if (!strcmp(how, "later: not in the list")) {
        adopting = 0; rest(); CHECK(adopted == 1 && library_play_kept(&w) == 1 && !w);
        at = 3; rest(); CHECK(adopted == 1);
        return;
    }
    list_now = 1; listing = 1; adopting = 0; player_st.folder_id = 0;
    rest(); CHECK(library_play_kept(&w) == 1 && w && w[1] == 1);
}
static void waiting(const char *how)
{
    const uint32_t *w;
    uint64_t id = song_id(2);
    what = how;
    at = 2;
    now = 77;
    stored[0] = 3 | 14u << 16; stored[1] = 1; stored[5] = (uint32_t)id; stored[6] = (uint32_t)(id >> 32);
    state(LIB_ST_NONE);
    if (!strcmp(how, "no list kept")) { stored[0] = 0; never_again(); return; }
    if (!strcmp(how, "nothing plays")) { silent = 1; for (int i = 0; i < 9; i++) { ms(500); CHECK(!waits()); } return; }
    if (!strcmp(how, "internal volume")) { player_st.vol = 1; state(LIB_ST_OPENING); CHECK(!waits()); return; }
    if (!strcmp(how, "something opened")) { chosen = 1; state(LIB_ST_OPENING); CHECK(!waits()); return; }
    if (!strcmp(how, "another song, known late")) {
        silent = 1; at = 3; state(LIB_ST_FIRST); CHECK(!waits());
        view.x.cur = 0; silent = 0; loop(); rest();
        CHECK(!adopted && library_play_kept(&w) == 1 && !w);
        return;
    }
    if (!strncmp(how, "later", 5)) { later(how); return; }
    if (!strcmp(how, "the list is of another song")) {                     /* an older firmware moved only the song on */
        stored[5]++; state(LIB_ST_OPENING); CHECK(!waits());
        state(LIB_ST_READY); rest(); CHECK(!adopted && library_play_kept(&w) == 1 && !w);
        return;
    }
    CHECK(library_play_waiting());               /* the first page: before the main loop's first round */
    CHECK(waits()); ms(100);
    if (!strcmp(how, "pulled before it opens")) { player_st.card_out = 1; CHECK(!waits()); never_again(); return; }
    state(LIB_ST_OPENING);
    CHECK(waits()); ms(100); CHECK(waits());
    if (!strcmp(how, "fails")) { state(LIB_ST_FAILED); CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "built for the first time")) { state(LIB_ST_FIRST); CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "no music")) { state(LIB_ST_EMPTY); CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "a computer")) { state(LIB_ST_USB); CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "pulled while it opens")) { player_st.card_out = 1; CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "another song")) { at = 3; CHECK(waits()); }           /* the first one ended */
    if (!strcmp(how, "another folder")) { chosen = 1; deep = 1; player_st.folder_id = 5; CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "a list chosen")) { listing = 1; CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "hangs")) { ms(2800); CHECK(waits()); ms(1); CHECK(!waits()); never_again(); return; }
    state(LIB_ST_READY);
    CHECK(waits()); taken(1, at); ms(20); CHECK(waits());                /* the player waits for a moment to take it */
    if (!strcmp(how, "not in the list")) { adopting = 0; CHECK(!waits()); never_again(); return; }
    if (!strcmp(how, "never taken")) { ms(2780); CHECK(waits()); ms(1); CHECK(!waits()); never_again(); return; }
    CHECK(!strcmp(how, "taken up") || !strcmp(how, "another song"));
    listing = 1; adopting = 0;
    CHECK(!waits()); never_again();
}

int main(int argc, char **argv)
{
    static const struct library_play_conf conf = { &lib, where, on_folder, before };
    const uint32_t *w;
    lib.app.view = &view;
    view.x.cur = 0;
    library_play_start(&conf);
    if (argc > 1) { waiting(argv[1]); puts("ok"); return 0; }
    what = "a folder plays";
    rest();
    CHECK(!folders && library_play_kept(&w) == 1 && !w);

    what = "one list";
    open_list(1, 0); rest(); settled(1, 0);
    uint32_t n = folders;
    rest();
    CHECK(folders == n);                         /* once a song */
    at = 1; rest(); settled(1, 1);

    /* a second list whose song has the same place, started at every point of the first one's question */
    for (int row = 0; row < 3; row++)
        for (int point = 0; point < 6; point++) {
            what = "another list, the same place";
            open_list(4, row);
            for (int i = 0; i < point; i++) { if (i & 1) task(); else loop(); }
            open_list(5, row);
            uint32_t was = folders;
            loop();
            CHECK(folders == was);               /* the answer about list 4 is not taken for list 5 */
            rest(); settled(5, row);
        }
    for (int row = 0; row < 3; row++) {
        what = "asked and answered while the other list is opened";
        open_list(4, row);
        during = asked; open_list(5, row); during = 0;
        uint32_t was = folders;
        loop();
        CHECK(folders == was);
        rest(); settled(5, row);
    }
    /* the player still shows the folder's id of before */
    what = "another list, the id kept";
    open_list(1, 2); rest(); settled(1, 2);
    { uint32_t id = player_st.folder_id; open_list(2, 2); player_st.folder_id = id; }
    rest(); settled(2, 2);

    /* what is stored for the next start is of one song: nothing until the answer about the one that plays was looked at */
    what = "nothing to store in between";
    open_list(8, 0); rest(); settled(8, 0);
    CHECK(known() == 1);
    at = 1; player_st.folder_id = 0; CHECK(known() == -1);
    loop(); CHECK(known() == -1);
    task(); CHECK(known() == -1);
    loop(); CHECK(known() == 1); settled(8, 1);
    for (int i = 0; i < 9; i++) {                /* songs that change before their answer: still nothing of two */
        at = 2 + i % 3; player_st.folder_id = 0; CHECK(known() == -1);
        loop(); CHECK(known() == -1); task();
    }
    rest(); settled(8, at);
    open_list(9, at); CHECK(known() == -1); rest(); settled(9, at);        /* the same place in another list */
    silent = 1; CHECK(known() == 1); silent = 0;
    listing = 0; at = 3; CHECK(known() == 1);    /* a folder: as ever */
    listing = 1;

    what = "the song changes before the answer is looked at";
    open_list(6, 0); loop(); task(); at = 1; loop();
    CHECK(folder != 600 && folder != 601);
    rest(); settled(6, 1);

    what = "not found, then found";
    n = folders; lost = 1; open_list(7, 0); rest();
    CHECK(folders == n);
    lost = 0; rest(); settled(7, 0);

    what = "back to a folder";
    listing = 0; rest();
    CHECK(library_play_kept(&w) == 1 && !w && !adopted);
    puts("ok");
    return 0;
}
