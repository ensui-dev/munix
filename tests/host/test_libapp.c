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
static uint32_t rbuf[LQ_BUFS * 128], now, last_write_end;
static uint64_t work_ram[LIBAPP_WORK / 8u + 1u];
static volatile uint8_t *stop_byte;
static int made, making, lent, computer, playing, may_any, may_create, allowed = 1, slow, nested, asks, asked, writes, naps_paused;
static long ops, usb_at, out_at;
static unsigned events;
static void other_task(void);

static void happens(void)                        /* something from outside, at a card access */
{
    ops++;
    if (ops == usb_at) { making = !made; computer = 1; if (stop_byte) *stop_byte = 1; }
    if (ops == out_at) { vol.gen += 2; vol.clusters = 0; }
    other_task();
}
static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    CHECK(n && ((size_t)lba + n) * 512u <= img_n);
    if (!nested) happens();
    if (!vol.clusters && ops >= out_at && out_at) return -1;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int h_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    CHECK(n && ((size_t)lba + n) * 512u <= hd_n);
    if (!nested) happens();
    memcpy(b, hd + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    CHECK(!nested && lba && ((size_t)lba + n) * 512u <= hd_n);
    CHECK(!computer || (lent && (making || ops <= usb_at + 1)));     /* (the computer waits for the RAM; making the file goes on) */
    CHECK(!playing || may_any);
    if (playing && slow && last_write_end) CHECK(now - last_write_end >= 1000u);
    now += slow ? 30u : 1u;
    last_write_end = now;
    if (n == 1u && *(const uint32_t *)b == 0x494C584Du) made = 1;       /* the mark: the file is ready */
    writes++;
    memcpy(hd + (size_t)lba * 512u, b, n * 512u);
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
static void o_give(void) { CHECK(lent && work_ram[LIBAPP_WORK / 8u] == 0x1122334455667788u); lent = 0; stop_byte = 0; memset(work_ram, 0x5A, LIBAPP_WORK); }
static void o_nap(uint32_t ms)
{
    now += ms;
    CHECK(!nested);                              /* (the browser's task would wait for ever: this test asks only when it needn't) */
    if (la.st.vol[0].busy == LIB_B_PAUSE && ++naps_paused == 40) playing = 0;
    other_task();
}
static uint32_t o_now(void) { return now; }
static int o_computer(void) { return computer; }
static int o_may(int create) { return !playing || (may_any && (!create || may_create)); }
static int o_playing(void) { return playing; }
static int o_change(const struct k_task *t) { (void)t; return allowed; }
static void o_changed(void)
{
    events++;
    const struct lib_vol *v = &la.st.vol[0];     /* what svc_library.h promises: busy only with these two */
    CHECK(!v->busy || v->state == LIB_ST_FIRST || v->state == LIB_ST_READY);
}
static uint32_t alsos;
static void o_also(void) { alsos++; CHECK(!la.taken); }     /* it may lock the index itself */
static const struct libapp_ops lops = { o_take, o_give, o_nap, o_now, o_computer, o_may, o_playing, o_change, o_changed, o_also };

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
static void power_on(void)
{
    ops = usb_at = out_at = 0;
    made = computer = playing = may_any = may_create = slow = lent = writes = naps_paused = 0;
    last_write_end = 0;
    memset(&la, 0xEE, sizeof la);
    memset(&view, 0xEE, sizeof view);
    memset(&vol, 0, sizeof vol);
    mount(0);
    nested = 1;
    memset(&home, 0, sizeof home);
    CHECK(fs_mount(&home, h_read, 0, 0, (uint32_t)(hd_n / 512u)) == FS_OK);
    nested = 0;
    la.taken = 1;                                /* (nobody asks before the start) */
    libapp_init(&la, &vol, homeless ? 0 : &home, d_write, &view, rbuf, &lops);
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
}

/* lists that play (LIB_PLAY): taken by identities, each row the right file, and its folder the one that holds it */
static struct libapp_src src;
static struct pg_slot slots[4];
static int turns;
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
static uint32_t plays(unsigned kind, uint32_t a)
{
    uint32_t len = whole(kind, a), total, at;
    for (uint32_t i = 0; i < len; i++) {
        struct libapp_src kept;
        l = (struct lib_list){ (uint8_t)kind, 0, la.st.vol[0].c_lists, a, 0 };
        CHECK(ask(LIB_LIST, P(&l), i, P(rows), sizeof rows[0]) == APP_OK && m.w[1] == 1);
        id[0] = rows[0].id[0];
        id[1] = rows[0].id[1];
        CHECK(source(kind, a, i, id[0]) == APP_OK && src.song[0] == id[0] && src.song[1] == id[1]);
        CHECK(source(kind, a, i, id[0] ^ 1u) == SYS_ESTATE && source(kind, a, i, id[0]) == APP_OK);
        src.row = (i + 3u) % len;                /* the row is only a hint */
        at = LIB_NOROW;
        CHECK(libapp_src_open(&la, &src, &at, &total) == APP_OK && at == i && total == len);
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
    CHECK(plays(LIB_L_SONGS, 0) == songs);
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
    CHECK(source(LIB_L_SONGS, 0, songs / 2u, rows[0].id[0]) == APP_OK && libapp_src_open(&la, &src, &at, &total) == APP_OK);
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
    CHECK(libapp_src_open(&la, &gone, &at, &total) == APP_OK && at == songs - 1u);
    gone.list = LIB_L_ARTIST_SONGS;              /* and an artist that is gone */
    gone.a[0] = gone.a[1] = 0x12345678u;
    CHECK(libapp_src_open(&la, &gone, &at, &total) == SYS_ESTATE && libapp_src_rows(&la, 0, 1, slots, turn) == SYS_ESTATE);
    gone.list = 77;                              /* (as from damaged settings) */
    CHECK(libapp_src_open(&la, &gone, &at, &total) == SYS_EINVAL);

    /* the player starts again: nothing before the lists are there, then the same song */
    power_on();
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total) == SYS_ESTATE && libapp_src_at(&la, 0, &gone) == SYS_ESTATE);
    CHECK(run(50) == 1);
    at = LIB_NOROW;
    CHECK(libapp_src_open(&la, &src, &at, &total) == APP_OK && at == songs / 2u && total == songs);
    CHECK(libapp_src_rows(&la, at, 1, slots, turn) == 1 && slots[0].cluster == c);
}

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

int main(int argc, char **argv)
{
    CHECK(argc == 5);
    img = image(argv[2], &img_n);
    hd = image(argv[4], &hd_n);
    clean = malloc(hd_n);
    CHECK(clean);
    memcpy(clean, hd, hd_n);
    uint32_t songs = (uint32_t)atoi(argv[3]);
    power_on();
#ifdef LIBAPP_SIZE
    if (!strcmp(argv[1], "grow") || !strcmp(argv[1], "tight")) {
        grown(songs, argv[1][0] == 't');
        puts("ok");
        return 0;
    }
#endif
    if (strcmp(argv[1], "good")) {               /* a card that can't take the file: said once, nothing written */
        unsigned want = !strcmp(argv[1], "room") ? LIB_P_ROOM : LIB_P_EJECT;
        CHECK(run(50) < 50 && (!writes || want == LIB_P_ROOM));      /* (an empty folder may be there then) */
        writes = 0;
        const struct lib_vol *v = &la.st.vol[0];
        CHECK(v->state == LIB_ST_FAILED && v->problem == want && !v->busy && v->need_mb == (want == LIB_P_ROOM ? 8 : 0));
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
    playing = slow = 1;                          /* and a card that takes long: a second's rest after each write */
    naps_paused = 0;
    last_write_end = 0;
    CHECK(run(50) == 1 && !naps_paused);
    good(songs);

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
        CHECK(!lent && libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_READY && !la.st.vol[0].busy);
        CHECK(whole(LIB_L_SONGS, 0) == songs);
        computer = 0;
        CHECK(run(50) == 1 && !la.again);
        good(songs);
    }
    what = "the card is pulled out";
    for (nth = 1; nth <= all; nth += 1 + all / 150) {
        memcpy(hd, clean, hd_n);
        power_on();
        out_at = nth;
        libapp_work(&la);
        if (la.done && ops < nth) break;         /* (over before that access) */
        CHECK(!lent && !la.done);
        CHECK(libapp_work(&la) == 250u && la.st.vol[0].state == LIB_ST_NONE && !la.st.vol[0].busy && view.x.cur < 0);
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
