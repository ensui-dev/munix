/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/libread.c, driven by tools/tests/test_libread_host.py: every row of every list of
 * invented volumes (test_libbuild.c's) against the songs that belong there, picked and sorted here; identities found
 * with right and wrong hints; letters; wrong numbers; each read failing. Prints what a page costs. */
#define LIBBUILD_PARTS_ONLY
#pragma GCC diagnostic ignored "-Wunused-function"
#include "test_libbuild.c"
#include "munix/libread.h"

static struct lib_reader q;
static uint32_t qbuf[LQ_BUFS * 128 + 1];
static void begin(void) { memset(q.have, 0, sizeof q.have); q.x = &x; q.buf = qbuf; qbuf[LQ_BUFS * 128] = 0xC0FFEE11u; }

static struct lib_row rows[MAXN];
static uint32_t nrows;
/* the whole list, in pages of `page` rows */
static void whole(unsigned kind, uint32_t a, uint32_t c, uint32_t page)
{
    struct lib_list l = { (uint8_t)kind, 1, 0, a, c };
    uint32_t len = 0, n = 0, again;
    nrows = 0;
    CHECK(lq_len(&q, &l, &len) == LQ_OK);
    do {
        n = page;
        CHECK(lq_rows(&q, &l, nrows, &n, rows + nrows, &again) == LQ_OK && again == len && n <= page);
        nrows += n;
    } while (n);
    CHECK(nrows == len && qbuf[LQ_BUFS * 128] == 0xC0FFEE11u);
}
static void cut(const char *s, char *to, size_t cap)     /* what a field of cap bytes holds of s */
{
    size_t n = strlen(s);
    if (n >= cap) {
        n = cap - 4;
        while (n && (s[n] & 0xC0) == 0x80) n--;
        memcpy(to, s, n);
        strcpy(to + n, "\xE2\x80\xA6");
    } else strcpy(to, s);
}
static uint64_t id_of(const struct lib_row *r) { return r->id[0] | (uint64_t)r->id[1] << 32; }

/* the songs that belong in a list, sorted by the list's rule */
static uint32_t mine[MAXN], nmine;
static unsigned mine_order;
static int by_rule(const void *a, const void *c)
{
    uint32_t i = *(const uint32_t *)a, k = *(const uint32_t *)c;
    int r = rule(i, k, mine_order);
    return r ? r : by(i, k);
}
static uint32_t or_all(uint32_t v, uint32_t all) { return v == LR_NONE ? all : v; }
/* artist, album, genre: the number, or -1 any; album is whose() it is for songs without one */
static void pick(int artist, int album, int genre, unsigned order)
{
    nmine = 0;
    mine_order = order;
    for (uint32_t i = 0; i < m.songs; i++)
        if ((artist < 0 || or_all(whose(i), m.artists) == (uint32_t)artist) && (album < 0 || or_all(rec(i)->album, m.albums) == (uint32_t)album) &&
            (genre < 0 || or_all(rec(i)->genre, m.genres) == (uint32_t)genre)) mine[nmine++] = i;
    qsort(mine, nmine, sizeof *mine, by_rule);
}
static void songs_are(unsigned kind, uint32_t a)         /* the list `kind` of a is mine[] */
{
    whole(kind, a, 0, 12);
    CHECK(nrows == nmine);
    for (uint32_t i = 0; i < nmine; i++) {
        const struct lib_row *r = &rows[i];
        const struct file *f = song_file[r->num];
        char want[64], artist[64], w2[32];
        /* (the file names' last letters in a key are fewer in some orders: equal by the rule is enough) */
        CHECK(r->num == mine[i] || rule(r->num, mine[i], mine_order) == 0);
        CHECK(r->kind == LIB_R_SONG && !r->flags && r->volume == 1 && !r->songs);
        CHECK(id_of(r) == lib_song_id(dir_id(f->dir), pg_name_hash(f->name)));
        CHECK(r->len_s == f->t.len_s && r->track == f->t.track && r->disc == f->t.text.disc && r->year == f->t.year);
        CHECK(!strcmp(r->text, txt(lr_title(rec(r->num)))));
        trimmed(want, f->t.text.title);
        if (*want) CHECK(!strcmp(r->text, want));
        trimmed(artist, f->t.text.artist);
        if (*artist) strcpy(artist, txt(nam(LI_ARTISTS, rec(r->num)->artist)->text));
        cut(artist, w2, sizeof w2);
        CHECK(!strcmp(r->text2, w2));
    }
}
static void find_all(unsigned kind, uint32_t a, uint32_t c, int all)
{
    struct lib_list l = { (uint8_t)kind, 1, 0, a, c };
    uint32_t row;
    for (uint32_t i = 0; i < nrows; i += all ? 1 : 1 + nrows / 7u)
        for (int h = 0; h < 3; h++) {
            uint32_t hint = h == 0 ? i : h == 1 ? rnd(nrows + 2u) : 0xFFFFFFFFu;
            CHECK(id_of(&rows[i]) && lq_find(&q, &l, rows[i].id, hint, &row) == LQ_OK && row == i);
        }
    const uint32_t none[2] = { 12345, 67890 };
    CHECK(lq_find(&q, &l, none, 0, &row) == LQ_OK && row == LIB_NOROW);
    for (int h = 0; h < 2 && nrows; h++) {       /* half an identity is none */
        uint32_t half[2] = { rows[0].id[0], rows[0].id[1] };
        half[h] ^= 0x100u;
        CHECK(lq_find(&q, &l, half, 0, &row) == LQ_OK && row == LIB_NOROW);
    }
}
static void letters_are(unsigned kind, uint32_t a, unsigned names)      /* names: the part rows' numbers are in; 0: songs */
{
    struct lib_list l = { (uint8_t)kind, 1, 0, a, 0 };
    uint32_t t[LIB_LETTERS_N];
    CHECK(lq_letters(&q, &l, t) == 1);
    for (unsigned c = 0; c < LIB_LETTERS_N; c++) {
        uint32_t row = 0;
        while (row < nrows && !(rows[row].flags & LIB_F_UNKNOWN) &&
               col_letter(names ? txt(nam(names, rows[row].num)->text) : rows[row].text) < c) row++;
        CHECK(t[c] == row);
    }
}
static void name_is(const struct lib_row *r, unsigned kind, unsigned p, uint32_t num, uint32_t all, uint32_t songs)
{
    CHECK(r->kind == kind && r->num == num && r->songs == songs && songs && r->volume == 1 && !r->track && !r->disc && !r->len_s);
    if (num == all) { CHECK(r->flags == LIB_F_UNKNOWN && !*r->text && !*r->text2 && id_of(r)); return; }
    const struct li_name *o = nam(p, num);
    CHECK(r->id[0] == o->id[0] && r->id[1] == o->id[1]);
    if (kind == LIB_R_ARTIST && num == m.various) { CHECK(r->flags == LIB_F_VARIOUS && !*r->text); return; }
    CHECK(!strcmp(r->text, txt(o->text)));
    if (kind != LIB_R_ALBUM) { CHECK(!r->flags && !*r->text2 && !r->year); return; }
    CHECK(r->year == (o->text >> LI_YEAR & 255u ? 1900u + (o->text >> LI_YEAR & 255u) : 0u));
    char w[32] = "";
    if (o->link != LR_NONE && o->link != m.various) cut(txt(nam(LI_ARTISTS, o->link)->text), w, sizeof w);
    CHECK(!strcmp(r->text2, w) && r->flags == (o->link == m.various ? LIB_F_VARIOUS : 0));
}
static uint32_t count_of(int artist, int album, int genre) { pick(artist, album, genre, LI_BY_TITLE); return nmine; }
static uint64_t no_album[MAXN];                  /* by artist: that row's identity, everywhere the same */
/* the albums of an artist (and genre), in their order, from the sorted songs. An album's number, or for songs without: */
static void albums_are(unsigned kind, uint32_t a, uint32_t c, int artist, int genre)
{
    static uint32_t want[MAXN];
    uint32_t n = 0;
    pick(artist, -1, genre, LI_BY_ARTIST);
    for (uint32_t i = 0; i < nmine; i++)
        if (!i || rec(mine[i])->album != rec(mine[i - 1])->album) want[n++] = or_all(rec(mine[i])->album, m.albums);
    whole(kind, a, c, 5);
    CHECK(nrows == n);
    find_all(kind, a, c, 0);
    static struct lib_row keep[MAXN];
    memcpy(keep, rows, n * sizeof *keep);
    for (uint32_t i = 0; i < n; i++) {
        const struct lib_row *r = &keep[i];
        if (want[i] < m.albums) {
            name_is(r, LIB_R_ALBUM, LI_ALBUMS, want[i], m.albums, count_of(-1, (int)want[i], -1));
            continue;
        }
        CHECK(r->flags == LIB_F_UNKNOWN && r->kind == LIB_R_ALBUM && r->num > m.albums && id_of(r));
        CHECK(!no_album[artist] || no_album[artist] == id_of(r));
        no_album[artist] = id_of(r);
        pick(artist, (int)m.albums, -1, LI_BY_ARTIST);     /* opened: this artist's songs without an album */
        CHECK(r->songs == nmine);
        songs_are(LIB_L_ALBUM_SONGS, r->num);
    }
}

static void files_by_name(void);
static void check(int all)
{
    begin();
    memset(no_album, 0, sizeof no_album);
    pick(-1, -1, -1, LI_BY_TITLE);
    songs_are(LIB_L_SONGS, 0);
    letters_are(LIB_L_SONGS, 0, 0);
    find_all(LIB_L_SONGS, 0, 0, all);
    static struct lib_row top[MAXN];
    for (int k = 0; k < 3; k++) {                /* artists, albums, genres: every number that has songs, in order */
        static const uint8_t L[] = { LIB_L_ARTISTS, LIB_L_ALBUMS, LIB_L_GENRES }, P[] = { LI_ARTISTS, LI_ALBUMS, LI_GENRES },
                             K[] = { LIB_R_ARTIST, LIB_R_ALBUM, LIB_R_GENRE };
        const uint32_t names[] = { m.artists, m.albums, m.genres };
        whole(L[k], 0, 0, 7);
        uint32_t row = 0, ntop = nrows;
        letters_are(L[k], 0, P[k]);
        find_all(L[k], 0, 0, all);
        memcpy(top, rows, nrows * sizeof *top);
        for (uint32_t a = 0; a <= names[k]; a++) {
            uint32_t n = count_of(k == 0 ? (int)a : -1, k == 1 ? (int)a : -1, k == 2 ? (int)a : -1);
            if (!n) continue;
            CHECK(row < ntop);
            name_is(&top[row++], K[k], P[k], a, names[k], n);
            if (k == 0) {
                pick((int)a, -1, -1, LI_BY_ARTIST);
                songs_are(LIB_L_ARTIST_SONGS, a);
                find_all(LIB_L_ARTIST_SONGS, a, 0, 0);
                albums_are(LIB_L_ARTIST_ALBUMS, a, 0, (int)a, -1);
            } else if (k == 1) {
                pick(-1, (int)a, -1, LI_BY_ALBUM);
                songs_are(LIB_L_ALBUM_SONGS, a);
            } else {
                pick(-1, -1, (int)a, LI_BY_GENRE);
                songs_are(LIB_L_GENRE_SONGS, a);
                find_all(LIB_L_GENRE_SONGS, a, 0, 0);
                static uint32_t who[MAXN];
                uint32_t nw = 0;
                for (uint32_t i = 0; i < nmine; i++) if (!i || whose(mine[i]) != whose(mine[i - 1])) who[nw++] = or_all(whose(mine[i]), m.artists);
                whole(LIB_L_GENRE_ARTISTS, a, 0, 5);
                CHECK(nrows == nw);
                letters_are(LIB_L_GENRE_ARTISTS, a, LI_ARTISTS);
                find_all(LIB_L_GENRE_ARTISTS, a, 0, 0);
                static struct lib_row w[MAXN];
                memcpy(w, rows, nw * sizeof *w);
                for (uint32_t i = 0; i < nw; i++) {
                    name_is(&w[i], LIB_R_ARTIST, LI_ARTISTS, who[i], m.artists, count_of((int)who[i], -1, (int)a));
                    albums_are(LIB_L_GENRE_ALBUMS, a, who[i], (int)who[i], (int)a);
                }
            }
        }
        CHECK(row == ntop);
    }
    for (uint32_t i = 0; i <= m.artists; i++)     /* one for each artist, and nobody else's */
        for (uint32_t k = 0; k < i && no_album[i]; k++) CHECK(no_album[i] != no_album[k]);
    /* what the player asks */
    struct lib_list l = { LIB_L_SONGS, 1, 0, 0, 0 };
    for (uint32_t i = 0; i < m.songs; i += 1 + m.songs / 50u) {
        uint32_t num, path[LI_DEPTH], depth, d;
        struct lib_rec r;
        struct li_folder f;
        CHECK(lq_song(&q, &l, i, &num, &r) == LQ_OK && num == u32s(LI_BY_TITLE)[i] && !memcmp(&r, rec(num), sizeof r));
        CHECK(lq_folder(&q, r.folder, &f, path, LI_DEPTH, &depth) == LQ_OK && (int)f.cluster == song_file[num]->dir);
        d = depth;
        for (int k = song_file[num]->dir; k; k = dirs[k].parent) CHECK(d && path[--d] == pg_name_hash(dirs[k].name));
        CHECK(!d && (!depth || lq_folder(&q, r.folder, &f, path, depth - 1u, &d) == LQ_EINVAL));
    }
    files_by_name();
    /* what isn't there */
    const struct { uint8_t list; uint32_t a, b; } bad[] = {
        { 0, 0, 0 }, { LIB_L_FAVS, 0, 0 }, { LIB_L_PLAYLISTS, 0, 0 }, { LIB_L_PLAYLIST_SONGS, 0, 0 }, { 99, 0, 0 },
        { LIB_L_ARTIST_ALBUMS, m.artists + 1u, 0 }, { LIB_L_ARTIST_SONGS, 65535, 0 }, { LIB_L_ALBUM_SONGS, m.albums + 1u + m.art_albums, 0 },
        { LIB_L_ALBUM_SONGS, 65535, 0 }, { LIB_L_GENRE_ARTISTS, m.genres + 1u, 0 }, { LIB_L_GENRE_SONGS, 65535, 0 },
        { LIB_L_GENRE_ALBUMS, 0, 65535 }, { LIB_L_GENRE_ALBUMS, 65535, 0 } };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        struct lib_list w = { bad[i].list, 1, 0, bad[i].a, bad[i].b };
        uint32_t n = 3, len, row;
        uint32_t t[LIB_LETTERS_N];
        const uint32_t id[2] = { 1, 2 };
        CHECK(lq_len(&q, &w, &len) == LQ_EINVAL && lq_rows(&q, &w, 0, &n, rows, &len) == LQ_EINVAL && n == 0);
        CHECK(lq_find(&q, &w, id, 0, &row) == LQ_EINVAL && lq_letters(&q, &w, t) == LQ_EINVAL);
    }
    uint32_t n;
    struct lib_rec r;
    CHECK(lq_song(&q, &l, m.songs, &n, &r) == LQ_EINVAL);
    l.list = LIB_L_ALBUMS;
    CHECK(lq_song(&q, &l, 0, &n, &r) == LQ_EINVAL);
}

/* files found by their names, and what a favourite or a playlist entry means */
static void files_by_name(void)
{
    begin();
    const struct li_named *t = (const struct li_named *)(const void *)part[LI_BY_NAME];
    CHECK(x.part[LI_BY_NAME].bytes == m.songs * sizeof *t);
    for (uint32_t i = 1; i < m.songs; i++) CHECK(t[i - 1].name < t[i].name || (t[i - 1].name == t[i].name && t[i - 1].num < t[i].num));
    for (uint32_t i = 0; i < m.songs; i++) {
        const struct file *f = song_file[i];
        uint32_t h = pg_name_hash(f->name), at = LIB_NOROW, num, n = 0, first = LIB_NOROW;
        int e, seen = 0;
        while ((e = lq_named(&q, h, &at, &num)) > 0) { CHECK(rec(num)->name == h); seen += num == i; n++; }
        CHECK(!e && seen == 1);
        for (uint32_t k = 0; k < m.songs; k++) {
            if (rec(k)->name != h) continue;
            n--;
            if (rec(k)->size == rec(i)->size && first == LIB_NOROW) first = k;
        }
        CHECK(!n);
        uint64_t id = lib_song_id(dir_id(f->dir), h);
        struct lq_file w = { { (uint32_t)id, (uint32_t)(id >> 32) }, h, rec(i)->size, m.serial, { 0 } };
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == i);
        w.vol ^= 1u;                             /* the same place and size on another card */
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == i);
        w.size += 1000003u;                      /* another file there */
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == LIB_NOROW);
        w.vol ^= 1u;                             /* the tags were edited */
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == i);
        w.size = rec(i)->size;
        w.id[0] ^= 5u;                           /* moved to another folder */
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == first);
        w.vol ^= 1u;                             /* not on another card */
        CHECK(lq_match(&q, &w, &num) == LQ_OK && num == LIB_NOROW);
        for (int d = -1; d <= 1; d += 2) {       /* names next to it that aren't there */
            uint32_t none = h + (uint32_t)d, have = 0;
            for (uint32_t k = 0; k < m.songs; k++) have += rec(k)->name == none;
            at = LIB_NOROW;
            CHECK(lq_named(&q, none, &at, &num) == (have != 0));
        }
    }
    static const uint32_t ends[] = { 0, 1, 0x7FFFFFFFu, 0xFFFFFFFFu };
    for (unsigned i = 0; i < 4; i++) {
        uint32_t at = LIB_NOROW, num, have = 0;
        for (uint32_t k = 0; k < m.songs; k++) have += rec(k)->name == ends[i];
        CHECK(lq_named(&q, ends[i], &at, &num) == (have != 0));
    }
    if (!m.songs) return;
    uint64_t id = lib_song_id(dir_id(song_file[0]->dir), rec(0)->name);
    const struct lq_file w = { { (uint32_t)id, (uint32_t)(id >> 32) }, rec(0)->name, rec(0)->size, m.serial, { 0 } };
    uint32_t num;
    begin();
    ops = 0;
    CHECK(lq_match(&q, &w, &num) == LQ_OK);
    for (uint32_t f = 1, all = ops; f <= all; f++) {
        begin();
        ops = 0;
        fail_at = f;
        CHECK(lq_match(&q, &w, &num) == LQ_EIO);
        fail_at = 0;
    }
}

/* each read failing: an error, never a wrong row */
static void errors(void)
{
    static struct lib_row good[12], got[12];
    for (unsigned k = LIB_L_ARTISTS; k <= LIB_L_GENRE_ALBUMS; k++) {
        if (k == LIB_L_PLAYLISTS) continue;
        struct lib_list l = { (uint8_t)k, 1, 0, 0, 0 };
        if (k == LIB_L_GENRE_ALBUMS) {
            begin();
            whole(LIB_L_GENRE_ARTISTS, 0, 0, 12);
            l.b = rows[0].num;
        }
        uint32_t n = 12, len, row, lrow = 0;
        uint32_t t[LIB_LETTERS_N];
        begin();
        ops = 0;
        CHECK(lq_rows(&q, &l, 0, &n, good, &len) == LQ_OK);
        uint32_t have = n;
        if (n) CHECK(lq_find(&q, &l, good[n - 1u].id, 0, &lrow) == LQ_OK);
        CHECK(lq_letters(&q, &l, t) >= 0);
        for (uint32_t f = 1, all = ops; f <= all; f++) {
            begin();
            ops = 0;
            fail_at = f;
            n = 12;
            int a = lq_rows(&q, &l, 0, &n, got, &len), c = have ? lq_find(&q, &l, good[have - 1u].id, 0, &row) : LQ_OK, d = lq_letters(&q, &l, t);
            fail_at = 0;
            CHECK((a == LQ_EIO) + (c == LQ_EIO) + (d == LQ_EIO) == 1);
            CHECK(!memcmp(got, good, n * sizeof *got) && (a || n == have) && (c || !have || row == lrow));
        }
    }
}

static void page(const char *name, unsigned kind, uint32_t a, uint32_t first)
{
    struct lib_list l = { (uint8_t)kind, 0, 0, a, 0 };
    uint32_t n = 12, len, sum = 0, most = 0, tries = 0;
    for (uint32_t f = first; tries < 40; tries++, f += 12) {
        begin();
        nrd = 0;
        n = 12;
        CHECK(lq_rows(&q, &l, f, &n, rows, &len) == LQ_OK);
        if (!n) break;
        sum += nrd;
        if (nrd > most) most = nrd;
    }
    if (tries) printf("  a page of %s: %u reads, %u at most\n", name, sum / tries, most);
}

int main(int argc, char **argv)
{
    (void)argv;
    card(1200, 900);
    one_spelling = 0;
    if (argc == 1) {
        for (int n = 0; n < 40; n++) {
            what = "small volumes";
            card(1200, 900);
            mixed(1 + n % 12, n * n / 6);
            CHECK(build(0) == LB_OK);
            verify();
            check(n < 25);
        }
        what = "tidy";
        card(1200, 900);
        tidy(30, 9, 0);
        CHECK(build(0) == LB_OK);
        verify();
        check(1);
        what = "long names";                     /* cut between letters of one, two, three and four bytes */
        clear();
        for (int i = 0; i < 60; i++) {
            static const char *const letter[] = { "\xC3\xA9", "\xE5\xA4\x9C", "\xF0\x9F\x8E\xB5" };
            char name[40];
            snprintf(name, sizeof name, "%02d.mp3", i);
            struct tags_lib *t = &add_file(0, name)->t.text;
            for (int k = 0; k < i % 20; k++) strcat(t->artist, k % 2 ? "x" : "y");
            while (strlen(t->artist) < 24u + (unsigned)i % 17u) strcat(t->artist, letter[i % 3]);
            strcpy(t->album, t->artist);
        }
        volume();
        card(1200, 900);
        CHECK(build(0) == LB_OK);
        verify();
        check(1);
        what = "one name in many folders";       /* as 01.flac in every album; some copies have the same size */
        clear();
        for (int i = 0; i < 40; i++) {
            char name[40];
            snprintf(name, sizeof name, "Album %d", i);
            int d = add_dir(0, name);
            for (int k = 1; k < 4; k++) {
                snprintf(name, sizeof name, "%02d.flac", k);
                struct file *g = add_file(d, name);
                g->size = 1000u + (uint32_t)(i * 7 % 5);
                snprintf(g->t.text.title, 64, "Song %d", i * 4 + k);
            }
        }
        volume();
        card(1200, 900);
        CHECK(build(0) == LB_OK);
        verify();
        check(1);
        what = "each read failing";
        card(1200, 900);
        mixed(6, 120);
        CHECK(build(0) == LB_OK);
        verify();
        errors();
        puts("ok");
        return 0;
    }
    for (int one = 0; one < 2; one++) {
        what = "costs";
        alike = 0;
        card(LF_COPY(27648u), 27648u - 1u - 2u * LF_COPY(27648u));   /* (munix/libfile.h) */
        tidy(1700, 12, one);
        nfiles = 20000;
        volume();
        CHECK(build(0) == LB_OK);
        load();
        CHECK(!m.left_out);
        printf("%s: %u songs\n", one ? "20,000, one folder in random order" : "20,000, a folder an album", m.songs);
        page("all songs", LIB_L_SONGS, 0, 6000);
        page("artists", LIB_L_ARTISTS, 0, 60);
        page("albums", LIB_L_ALBUMS, 0, 600);
        page("an artist's songs", LIB_L_ARTIST_SONGS, 200, 0);
        page("an artist's albums", LIB_L_ARTIST_ALBUMS, 200, 0);
        page("an album's songs", LIB_L_ALBUM_SONGS, 700, 0);
        page("a genre's artists", LIB_L_GENRE_ARTISTS, 40, 0);
        begin();
        struct lib_list l = { LIB_L_SONGS, 0, 0, 0, 0 };
        uint32_t n = 1, len, row;
        CHECK(lq_rows(&q, &l, 15000, &n, rows, &len) == LQ_OK);
        nrd = 0;
        CHECK(lq_find(&q, &l, rows[0].id, 3, &row) == LQ_OK && row == 15000);
        printf("  a song found again without its row: %u reads\n", nrd);
        uint32_t sum = 0, most = 0;
        for (uint32_t i = 0; i < m.songs; i += 7) {
            const struct li_folder *d = (const struct li_folder *)(const void *)part[LI_FOLDERS] + rec(i)->folder;
            uint64_t id = lib_song_id(d->id[0] | (uint64_t)d->id[1] << 32, rec(i)->name);
            const struct lq_file w = { { (uint32_t)id, (uint32_t)(id >> 32) }, rec(i)->name, rec(i)->size, m.serial, { 0 } };
            begin();
            nrd = 0;
            CHECK(lq_match(&q, &w, &row) == LQ_OK && row == i);
            sum += nrd;
            if (nrd > most) most = nrd;
        }
        printf("  a file found by its name: %u.%u reads, %u at most\n", sum / (m.songs / 7u + 1u), sum * 10u / (m.songs / 7u + 1u) % 10u, most);
    }
    puts("ok");
    return 0;
}
