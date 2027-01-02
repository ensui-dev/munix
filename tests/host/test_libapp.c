/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's service (services/appsrv/library) on the host, driven by tools/tests/test_libapp_host.py: test_libapp KIND
 * CARD SONGS HOME. The library's task is this program; the browser's task answers in the middle of its card reads and naps. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appsrv_library.h"
#include "munix/pager.h"

uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t k) { (void)k; }
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n) { (void)c; (void)n; return p != 0; }
#define CHECK(c) do { if (!(c)) { printf("line %d: %s (case %s, %ld)\n", __LINE__, #c, what, nth); exit(1); } } while (0)
static const char *what = "";
static long nth;
static uint8_t *img, *hd, *clean;                /* the card, only read; the player's internal volume, as it is and as it was */
static size_t img_n, hd_n;
static struct fs_vol vol, home;
static struct libapp la;
static struct libapp_view view;
static uint32_t rbuf[LQ_BUFS * 128], now;
static const struct fs_vol *turn_of;             /* the volume the write is to go to */
static uint64_t work_ram[LIBAPP_WORK / 8u + 1u];
static volatile uint8_t *stop_byte;
static int made, making, lent, computer, playing, may_any, allowed = 1, soon, has_turn, given, nested, asks, asked, writes, naps_paused;
static long ops, usb_at, out_at;
static unsigned events;
static void other_task(void);
#ifdef WITH_FAVS
static void favs_nap(void);
static void favs_read(void);
#else
static void favs_nap(void) { }
static void favs_read(void) { }
#endif

static void happens(void)                        /* something from outside, at a card access */
{
    ops++;
    if (ops == usb_at) { making = !made; computer = 1; if (stop_byte) *stop_byte = 1; }
    if (ops == out_at) { vol.gen += 2; vol.clusters = 0; }
    other_task();
}
static uint32_t lost;                            /* a sector of the card that can't be read, 0 none */
static uint32_t seen[400];                       /* where the card was read, while nseen >= 0 */
static int nseen = -1;
static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lost && !nested && lost - lba < n) return -1;
    if (nseen >= 0 && nseen < 400 && !nested) seen[nseen++] = lba;
    CHECK(n && ((size_t)lba + n) * 512u <= img_n);
    if (!nested) happens();
    if (!vol.clusters && ops >= out_at && out_at) return -1;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int h_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    favs_read();
    (void)c;
    CHECK(n && ((size_t)lba + n) * 512u <= hd_n);
    if (!nested) happens();
    memcpy(b, hd + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int card, card_bad, home_bad, homeshut, card_writes;   /* the index belongs on the card; each refuses to be written to */
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    CHECK(!nested && lba && ((size_t)lba + n) * 512u <= hd_n);
    if (home_bad) return -1;
    CHECK(!computer || (lent && (making || ops <= usb_at + 1)));     /* (the computer waits for the RAM; making the file goes on) */
    CHECK(has_turn == 1 && turn_of == &home);    /* (one write a turn) */
    has_turn = 2;
    now++;
    if (n == 1u && *(const uint32_t *)b == 0x494C584Du) made = 1;       /* the mark: the file is ready */
    writes++;
    memcpy(hd + (size_t)lba * 512u, b, n * 512u);
    happens();
    return 0;
}

static int c_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    CHECK(!nested && lba > vol.start && ((size_t)lba + n) * 512u <= img_n);
    CHECK(!computer || (lent && (making || ops <= usb_at + 1)));
    CHECK(has_turn == 1 && turn_of == &vol);
    has_turn = 2;
    if (!vol.clusters || card_bad) return -1;    /* (pulled out, or another by now: the device's task refuses) */
    now++;
    if (n == 1u && *(const uint32_t *)b == 0x494C584Du) made = 1;
    card_writes++;
    memcpy(img + (size_t)lba * 512u, b, n * 512u);
    happens();
    return 0;
}

static void *o_take(volatile uint8_t *stop)
{
    CHECK(!lent);
    if (computer) return 0;
    lent = 1;
    *stop = 0;
    stop_byte = stop;
    memset(work_ram, 0xA5, LIBAPP_WORK);
    work_ram[LIBAPP_WORK / 8u] = 0x1122334455667788u;
    return work_ram;
}
static void o_give(void) { CHECK(!has_turn && lent && work_ram[LIBAPP_WORK / 8u] == 0x1122334455667788u); lent = 0; stop_byte = 0; memset(work_ram, 0x5A, LIBAPP_WORK); }
static void o_nap(uint32_t ms)
{
    favs_nap();
    now += ms;
    CHECK(!has_turn);                            /* (the player couldn't fill its buffers) */
    CHECK(!nested);                              /* (the browser's task would wait for ever: this test asks only when it needn't) */
    if (la.st.vol[0].busy == LIB_B_PAUSE && ++naps_paused == 40) playing = 0;
    other_task();
}
static int o_computer(void) { return computer; }
static int o_may_create(void) { return playing ? LIBAPP_NO : LIBAPP_GO; }
static int o_may_write(void)                     /* soon: so often "in a moment" before each turn */
{
    static int asked_for;
    CHECK(!has_turn && lent);
    turn_of = la.f.v;
    if (playing && !may_any) return LIBAPP_NO;
    if (playing && asked_for++ < soon) return LIBAPP_SOON;
    asked_for = 0;
    has_turn = 1;
    given++;
    return LIBAPP_GO;
}
static void o_each(void *w, int begin) { CHECK(lent && (begin ? !has_turn : has_turn)); has_turn = begin; turn_of = ((const struct fsw *)w)->v; }
static void o_wrote(void) { CHECK(has_turn); has_turn = 0; }
static int no_flac;
static int o_cant(unsigned format, uint32_t rate, unsigned ch) { return format > 6u || (no_flac && format == 2u) ? LIB_N_FORMAT : (rate && rate != 44100u) || ch > 2u ? LIB_N_SOUND : 0; }
static int o_change(const struct k_task *t) { (void)t; return allowed; }
static void o_changed(void)
{
    events++;
    const struct lib_vol *v = &la.st.vol[0];     /* what svc_library.h promises: busy only with these two */
    CHECK(!v->busy || v->state == LIB_ST_FIRST || v->state == LIB_ST_READY);
}
static uint32_t alsos;
static void o_also(void) { alsos++; CHECK(!la.taken); }     /* it may lock the index itself */
static int no_volume;                            /* why there is none */
static int o_trouble(void) { CHECK(!vol.clusters && !la.taken); return no_volume; }
static int no_checker;                           /* its code could not be read */
static void o_checker(struct fsw_checker *c, void *room, uint32_t n) { CHECK(n >= FSW_CHECKER_ROOM); memset(room, 0xA5, n); if (!no_checker) *c = (struct fsw_checker)FSW_CHECKER; }
static const struct libapp_ops lops = { o_take, o_give, o_nap, o_computer, o_may_create, o_each, o_may_write, o_wrote, o_change, o_cant, o_changed, o_also, o_trouble, o_checker };

static struct k_task me;
static k_msg_t m;
static int32_t ask(uint32_t r, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    struct appsrv_caller who = { 0, &me, 0 };
    m = (k_msg_t){ { r, a, b, c, d, 0 } };
    int32_t e = libapp_serve(&la, &who, &m);
    CHECK(!la.taken);
    return e;
}
#define P(x) ((uint32_t)(uintptr_t)(x))
static struct lib_list l;
static struct lib_row rows[LIB_ROWS + 1];
static uint32_t id[2];
static uint32_t letters[LIB_LETTERS_N];

/* the whole list, consistent: every row is found again, and the songs are as many as the status says */
static uint32_t whole(unsigned kind, uint32_t a)
{
    uint32_t n = 0, len = 0;
    l = (struct lib_list){ (uint8_t)kind, 0, la.st.vol[0].c_lists, a, 0 };
    do {
        CHECK(ask(LIB_LIST, P(&l), n, P(rows), sizeof(struct lib_row) * LIB_ROWS) == APP_OK && m.w[1] <= LIB_ROWS);
        uint32_t got = m.w[1];
        len = m.w[2];
        if (got) {
            id[0] = rows[got - 1u].id[0];
            id[1] = rows[got - 1u].id[1];
            CHECK(ask(LIB_FIND, P(&l), P(id), 0, 0) == APP_OK && m.w[1] == n + got - 1u);
        }
        n += got;
        if (!got) break;
    } while (n < len);
    CHECK(n == len);
    return len;
}
static void other_task(void)
{
    if (nested || la.taken || ++asks % 7) return;
    nested = 1;
    const k_msg_t m0 = m;                        /* (it asks in the middle of another question) */
    const struct lib_list l0 = l;
    static struct lib_row r0[LIB_ROWS + 1];
    memcpy(r0, rows, sizeof r0);
    asked++;
    const struct lib_vol *v = &la.st.vol[0];
    CHECK(!(la.st.seq & 1u));
    l = (struct lib_list){ LIB_L_SONGS, 0, v->c_lists, 0, 0 };
    int32_t e = ask(LIB_LIST, P(&l), (uint32_t)asks % 9u, P(rows), sizeof rows[0] * 5u);
    int have = v->state == LIB_ST_READY || v->state == LIB_ST_EMPTY;
    if (vol.clusters) CHECK(e == (have ? APP_OK : SYS_ESTATE));
    if (!e) CHECK(m.w[2] == v->songs);
    l.gen++;
    CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0]) == SYS_ESTATE);
    m = m0;
    l = l0;
    memcpy(rows, r0, sizeof r0);
    nested = 0;
}

static void mount(int same_card)
{
    uint32_t g = vol.gen;
    int n = nested;
    nested = 1;
    CHECK(fs_mount(&vol, d_read, 0, 0, (uint32_t)(img_n / 512u)) == FS_OK);
    vol.gen = g + (same_card ? 0u : 2u);
    nested = n;
}
static int homeless;
#ifdef WITH_LISTS
#include "munix/libsearch.h"
extern const struct lq_lists playlists;
static int no_lists;
static void lists_good(void);
#else
static void lists_good(void) { CHECK(!la.st.vol[0].playlists); }
#endif
static void power_on(void)
{
    ops = usb_at = out_at = 0;
    made = computer = playing = may_any = soon = has_turn = given = lent = writes = naps_paused = 0;
    memset(&la, 0xEE, sizeof la);
    memset(&view, 0xEE, sizeof view);
    memset(&vol, 0, sizeof vol);
    mount(0);
    nested = 1;
    memset(&home, 0, sizeof home);
    CHECK(fs_mount(&home, h_read, 0, 0, (uint32_t)(hd_n / 512u)) == FS_OK);
    nested = 0;
    la.taken = 1;                                /* (nobody asks before the start) */
    libapp_init(&la, &vol, homeless ? 0 : &home, homeshut ? 0 : d_write, &view, rbuf, &lops);
    if (card) libapp_card(&la, c_write);
    card_writes = 0;
#ifdef WITH_LISTS
    la.q.lists = no_lists ? 0 : &playlists;
    la.q.search = ls_rows;
#endif
}
static int run(int most)                         /* until there is nothing to do; how many calls */
{
    int n = 0;
    while (n++ < most) {
        uint32_t ms = libapp_work(&la);
        CHECK(!lent && ms >= 1u && ms <= 1000u);
        now += ms;
        if (la.done && !la.again) break;
    }
    return n;
}
static void good(uint32_t songs)
{
    const struct lib_vol *v = &la.st.vol[0];
    CHECK(v->state == LIB_ST_READY && !v->problem && !v->busy && !v->read && v->songs == songs);
    CHECK(whole(LIB_L_SONGS, 0) == songs && whole(LIB_L_ARTISTS, 0) == v->artists && whole(LIB_L_ALBUMS, 0) >= v->albums);
    uint32_t sum = 0;
    for (uint32_t i = 0, n = whole(LIB_L_ARTISTS, 0); i < n; i++) {
        uint32_t len;
        l = (struct lib_list){ LIB_L_ARTISTS, 0, v->c_lists, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        len = rows[0].songs;
        CHECK(whole(LIB_L_ARTIST_SONGS, rows[0].num) == len);
        sum += len;
    }
    CHECK(sum == songs);
    l = (struct lib_list){ LIB_L_SONGS, 0, v->c_lists, 0, 0 };
    CHECK(ask(LIB_LETTERS, P(&l), P(letters), sizeof letters, 0) == APP_OK && m.w[1] == LIB_LETTERS_N);
    lists_good();
}

/* the index on the card, and at home for a card that can't take it */
static void __attribute__((unused)) start(void) { power_on(); writes = 0; }
static void __attribute__((unused)) card_index(uint32_t songs)
{
    const struct lib_vol *v = &la.st.vol[0];
    uint8_t *empty = malloc(img_n);
    CHECK(empty);
    memcpy(empty, img, img_n);
    uint8_t *bare = malloc(img_n);
    CHECK(bare);
    memcpy(bare, img, img_n);
    uint8_t *nothome = malloc(hd_n);             /* the internal volume before */
    CHECK(nothome);
    memcpy(nothome, hd, hd_n);
    card = 1;
    what = "card: first build";
    start();
    CHECK(run(50) == 1 && card_writes && !writes);
    long all = ops;
    good(songs);
    what = "card: the next start";
    start();
    CHECK(run(50) == 1 && !card_writes && !writes && la.at_card);
    good(songs);
    what = "card: it is on the card alone";
    homeless = 1;
    start();
    CHECK(run(50) == 1 && !card_writes);
    good(songs);
    homeless = 0;
    what = "card: neither can be written to: the old lists stay";
    start();
    CHECK(run(50) == 1);
    card_bad = home_bad = 1;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && !writes && !card_writes);
    CHECK(la.at_card && v->state == LIB_ST_READY && v->problem == LIB_P_WRITE && !v->on_card && !v->busy && v->songs == songs && whole(LIB_L_SONGS, 0) == songs);      /* (the home's, tried last) */
    what = "card: asked again when both can";
    card_bad = home_bad = 0;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && card_writes && !writes);
    good(songs);

    what = "card: marked as not cleanly removed";
    for (no_checker = 1; no_checker >= 0; no_checker--) {        /* nobody can look at it: the home's turn. Looked at: written to */
        memcpy(img, empty, img_n);
        memcpy(hd, nothome, hd_n);
        start();
        if (vol.type == FS_EXFAT) img[(size_t)vol.start * 512u + 106u] |= 2u; else img[(size_t)vol.fat_lba * 512u + 7u] &= (uint8_t)~8u;
        start();
        CHECK(run(50) < 50 && (card_writes > 0) == !no_checker && (writes > 0) == no_checker && la.at_card == !no_checker);
        good(songs);
    }
    no_checker = 0;
    memcpy(hd, nothome, hd_n);

    what = "card: it can't be written to";
    memcpy(img, empty, img_n);
    card_bad = 1;
    start();
    CHECK(run(50) < 50 && !card_writes && writes && !la.at_card);
    good(songs);
    CHECK(!v->on_card);
    uint8_t *athome = malloc(hd_n);              /* the internal volume with an index */
    CHECK(athome);
    memcpy(athome, hd, hd_n);
    what = "card: nor is there a home";
    homeless = 1;
    start();
    CHECK(run(5) == 6 && !writes && !card_writes && v->state == LIB_ST_FAILED && v->problem == LIB_P_HOME && !v->on_card && !v->busy);
    homeless = 0;
    what = "card: the index at home serves on";
    card_bad = 0;
    start();
    CHECK(run(50) == 1 && !card_writes && !writes && !la.at_card);
    good(songs);
    what = "card: until everything is read again";
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && card_writes && !writes && la.at_card);
    good(songs);
    what = "card: then the one at home goes, after a start that found the card's";
    start();
    CHECK(run(50) == 1 && !card_writes && writes && la.at_card);
    good(songs);
    start();
    CHECK(run(50) == 1 && !card_writes && !writes && la.at_card);
    good(songs);

    what = "card: nothing writes at home";       /* (an image that leaves the internal volume alone) */
    memcpy(empty, img, img_n);                   /* with the index */
    homeshut = 1;
    start();
    CHECK(run(50) == 1 && !card_writes && !writes && la.at_card);
    good(songs);
    card_bad = 1;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && !writes && la.at_card);
    CHECK(v->state == LIB_ST_READY && v->problem == LIB_P_WRITE && v->on_card && !v->busy && v->songs == songs);
    memcpy(img, bare, img_n);
    start();
    CHECK(run(50) < 50 && !writes && !card_writes && v->state == LIB_ST_FAILED && v->problem == LIB_P_WRITE && v->on_card && !v->busy);
    card_bad = 0;
    what = "card: its top folder can't be read";
    for (int i = 0; i < 3; i++) {                /* the player's storage takes nothing; could hold the lists; has old ones */
        struct fs_dir td;
        struct fs_entry te;
        homeshut = !i;
        memcpy(img, bare, img_n);
        memcpy(hd, i == 2 ? athome : nothome, hd_n);
        start();
        nseen = 0;
        CHECK(fs_opendir(&vol, &td, 0) == 0 && fs_readdir(&td, &te) >= 0 && nseen);
        lost = seen[nseen - 1];
        nseen = -1;
        start();
        CHECK(run(50) < 50 && !card_writes && v->state == (i == 2 ? LIB_ST_READY : LIB_ST_FAILED));
        CHECK(i == 2 || !writes);                /* (the old ones: their last update is no longer to be gone on with) */
        CHECK(v->problem == LIB_P_READ && v->on_card && !v->busy);
        lost = 0;                                /* only for a moment: asked again */
        CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && card_writes && la.at_card && !v->problem);
        good(songs);
    }
    free(nothome);
    homeshut = 1;
    memcpy(img, bare, img_n);
    memcpy(hd, athome, hd_n);                    /* an old one there is left alone: it couldn't be kept up to date */
    start();
    CHECK(run(50) == 1 && card_writes && !writes && la.at_card);
    good(songs);
    homeshut = 0;
    start();                                     /* and goes once it can */
    CHECK(run(50) == 1 && !card_writes && writes && la.at_card);
    memcpy(empty, bare, img_n);

    what = "card: pulled out";                   /* at an access of the first build; put in again */
    unsigned cuts = 0, kept = 0;
    for (nth = 1; nth < all; nth += 1 + all / 150) {
        memcpy(img, empty, img_n);
        start();
        out_at = nth;
        (void)run(3);
        CHECK(!vol.clusters && v->state == LIB_ST_NONE && !v->busy && !writes);
        start();
        CHECK(run(50) < 50 && la.at_card && !writes);
        long builds = ops;
        good(songs);
        cuts++;
        kept += builds < all;
    }
    printf("pulled out %u times, %u of them with work kept\n", cuts, kept);

    what = "card: a folder can't be read";       /* said, and all is well once it can */
    unsigned told = 0;
    start();
    nseen = 0;
    CHECK(run(50) == 1);
    int k = nseen;
    nseen = -1;
    memcpy(empty, img, img_n);
    for (int i = 0; i < k; i += 1 + k / 60) {
        memcpy(img, empty, img_n);
        start();
        lost = seen[i];
        (void)run(50);
        lost = 0;
        if (v->state == LIB_ST_READY && !v->problem && v->songs < songs) CHECK(v->bad_folders);
        if (!v->bad_folders) continue;
        told++;
        start();
        CHECK(run(50) < 50 && !v->bad_folders);
        good(songs);
    }
    CHECK(told);
    printf("a folder that can't be read, %u times: said each time\n", told);
    free(empty);
    free(bare);
    free(athome);
}

/* lists that play (LIB_PLAY): taken by identities, each row the right file, and its folder the one that holds it */
static struct libapp_src src;
static struct pg_slot slots[4];
static int turns;
static uint32_t stepped, stops_at, frees_at;
static int steps(void)
{
    stepped++;
    if (frees_at && stepped == frees_at) la.taken = 0;
    return stops_at && stepped >= stops_at;
}
static int turn(void) { return turns && !--turns; }
static int32_t source(unsigned kind, uint32_t a, uint32_t row, uint32_t song)
{
    struct appsrv_caller who = { 0, &me, 0 };
    l = (struct lib_list){ (uint8_t)kind, 0, la.st.vol[0].c_lists, a, 0 };
    m = (k_msg_t){ { LIB_PLAY, P(&l), row, song, 0, 0 } };
    int32_t e = libapp_src(&la, &who, &m, &src);
    CHECK(!la.taken);
    return e;
}
static void there(uint32_t row)                  /* the file of slots[0] is in the folder of `row` */
{
    static struct fs_dir d;
    static struct fs_entry e;
    struct fs_entry dir = { .cluster = 0 };
    uint32_t path[8];
    int found = 0, n = nested;
    CHECK(libapp_src_folder(&la, row, path, 8, &dir) >= 0);
    nested = 1;
    CHECK(fs_opendir(&vol, &d, &dir) == FS_OK);
    while (!found && fs_readdir(&d, &e) > 0) found = !(e.attr & FS_ATTR_DIR) && e.cluster == slots[0].cluster && e.size == slots[0].size;
    nested = n;
    CHECK(found);
}
static uint32_t cant;
static uint32_t plays(unsigned kind, uint32_t a)
{
    uint32_t len = whole(kind, a), total, at;
    for (uint32_t i = 0; i < len; i++) {
        struct libapp_src kept;
        l = (struct lib_list){ (uint8_t)kind, 0, la.st.vol[0].c_lists, a, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        id[0] = rows[0].id[0];
        id[1] = rows[0].id[1];
        if (rows[0].flags & LIB_F_CANT) {        /* listed; not to be played, and gone past in a list that plays */
            struct libapp_src any = { .list = LIB_L_SONGS };
            CHECK(rows[0].why && source(kind, a, i, id[0]) == SYS_EINVAL);
            if (kind != LIB_L_SONGS) continue;
            at = i;
            CHECK(libapp_src_open(&la, &any, &at, &total, turn) == APP_OK && at == i && libapp_src_rows(&la, i, 1, slots, turn) == 1 && !slots[0].cluster && !slots[0].size && !slots[0].kind);
            cant++;
            continue;
        }
        CHECK(!rows[0].why);
        CHECK(source(kind, a, i, id[0]) == APP_OK && src.song[0] == id[0] && src.song[1] == id[1]);
        CHECK(source(kind, a, i, id[0] ^ 1u) == SYS_ESTATE && source(kind, a, i, id[0]) == APP_OK);
        src.row = (i + 3u) % len;                /* the row is only a hint */
        at = LIB_NOROW;
        CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == i && total == len);
        CHECK(libapp_src_rows(&la, i, 4, slots, turn) == (int)(len - i < 4u ? len - i : 4u) && slots[0].cluster && slots[0].name[0]);
        there(i);
        la.now[0] = id[0]; la.now[1] = id[1];    /* the song that plays is marked, and no other */
        CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0] * LIB_ROWS) == APP_OK);
        for (uint32_t k = 0; k < m.w[1]; k++) CHECK(!(rows[k].flags & LIB_F_PLAYING) == (k != i));
        la.now[0] = la.now[1] = 0;
        if (src.raw) CHECK(libapp_src_at(&la, i, &kept) == SYS_ESTATE);
        else CHECK(libapp_src_at(&la, i, &kept) == APP_OK && kept.song[0] == id[0] && kept.song[1] == id[1] && kept.row == i &&
                   kept.list == kind && kept.a[0] == src.a[0] && kept.a[1] == src.a[1]);
    }
    CHECK(source(kind, a, len, 0) == SYS_EINVAL);
    return len;
}
static void sources(uint32_t songs)
{
    cant = 0;
    CHECK(plays(LIB_L_SONGS, 0) == songs && cant == 6);     /* two M4A, one AIFF; by o_cant's rule: 32 kHz, 48 kHz (Opus), six channels */
    uint32_t few = cant;                         /* a firmware without the FLAC decoder, over the same index */
    no_flac = 1;
    cant = 0;
    CHECK(plays(LIB_L_SONGS, 0) == songs && cant > few && cant < songs);
    no_flac = 0;
    uint32_t sum = 0;
    for (uint32_t i = 0, n = whole(LIB_L_ARTISTS, 0); i < n; i++) {
        l = (struct lib_list){ LIB_L_ARTISTS, 0, la.st.vol[0].c_lists, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        sum += plays(LIB_L_ARTIST_SONGS, rows[0].num);
    }
    CHECK(sum == songs);
    CHECK(source(LIB_L_ARTISTS, 0, 0, 0) == SYS_EINVAL && source(77, 0, 0, 0) == SYS_EINVAL);

    /* an update while it plays: the same rows under the new numbers. A song that is gone: the row, kept in the list */
    uint32_t at = LIB_NOROW, total, c;
    l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), songs / 2u, P(rows), sizeof rows[0]) == APP_OK);
    CHECK(source(LIB_L_SONGS, 0, songs / 2u, rows[0].id[0]) == APP_OK && libapp_src_open(&la, &src, &at, &total, turn) == APP_OK);
    CHECK(libapp_src_rows(&la, at, 1, slots, turn) == 1);
    c = slots[0].cluster;
    turns = 2;
    CHECK(libapp_src_rows(&la, 0, 4, slots, turn) == SYS_ESTATE && !turns);
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1);
    CHECK(libapp_src_rows(&la, at, 1, slots, turn) == 1 && slots[0].cluster == c);
    there(at);
    struct libapp_src gone = src;
    gone.song[0] ^= 0x5555u;
    gone.row = songs + 9u;
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &gone, &at, &total, turn) == APP_OK && at == songs - 1u);
    gone.list = LIB_L_ARTIST_SONGS;              /* and an artist that is gone */
    gone.a[0] = gone.a[1] = 0x12345678u;
    CHECK(libapp_src_open(&la, &gone, &at, &total, turn) == SYS_ESTATE && libapp_src_rows(&la, 0, 1, slots, turn) == SYS_ESTATE);
    gone.list = 77;                              /* (as from damaged settings) */
    CHECK(libapp_src_open(&la, &gone, &at, &total, turn) == SYS_EINVAL);

    /* the player starts again: nothing before the lists are there, then the same song */
    power_on();
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == SYS_ESTATE && libapp_src_at(&la, 0, &gone) == SYS_ESTATE);
    CHECK(run(50) == 1);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == songs / 2u && total == songs);
    /* the player's song goes on meanwhile: its turn comes while somebody else has the lock, and between the reads */
    stepped = stops_at = 0;
    la.taken = 1;
    frees_at = 7;
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, steps) == APP_OK && at == songs / 2u && stepped > 7u + songs / 1024u && !la.taken && !la.q.turn);
    frees_at = 0;
    const uint32_t whole = stepped;
    for (stops_at = 1; stops_at < whole; stops_at += 1u + whole / 40u) {     /* a key: it ends at once, and nothing is lost */
        stepped = 0;
        at = LIB_NOROW;
        CHECK(libapp_src_open(&la, &src, &at, &total, steps) == (stops_at < whole - 7u ? SYS_ESTATE : APP_OK) && !la.taken && !la.q.turn);
    }
    stepped = 0;
    stops_at = 3;
    la.taken = 1;                                /* waiting for the lock: it stays the other's */
    CHECK(libapp_src_open(&la, &src, &at, &total, steps) == SYS_ESTATE && stepped == 3 && la.taken);
    CHECK(libapp_src_rows(&la, 0, 1, slots, steps) == SYS_ESTATE && la.taken);
    la.taken = 0;
    stops_at = 0;
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == songs / 2u);
    CHECK(libapp_src_rows(&la, at, 1, slots, turn) == 1 && slots[0].cluster == c);
}

#ifdef WITH_FAVS
/* the favourites as a list (services/appsrv/library_favs), with the real store, against a plain model of it */
#include "munix/library_favs.h"
#include "munix/svc_browser.h"
const struct pg_slot *br_at(struct browser *b, int i) { (void)b; (void)i; return 0; }
#define FAV_N (2u * FAV_HALF)
static uint8_t flash[FAV_N * 512u];
static long fav_reads;
static int fav_bad, fav_held;
static int f_read(void *c, uint32_t s, uint32_t n, void *b) { (void)c; fav_reads++; if (fav_bad) return -1; memcpy(b, flash + s * 512u, n * 512u); return 0; }
static int f_write(void *c, uint32_t s, uint32_t n, const void *b) { (void)c; memcpy(flash + s * 512u, b, n * 512u); return 0; }
static const struct area far = { FAV_N, f_read, f_write, 0 };
static struct brapp br;
static struct favapp fa;
static struct library_favs lf;
static const struct favapp_ops fops = { 0, 0, 0, 0 };
static struct fav_rec all_songs[512], model[FAV_MAX + 8u];       /* every song of the card; the favourites, oldest first */
static uint32_t nsongs, nmodel, serial;

static int alike(const struct fav_rec *a, const struct fav_rec *b)       /* (the store's rules, munix/favs.h) */
{
    return (a->id == b->id && (a->size == b->size || a->vol == b->vol)) || (a->name == b->name && a->size == b->size && a->vol == b->vol);
}
static int in_model(const struct fav_rec *r) { for (uint32_t i = 0; i < nmodel; i++) if (alike(&model[i], r)) return 1; return 0; }
static const struct fav_rec *on_card(const struct fav_rec *r)            /* where it is found, or 0 */
{
    const struct fav_rec *f = 0;
    for (uint32_t i = 0; i < nsongs; i++) if (all_songs[i].id == r->id && (r->vol == serial || all_songs[i].size == r->size)) return &all_songs[i];
    if (r->vol == serial) for (uint32_t i = 0; i < nsongs && !f; i++) if (all_songs[i].name == r->name && all_songs[i].size == r->size) f = &all_songs[i];
    return f;
}
static void favs_nap(void) { if (fav_held && !--fav_held) favapp_give(&fa); }
static int fav_saves;                            /* the product's task writes everything at the n-th read from here */
static void favs_read(void) { if (fav_saves && !fa.taken && !--fav_saves) (void)favapp_flush(&fa); }
static void favs_on(void) { fav_bad = fav_held = 0; favapp_init(&fa, &br, &far, &fops); memset(&lf, 0xEE, sizeof lf); library_favs_init(&lf, &fa, &la); }
static void change(const struct fav_rec *r, int on)      /* the model's side */
{
    uint32_t k = 0;
    if (on) { if (!in_model(r)) model[nmodel++] = *r; return; }
    for (uint32_t i = 0; i < nmodel; i++) if (!alike(&model[i], r)) model[k++] = model[i];
    nmodel = k;
}
static int32_t fav_op(unsigned kind, uint32_t a, uint32_t row, uint32_t song, uint32_t op)
{
    l = (struct lib_list){ (uint8_t)kind, 0, kind == LIB_L_FAVS ? la.st.c_favs : la.st.vol[0].c_lists, a, 0 };
    return ask(LIB_FAV, P(&l), row, song, op);
}
static uint64_t id_of(const struct lib_row *r) { return r->id[0] | (uint64_t)r->id[1] << 32; }
static void same_list(void)                      /* the list is the model's, and the marks in the list of songs too */
{
    uint32_t shown = 0, n = 0;
    static const struct fav_rec *want[FAV_MAX + 8u];
    static uint8_t gone[FAV_MAX + 8u];
    for (uint32_t i = nmodel; i--;) {
        const struct fav_rec *f = on_card(&model[i]);
        if (!f && model[i].vol != serial) continue;
        want[shown] = f ? f : &model[i];
        gone[shown++] = !f;
    }
    libapp_work(&la);
    CHECK(la.st.c_favs && la.st.favs == shown);
    do {
        l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), n, P(rows), sizeof rows[0] * LIB_ROWS) == APP_OK && m.w[2] == shown);
        for (uint32_t i = 0; i < m.w[1]; i++, n++) {
            CHECK(n < shown && (rows[i].flags & LIB_F_FAV) && !(rows[i].flags & LIB_F_MISSING) == !gone[n]);
            CHECK(gone[n] ? id_of(&rows[i]) == want[n]->id : rows[i].kind == LIB_R_SONG);
            if (!gone[n] && id_of(&rows[i]) != want[n]->id) {    /* (several of one name and size: any of them) */
                const struct fav_rec *o = 0;
                for (uint32_t k = 0; k < nsongs; k++) if (all_songs[k].id == id_of(&rows[i])) o = &all_songs[k];
                CHECK(o && o->name == want[n]->name && o->size == want[n]->size);
            }
        }
    } while (m.w[1]);
    CHECK(n == shown);
    for (uint32_t k = 0; k < nsongs; k += m.w[1]) {
        l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), k, P(rows), sizeof rows[0] * LIB_ROWS) == APP_OK && m.w[1]);
        for (uint32_t i = 0; i < m.w[1]; i++) CHECK(id_of(&rows[i]) == all_songs[k + i].id && !(rows[i].flags & LIB_F_FAV) == !in_model(&all_songs[k + i]));
    }
}
static void with_favs(uint32_t songs)
{
    uint32_t len, at, total, num;
    static struct lib_rec rec;
    what = "favourites: none";
    favs_on();
    CHECK(!la.st.c_favs && run(50) == 1);
    CHECK(la.st.c_favs && !la.st.favs);
    serial = lq_meta(&la.q)->serial;
    l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
    nested = 1;                                  /* (asked without the lock) */
    for (nsongs = 0; nsongs < songs; nsongs++) {
        uint32_t one = 1;
        CHECK(!lq_rows(&la.q, &l, nsongs, &one, rows, &len) && !lq_song(&la.q, &l, nsongs, &num, &rec));
        all_songs[nsongs] = (struct fav_rec){ .id = id_of(rows), .name = rec.name, .size = rec.size, .vol = serial };
    }
    nested = 0;
    same_list();
    CHECK(fav_op(LIB_L_FAVS, 0, 0, 0, 0) == SYS_ESTATE);

    what = "favourites: marking";
    srand(7);
    uint16_t c = la.st.c_favs, e = la.st.c_state;
    CHECK(fav_op(LIB_L_SONGS, 0, 3, (uint32_t)all_songs[3].id, 0) == APP_OK && !m.w[1] && !m.w[2]);
    CHECK(fav_op(LIB_L_SONGS, 0, 3, (uint32_t)all_songs[3].id ^ 1u, 1) == SYS_ESTATE && fav_op(LIB_L_SONGS, 0, 3, (uint32_t)all_songs[3].id, 3) == SYS_EINVAL);
    CHECK(fav_op(LIB_L_ARTISTS, 0, 0, 0, 1) == SYS_EINVAL);
    allowed = 0;
    CHECK(fav_op(LIB_L_SONGS, 0, 3, (uint32_t)all_songs[3].id, 1) == SYS_ENOSYS && fav_op(LIB_L_SONGS, 0, 3, (uint32_t)all_songs[3].id, 0) == APP_OK);
    allowed = 1;
    libapp_work(&la);
    CHECK(la.st.c_favs == c && la.st.c_state == e && !fa.changes);       /* asking moves nothing */
    for (nth = 0; nth < 600; nth++) {
        uint32_t i = (uint32_t)rand() % (nth < 300 ? 40u < songs ? 40u : songs : songs), on = (uint32_t)rand() % 5u < 3u;
        c = la.st.c_favs;
        uint32_t was = nmodel;
        if (nmodel && !on && rand() % 2) {       /* from the favourites' own list */
            uint32_t r = (uint32_t)rand() % nmodel;
            l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
            CHECK(ask(LIB_LIST, P(&l), r, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
            CHECK(fav_op(LIB_L_FAVS, 0, r, rows[0].id[0], 2) == APP_OK && !m.w[1] == !m.w[2]);  /* (too many wait: still one) */
            if (!m.w[2]) change(&(struct fav_rec){ model[nmodel - 1u - r].id, model[nmodel - 1u - r].name, model[nmodel - 1u - r].size, serial, 0, 0, 0 }, 0);
        } else {
            CHECK(fav_op(LIB_L_SONGS, 0, i, (uint32_t)all_songs[i].id, on ? 1 : 2) == APP_OK);
            if (!m.w[2]) { change(&all_songs[i], (int)on); CHECK(m.w[1] == on); }
        }
        CHECK(!m.w[2] || (m.w[2] == BRS_FAV_BUSY && fa.st.nchg - fa.st.kept == FAV_PEND));
        libapp_work(&la);
        CHECK((la.st.c_favs != c) == (nmodel != was));
        c = la.st.c_favs;
        for (int k = rand() % 4; k-- > 0;) { (void)favapp_work(&fa); if (rand() % 2) { libapp_work(&la); CHECK(la.st.c_favs == c); } }
        libapp_work(&la);
        CHECK(la.st.c_favs == c);                /* writing isn't a change */
        if (nth % 7 == 0) same_list();
        if (nth % 97 == 96) { CHECK(favapp_flush(&fa)); power_on(); favs_on(); CHECK(run(50) == 1); same_list(); }
    }
    nth = 0;

    what = "favourites: playing";
    while (nmodel < 6u) { static uint32_t k; CHECK(fav_op(LIB_L_SONGS, 0, k, (uint32_t)all_songs[k].id, 1) == APP_OK && !m.w[2]); change(&all_songs[k++], 1); while (favapp_work(&fa) == FAV_MORE) ; }
    for (uint32_t i = 0; i < songs; i++) {       /* one that can't be played, as the newest */
        l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        if (!(rows[0].flags & LIB_F_CANT)) continue;
        for (uint32_t on = in_model(&all_songs[i]) ? 0 : 1; on < 2u; on++) {
            while (favapp_work(&fa) == FAV_MORE) ;
            CHECK(fav_op(LIB_L_SONGS, 0, i, (uint32_t)all_songs[i].id, on ? 1 : 2) == APP_OK && !m.w[2]);
            change(&all_songs[i], (int)on);
        }
        cant++;
        break;
    }
    CHECK(cant == 1);
    same_list();
    len = la.st.favs;
    struct appsrv_caller who = { 0, &me, 0 };
    l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), 2, P(rows), sizeof rows[0]) == APP_OK);
    uint64_t third = id_of(rows);
    m = (k_msg_t){ { LIB_PLAY, P(&l), 2, (uint32_t)third, 0, 0 } };
    CHECK(libapp_src(&la, &who, &m, &src) == APP_OK && src.list == LIB_L_FAVS);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == 2 && total == len);
    CHECK(libapp_src_rows(&la, 0, 1, slots, turn) == 1 && !slots[0].cluster && !slots[0].size && !slots[0].kind);  /* gone past */
    l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0]) == APP_OK && rows[0].flags & LIB_F_CANT && rows[0].why);
    m = (k_msg_t){ { LIB_PLAY, P(&l), 0, rows[0].id[0], 0, 0 } };
    struct libapp_src none;
    CHECK(libapp_src(&la, &who, &m, &none) == SYS_EINVAL);
    static struct pg_slot was[4];
    CHECK(libapp_src_rows(&la, 1, 4, was, turn) == 4 && was[1].cluster);
    CHECK(favapp_flush(&fa));                    /* (room for more changes) */
    slots[0] = was[1];
    there(2);
    for (uint32_t i = 0, k = 0; i < songs && k < 3u; i++)        /* newer ones: the rows that play stay where they are */
        if (!in_model(&all_songs[i])) { CHECK(fav_op(LIB_L_SONGS, 0, i, (uint32_t)all_songs[i].id, 1) == APP_OK && !m.w[2]); change(&all_songs[i], 1); k++; }
    CHECK(libapp_src_rows(&la, 1, 4, slots, turn) == 4 && !memcmp(slots, was, sizeof was));
    CHECK(la.st.favs == len + 3u && libapp_src_rows(&la, len - 1u, 4, slots, turn) == 1);
    while (favapp_work(&fa) == FAV_MORE) ;
    CHECK(libapp_src_rows(&la, 1, 4, slots, turn) == 4 && !memcmp(slots, was, sizeof was));
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1);
    CHECK(libapp_src_rows(&la, 1, 4, slots, turn) == 4 && !memcmp(slots, was, sizeof was));
    slots[0] = was[1];
    there(2);
    struct libapp_src kept;
    CHECK(libapp_src_at(&la, 2, &kept) == APP_OK && kept.list == LIB_L_FAVS && (kept.song[0] | (uint64_t)kept.song[1] << 32) == third);
    CHECK(favapp_flush(&fa));
    power_on();                                  /* after a restart: the list as it is now, at the same song */
    favs_on();
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &kept, &at, &total, turn) == SYS_ESTATE);
    CHECK(run(50) == 1);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &kept, &at, &total, turn) == APP_OK && at == 5 && total == len + 3u);
    CHECK(libapp_src_rows(&la, 5, 1, slots, turn) == 1 && slots[0].cluster == was[1].cluster);

    what = "favourites: other cards, files that are gone";
    struct fav_rec x = all_songs[0], r;
    uint32_t sect[128], foreign = 0;
    for (uint32_t i = 0; i < songs && foreign < 8u; i++) {       /* another card's, at a place this card has too */
        if (in_model(&all_songs[i])) continue;
        r = all_songs[i];
        r.vol = serial ^ 0x77u;
        r.size += foreign & 1u;                  /* (every other one of another size: not this file) */
        if (in_model(&r)) continue;
        CHECK(!fav_set(&fa.st, &r, 1, sect));
        change(&r, 1);
        foreign++;
        CHECK(favapp_flush(&fa));
        same_list();
    }
    CHECK(foreign >= 2u);
    r = (struct fav_rec){ .id = 0x1234567812345678u, .name = 0x4242u, .size = 99, .vol = serial };
    CHECK(!fav_set(&fa.st, &r, 1, sect));
    change(&r, 1);
    same_list();
    l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
    m = (k_msg_t){ { LIB_PLAY, P(&l), 0, 0x12345678u, 0, 0 } };
    CHECK(libapp_src(&la, &who, &m, &kept) == SYS_EINVAL);       /* a missing one doesn't play; in the list it is skipped */
    at = 1;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && libapp_src_rows(&la, 0, 2, slots, turn) == 2 && !slots[0].cluster && !slots[0].size && slots[1].cluster);
    CHECK(ask(LIB_LETTERS, P(&l), P(letters), sizeof letters, 0) == APP_OK && !m.w[1]);
    id[0] = id[1] = 0x12345678u;
    CHECK(ask(LIB_FIND, P(&l), P(id), 3, 0) == APP_OK && m.w[1] == 0);
    id[0] = 5;
    CHECK(ask(LIB_FIND, P(&l), P(id), 3, 0) == APP_OK && m.w[1] == LIB_NOROW);
    CHECK(fav_op(LIB_L_FAVS, 0, 0, 0x12345678u, 2) == APP_OK && !m.w[1] && !m.w[2]);
    change(&r, 0);
    same_list();

    what = "favourites: the store is in use, or can't be read";
    CHECK(favapp_flush(&fa));
    CHECK(favapp_take(&fa));
    fav_held = 5;
    l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0] * 3u) == APP_OK && m.w[1] == 3 && !fav_held && !fa.taken);
    what = "favourites: written between two rows";
    for (int k = 1; k < 40; k++) {
        static struct lib_row before[LIB_ROWS];
        uint32_t i = (uint32_t)k % songs, was_in = (uint32_t)in_model(&all_songs[i]);
        uint8_t moved = fa.changes;
        CHECK(fav_op(LIB_L_SONGS, 0, i, (uint32_t)all_songs[i].id, was_in ? 2 : 1) == APP_OK && !m.w[2] && (uint8_t)(fa.changes - moved) == 1);
        change(&all_songs[i], !was_in);
        same_list();
        uint32_t n = la.st.favs < LIB_ROWS ? la.st.favs : LIB_ROWS;
        l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
        CHECK(ask(LIB_LIST, P(&l), la.st.favs - n, P(before), sizeof before) == APP_OK && m.w[1] == n);
        for (unsigned b = 0; b < LQ_BUFS; b++) la.q.have[b] = 0;
        fav_saves = k;
        CHECK(ask(LIB_LIST, P(&l), la.st.favs - n, P(rows), sizeof before) == APP_OK && m.w[1] == n && !memcmp(rows, before, n * sizeof rows[0]));
        fav_saves = 0;
        CHECK(favapp_flush(&fa));
        same_list();
    }
    what = "favourites: can't be read";
    l = (struct lib_list){ LIB_L_FAVS, 0, la.st.c_favs, 0, 0 };
    fav_bad = 1;
    CHECK(ask(LIB_LIST, P(&l), la.st.favs - 1u, P(rows), sizeof rows[0]) == SYS_ESTATE && !fa.taken);    /* (the newest are in RAM) */
    l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0] * 3u) == APP_OK && m.w[1] == 3);        /* (without marks) */
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1);
    fav_bad = 0;
    same_list();

    what = "favourites: a full list of another card";
    for (uint32_t i = 0; fa.st.total < FAV_MAX; i++) {
        r = (struct fav_rec){ .id = 0x5000000000000000u + i, .name = 0x10000u + i, .size = 7, .vol = serial ^ 1u };
        CHECK(!fav_set(&fa.st, &r, 1, sect));
        change(&r, 1);
        if (fa.st.nchg - fa.st.kept == FAV_PEND) CHECK(favapp_flush(&fa));
    }
    long f0 = fav_reads;
    int a0 = asked;
    same_list();
    for (uint32_t i = 0; i < songs; i++) if (!in_model(&all_songs[i])) {
        CHECK(fav_op(LIB_L_SONGS, 0, i, (uint32_t)all_songs[i].id, 1) == APP_OK && m.w[2] == BRS_FAV_FULL && !m.w[1]);
        break;
    }
    printf("a full list: %ld reads of the store, asked %d times in between\n", fav_reads - f0, asked - a0);
    CHECK(asked - a0 > 5);                       /* the others get their turn while it is worked out */
    fav_reads = 0;
    libapp_work(&la);
    CHECK(!fav_reads);                           /* nothing new: nothing read */
    (void)x;
}
#endif

static uint8_t *image(const char *name, size_t *n)
{
    FILE *f = fopen(name, "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *b = malloc(*n);
    CHECK(b && fread(b, 1, *n, f) == *n);
    fclose(f);
    return b;
}
#ifdef WITH_LISTS
/* playlists (services/library/playlists) of the card, with everything above going on: MADE is what the driver put there */
#include "munix/playlists.h"
struct made { const char *name; uint32_t n; const char *song[8]; };
static const struct made before[] = {
    { "Back", 3, { "Song 05", "Song 01", "Slow" } }, { "Mix", 5, { "Late", "Song 03", "Top", "In", "other.M4a" } },
    { "Twice", 4, { "Top", "Top", "Song 02", "Top" } } }, after[] = {
    { "Back", 3, { "Song 05", "Song 01", "Slow" } }, { "Mix", 4, { "Song 07", "In", "Top", "Late" } },
    { "Twice", 4, { "Top", "Top", "Song 02", "Top" } } };
static const struct made *lists_now = before;
static uint32_t list_num(uint32_t i)
{
    l = (struct lib_list){ LIB_L_PLAYLISTS, 0, la.st.vol[0].c_lists, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1 && m.w[2] == 3);
    return rows[0].num;
}
static void lists_good(void)
{
    CHECK(la.st.vol[0].playlists == 3 && whole(LIB_L_PLAYLISTS, 0) == 3);
    for (uint32_t i = 0; i < 3u; i++) {
        const struct made *w = &lists_now[i];
        uint32_t num = list_num(i);
        CHECK(!strcmp(rows[0].text, w->name) && rows[0].songs == w->n);
        l = (struct lib_list){ LIB_L_PLAYLIST_SONGS, 0, la.st.vol[0].c_lists, num, 0 };
        CHECK(ask(LIB_LIST, P(&l), 0, P(rows), sizeof rows[0] * LIB_ROWS) == APP_OK && m.w[1] == w->n && m.w[2] == w->n);
        for (uint32_t k = 0; k < w->n; k++) CHECK(!strcmp(rows[k].text, w->song[k]));
    }
}
static int libapp_find(const struct lib_list *of, const uint32_t who[2], uint32_t *at) { return !lq_find(&la.q, of, who, LIB_NOROW, at) && *at != LIB_NOROW; }
static void with_lists(const char *other)
{
    uint32_t at, total, num, mix = list_num(1), twice = list_num(2);
    static struct libapp_src keep;
    what = "playlists: playing";
    cant = 0;
    CHECK(plays(LIB_L_PLAYLIST_SONGS, list_num(0)) == 3 && plays(LIB_L_PLAYLIST_SONGS, mix) == 5);
    for (uint32_t i = 0; i < 4u; i++) {          /* a song that is in it three times: the row that was asked for */
        l = (struct lib_list){ LIB_L_PLAYLIST_SONGS, 0, la.st.vol[0].c_lists, twice, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        CHECK(source(LIB_L_PLAYLIST_SONGS, twice, i, rows[0].id[0]) == APP_OK);
        at = LIB_NOROW;
        CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == i && total == 4);
    }
    l = (struct lib_list){ LIB_L_PLAYLIST_SONGS, 0, la.st.vol[0].c_lists, mix, 0 };
    CHECK(ask(LIB_LIST, P(&l), 2, P(rows), sizeof rows[0]) == APP_OK);
    CHECK(source(LIB_L_PLAYLIST_SONGS, mix, 2, rows[0].id[0]) == APP_OK);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total, turn) == APP_OK && at == 2 && total == 5 && libapp_src_at(&la, 2, &keep) == APP_OK);
    CHECK(libapp_src_rows(&la, 2, 1, slots, turn) == 1);
    uint32_t c = slots[0].cluster;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1 && libapp_src_rows(&la, 2, 1, slots, turn) == 1 && slots[0].cluster == c);
    what = "playlists: after a restart";
    power_on();
    CHECK(run(50) == 1 && !writes);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &keep, &at, &total, turn) == APP_OK && at == 2 && total == 5);
    CHECK(libapp_src_rows(&la, at, 1, slots, turn) == 1 && slots[0].cluster == c);

    what = "playlists: one was changed on a computer";
    uint8_t *old = img;
    size_t n;
    img = image(other, &n);
    CHECK(n == img_n);
    uint32_t seq = la.view->x.seq;
    power_on();
    CHECK(run(50) == 1 && writes);
    CHECK(la.view->x.seq > seq);                 /* (the same index, not another card's) */
    lists_now = after;
    lists_good();
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &keep, &at, &total, turn) == APP_OK && at == 2 && total == 4);
    keep.song[0] ^= 0x5555u;                     /* and the song isn't in it any more: what is at its place */
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &keep, &at, &total, turn) == APP_OK && at == 2);
    keep.a[0] ^= 0x5555u;                        /* the list isn't there any more */
    CHECK(libapp_src_open(&la, &keep, &at, &total, turn) == SYS_ESTATE);
    free(img);
    img = old;
    lists_now = before;
    power_on();
    CHECK(run(50) == 1 && writes);
    lists_good();

    what = "search";
    static struct lib_search s;                  /* (its address goes into a word) */
    static const struct { const char *text; unsigned kinds, songs, artists, albums; } find[] = {
        { "sOnG 0", 7, 10, 0, 0 }, { "crowd", 7, 0, 0, 1 }, { "ann", 7, 0, 1, 0 }, { "ann", LIB_S_SONGS, 0, 0, 0 }, { "\xE3\x81\x84\xE6\x9B\xB2", 7, 1, 0, 0 },
        { "no such name", 7, 0, 0, 0 }, { "", 7, 0, 0, 0 } };
    for (unsigned i = 0; i < sizeof find / sizeof *find; i++) for (uint32_t page = 1; page <= LIB_ROWS; page += 11) {
        s = (struct lib_search){ .gen = la.st.vol[0].c_lists, .kinds = (uint8_t)find[i].kinds };
        uint32_t got[5] = { 0 };
        strcpy(s.text, find[i].text);
        for (int k = 0; s.at != LIB_NOROW; k++) {
            CHECK(k < 300 && ask(LIB_SEARCH, P(&s), P(rows), sizeof rows[0] * page, 0) == APP_OK && m.w[1] <= page && (m.w[2] > s.at || m.w[1]));
            s.at = m.w[2];
            for (uint32_t j = 0; j < m.w[1]; j++) {
                got[rows[j].kind]++;
                CHECK(rows[j].text[0] && (rows[j].kind == LIB_R_SONG) == !rows[j].songs);
                struct lib_row was = rows[j];    /* as the lists have it */
                l = (struct lib_list){ was.kind == LIB_R_SONG ? LIB_L_SONGS : was.kind == LIB_R_ARTIST ? LIB_L_ARTISTS : LIB_L_ALBUMS, 0, s.gen, 0, 0 };
                CHECK(libapp_find(&l, was.id, &at) && !lq_rows(&la.q, &l, at, &(uint32_t){ 1 }, &rows[LIB_ROWS], &total));
                CHECK(!memcmp(&rows[LIB_ROWS], &was, sizeof was));
            }
        }
        if (got[LIB_R_SONG] != find[i].songs || got[LIB_R_ARTIST] != find[i].artists || got[LIB_R_ALBUM] != find[i].albums) printf("%s: %u %u %u\n", find[i].text, got[LIB_R_SONG], got[LIB_R_ARTIST], got[LIB_R_ALBUM]);
        CHECK(got[LIB_R_SONG] == find[i].songs && got[LIB_R_ARTIST] == find[i].artists && got[LIB_R_ALBUM] == find[i].albums);
    }
    s = (struct lib_search){ .text = "song", .gen = (uint16_t)(la.st.vol[0].c_lists + 1u), .kinds = 7 };
    CHECK(ask(LIB_SEARCH, P(&s), P(rows), sizeof rows[0], 0) == SYS_ESTATE);
    s.gen--;
    CHECK(ask(LIB_SEARCH, P(&s), P(rows), 10, 0) == SYS_EINVAL && ask(LIB_SEARCH, P(&s) + 1u, P(rows), sizeof rows[0], 0) == SYS_EFAULT);
    s.volume = 1;
    CHECK(ask(LIB_SEARCH, P(&s), P(rows), sizeof rows[0], 0) == SYS_ESTATE);
    s.volume = 0;
    la.q.search = 0;
    CHECK(ask(LIB_SEARCH, P(&s), P(rows), sizeof rows[0], 0) == SYS_EINVAL);

    what = "playlists: a firmware without them, over the same index";
    no_lists = 1;
    power_on();
    CHECK(run(50) == 1 && !la.st.vol[0].playlists && la.st.vol[0].state == LIB_ST_READY);
    num = whole(LIB_L_SONGS, 0);
    CHECK(num == la.st.vol[0].songs);
    no_lists = 0;
    power_on();
    CHECK(run(50) == 1);
    lists_good();
}
#endif
#ifdef LIBAPP_SIZE
/* the program made with files too small for the songs: a larger one, once; or the largest there is room for */
static void grown(uint32_t songs, int tight)
{
    const struct lib_vol *v = &la.st.vol[0];
    what = "more songs than the file was made for";
    CHECK(run(50) < 50 && la.done && v->state == LIB_ST_READY && !v->busy);
    if (!tight) {
        CHECK(la.f.sectors == LIBAPP_SIZE(songs) && la.f.sectors > LF_MIN);
        good(songs);
    } else CHECK(la.f.sectors < LIBAPP_SIZE(songs) && la.f.asked == LIBAPP_SIZE(songs) && v->songs == songs);   /* (they fit after all) */
    uint32_t lba = la.f.lba;
    power_on();                                  /* and not again at each start */
    CHECK(run(50) == 1 && !writes && la.f.lba == lba && whole(LIB_L_SONGS, 0) == songs);
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && whole(LIB_L_SONGS, 0) == songs && !la.again);
}
#endif

static int test(int argc, char **argv)
{
    CHECK(argc == 5 || argc == 6);
    img = image(argv[2], &img_n);
    hd = image(argv[4], &hd_n);
    clean = malloc(hd_n);
    CHECK(clean);
    memcpy(clean, hd, hd_n);
    uint32_t songs = (uint32_t)atoi(argv[3]);
    power_on();
#ifdef WITH_FAVS
    with_favs(songs);
    puts("ok");
    return 0;
#endif
#ifdef LIBAPP_SIZE
    if (!strcmp(argv[1], "grow") || !strcmp(argv[1], "tight")) {
        grown(songs, argv[1][0] == 't');
        puts("ok");
        return 0;
    }
#endif
    if (!strcmp(argv[1], "card")) {
        card_index(songs);
        puts("ok");
        return 0;
    }
    if (strcmp(argv[1], "good")) {               /* a card that can't take the file: said once, nothing written */
        unsigned want = !strcmp(argv[1], "room") ? LIB_P_ROOM : LIB_P_EJECT;
        CHECK(run(50) < 50 && (!writes || want == LIB_P_ROOM));      /* (an empty folder may be there then) */
        writes = 0;
        const struct lib_vol *v = &la.st.vol[0];
        CHECK(v->state == LIB_ST_FAILED && v->problem == want && !v->on_card && !v->busy && v->need_mb == (want == LIB_P_ROOM ? 8 : 0));
        CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) < 50 && !writes && v->problem == want);
        if (want == LIB_P_EJECT) {               /* repaired, and asked again: looked at anew, without a restart */
            hd[(size_t)home.start * 512u + 106u] &= (uint8_t)~2u;
            CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1 && writes && v->state == LIB_ST_READY && !v->problem && !v->busy);
        }
        puts("ok");
        return 0;
    }
    what = "first build";
    CHECK(la.st.vol[0].state == LIB_ST_OPENING && ask(LIB_STATUS, 0, 0, 0, 0) == APP_OK && m.w[1] == P(&la.st) &&
          m.w[2] == sizeof(struct lib_status) && m.w[3] == LIB_STATUS_VERSION);
    CHECK(run(50) == 1 && events >= 2 && writes && alsos >= songs);
    good(songs);
    long all = ops;
    what = "nowhere to keep them";
    homeless = 1;
    power_on();
    CHECK(run(5) == 6 && !writes && la.st.vol[0].state == LIB_ST_FAILED && la.st.vol[0].problem == LIB_P_HOME && !la.st.vol[0].busy);
    homeless = 0;
    power_on();
    CHECK(run(50) == 1 && !writes);

    what = "wrong requests";
    l = (struct lib_list){ LIB_L_SONGS, 0, la.st.vol[0].c_lists, 0, 0 };
    CHECK(ask(LIB_LIST, P(&l) + 1u, 0, P(rows), 124) == SYS_EFAULT && ask(LIB_LIST, P(&l), 0, P(rows) + 2u, 124) == SYS_EFAULT);
    CHECK(ask(LIB_FIND, P(&l), P(id) + 1u, 0, 0) == SYS_EFAULT && ask(LIB_LETTERS, P(&l), P(letters), 10, 0) == SYS_EINVAL);
    CHECK(ask(LIB_LIST, P(&l), 0, P(rows), 123) == APP_OK && m.w[1] == 0 && m.w[2] == songs);
    CHECK(ask(LIB_LIST, P(&l), 5000, P(rows), 124) == APP_OK && m.w[1] == 0);
    CHECK(ask(LIB_PLAY, P(&l), 0, 0, 0) == SYS_EINVAL && ask(LIB_UPDATE, 1, 0, 0, 0) == SYS_ESTATE && ask(LIB_UPDATE, 2, 0, 0, 0) == SYS_EINVAL);
    l.volume = 1; CHECK(ask(LIB_LIST, P(&l), 0, P(rows), 124) == SYS_ESTATE);
    l.volume = 2; CHECK(ask(LIB_LIST, P(&l), 0, P(rows), 124) == SYS_EINVAL);
    l.volume = 0; l.list = 77; CHECK(ask(LIB_LIST, P(&l), 0, P(rows), 124) == SYS_EINVAL);

    what = "started again: nothing changed";
    uint16_t gen = la.st.vol[0].c_lists;
    power_on();
    CHECK(run(50) == 1 && !writes);
    good(songs);
    what = "update asked for";
    gen = la.st.vol[0].c_lists;
    allowed = 0;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == SYS_ENOSYS);
    allowed = 1;
    CHECK(libapp_work(&la) == 250u && !writes && ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK && run(50) == 1 && writes);
    CHECK((uint16_t)(la.st.vol[0].c_lists - gen) == 1);
    good(songs);

    what = "lists that play";
    sources(songs);
#ifdef WITH_LISTS
    CHECK(argc == 6);
    with_lists(argv[5]);
#endif

    what = "music";                              /* nothing written until it pauses; then to the end */
    memcpy(hd, clean, hd_n);
    power_on();
    playing = 1;
    CHECK(run(50) == 1 && naps_paused >= 40 && !playing);
    good(songs);
    memcpy(hd, clean, hd_n);
    power_on();
    playing = may_any = 1;                       /* 16-bit: only making the file waits */
    CHECK(run(50) == 1 && naps_paused == 40);
    good(songs);
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
    playing = 1;
    soon = 3;                                    /* a turn that comes in a moment isn't worth a word */
    naps_paused = given = 0;
    CHECK(run(50) == 1 && !naps_paused && playing && given > 10);
    good(songs);
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
    soon = 130;                                  /* one that takes longer is, and it goes on all the same */
    naps_paused = -1000000;
    CHECK(run(50) == 1 && naps_paused > -1000000 && playing);
    good(songs);
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
    soon = 0;
    card_bad = home_bad = 1;                     /* a write fails: its turn is given back */
    CHECK(run(3) >= 1 && !has_turn);
    card_bad = home_bad = 0;
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
    CHECK(run(50) == 1);
    good(songs);
    playing = 0;

    what = "a computer connects";
    for (nth = 1; nth <= all; nth += 1 + all / 150) {
        memcpy(hd, clean, hd_n);
        power_on();
        usb_at = nth;
        libapp_work(&la);
        CHECK(!lent && ops <= nth + (making ? 3300 : 4));      /* given back within a few accesses, or when the file is made */
        if (la.done) { CHECK(ops <= nth + 1); computer = 0; break; }
        CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_USB && !la.st.vol[0].busy);
        CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == SYS_ESTATE);
        computer = 0;
        if (nth & 1) mount(0);
        CHECK(run(50) == 1);
        good(songs);
    }
    what = "a computer connects during an update";      /* the old lists stay */
    for (nth = 1; nth <= all; nth += 1 + all / 40) {
        power_on();
        CHECK(run(50) == 1 && ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
        made = 1;
        usb_at = ops + nth;
        libapp_work(&la);
        if (la.done && !la.again) { computer = 0; break; }
        CHECK(!lent && libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_READY &&
              la.st.vol[0].busy == LIB_B_CABLE);
        CHECK(whole(LIB_L_SONGS, 0) == songs);
        computer = 0;
        CHECK(run(50) == 1 && !la.again);
        good(songs);
    }
    what = "asked for while a computer is connected";
    power_on();
    CHECK(run(50) == 1);
    computer = 1;
    CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_READY && !la.st.vol[0].busy);  /* (nothing waits) */
    la.sound = (struct fsw_sound){ la.f.v, la.f.v->gen };        /* (what a check found lasts as long as the mount) */
    CHECK(ask(LIB_UPDATE, 0, 0, 0, 0) == APP_OK);
    for (int i = 0; i < 3; i++) CHECK(libapp_work(&la) == 250u && la.again && la.st.vol[0].busy == LIB_B_CABLE);
    CHECK(la.sound.v == la.f.v && la.sound.gen == la.f.v->gen);
    computer = 0;
    CHECK(run(50) == 1 && !la.again);
    good(songs);
    what = "asked for after a failure, with a computer connected";
    power_on();
    CHECK(run(50) == 1);
    view.x.cur = -1;                             /* (as a failed first reading leaves it) */
    la.st.vol[0].state = LIB_ST_FAILED;
    la.st.vol[0].problem = LIB_P_WRITE;
    computer = 1;
    CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_FAILED);
    la.again = 1;
    CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_USB && !la.st.vol[0].problem);
    computer = 0;
    CHECK(run(50) == 1 && !la.again);
    good(songs);
    what = "the card is pulled out";
    for (nth = 1; nth <= all; nth += 1 + all / 150) {
        memcpy(hd, clean, hd_n);
        power_on();
        out_at = nth;
        libapp_work(&la);
        if (la.done && ops < nth) break;         /* (over before that access) */
        CHECK(!lent && !la.done);
        CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_NONE && !la.st.vol[0].busy && view.x.cur < 0);
        static const uint8_t why[6][2] = { { 1, LIB_P_SILENT }, { 2, LIB_P_UNKNOWN }, { 0, LIB_P_NONE }, { 3, LIB_P_NONE }, { 2, LIB_P_UNKNOWN }, { 1, LIB_P_SILENT } };
        for (unsigned i = 0; i < 6u; i++) {      /* told once each time it changes, and gone when the card can be used */
            no_volume = why[i][0];
            unsigned was = la.st.vol[0].problem, in = la.st.vol[0].on_card, ev = (unsigned)events;
            for (unsigned k = 0; k < 20u; k++) { /* 0 at once, a reason after 2 s: until then it is "no card" */
                unsigned p = k < 8u ? LIB_P_NONE : why[i][1];
                CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_NONE && la.st.vol[0].problem == p && la.st.vol[0].on_card == (why[i][0] != 0));
            }
            CHECK((unsigned)events - ev == (was || in != (why[i][0] ? 1u : 0u) ? 1u : 0u) + (why[i][1] != 0 ? 1u : 0u));
            for (unsigned k = 0; k < 30u; k++) { /* one that comes and goes isn't told */
                if (i != 2) break;
                no_volume = k % 7u ? 1 : 0;
                CHECK(libapp_work(&la) == 250u && !la.st.vol[0].problem);
            }
        }
        no_volume = 0;
        out_at = 0;
        mount(0);
        CHECK(run(50) == 1);
        good(songs);
    }
    printf("%u songs, %ld card accesses; asked %d times in between\n", songs, all, asked);
    (void)gen;
    puts("ok");
    return 0;
}

int main(int argc, char **argv)
{
    int r = test(argc, argv);
    free(img);                                   /* (here for each of its ends: a build may not use all three) */
    free(hd);
    free(clean);
    return r;
}
