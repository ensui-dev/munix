/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/search, driven by tools/tests/test_libsearch_host.py: what it finds in invented volumes
 * (test_libbuild.c's) against every name there, compared in another way; in slices of any size; each read failing.
 * Prints what a search costs. */
#define LIBBUILD_PARTS_ONLY
#pragma GCC diagnostic ignored "-Wunused-function"
#include "test_libbuild.c"
#include "munix/libsearch.h"

static struct lib_reader q;
static uint32_t qbuf[LQ_BUFS * 128 + 1];
static void begin(void) { memset(q.have, 0, sizeof q.have); q.x = &x; q.buf = qbuf; qbuf[LQ_BUFS * 128] = 0xC0FFEE11u; }

/* the characters as numbers, by the sorting key's bytes: another way through the same rules */
static uint32_t all_chars(const char *s, uint32_t *c)
{
    uint8_t k[200];
    uint32_t n = 0;
    col_key_from(s, 0, k, sizeof k);
    for (uint32_t i = 0; k[i]; n++) {
        uint32_t l = k[i] == 0x01 || k[i] == 0x62 ? 2 : k[i] == 0x63 || k[i] >= 0xE0 ? 3 : 1;
        for (c[n] = 0; l--; i++) c[n] = c[n] << 8 | k[i];
    }
    return n;
}
static int signs;                                /* they count: the text looked for has nothing else */
static uint32_t chars(const char *s, uint32_t *c)
{
    static const char like[] =                   /* a kana, then its plain one (generated from Unicode's decompositions) */
        "ぁあぃいぅうぇえぉおがかぎきぐくげけごこざさ"
        "じしずすぜせぞそだたぢちっつづつでてどとばは"
        "ぱはびひぴひぶふぷふべへぺへぼほぽほゃやゅゆ"
        "ょよゎわゔう";
    uint32_t n = all_chars(s, c), to = 0, l[200];
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = c[i];
        int sign = v < 0x64u ? v < 0x12u || v > 0x1Bu : v >> 8 == 0x01u || v >> 8 == 0x62u || v >> 16 == 0x63u;
        if ((sign && !signs) || v == 0xD8u || v == 0xD9u || (v >= 0xE00300u && v < 0xE00370u)) continue;
        if (v >= 0x80u && v < 0xE0u) for (unsigned k = 0; k < sizeof like - 1u; k += 6) {
            char two[4] = { like[k], like[k + 1], like[k + 2], 0 };
            CHECK(all_chars(two, l) == 1);
            if (l[0] != v) continue;
            memcpy(two, like + k + 3, 3);
            CHECK(all_chars(two, l) == 1);
            v = l[0];
            break;
        }
        c[to++] = v;
    }
    return to;
}
static int in(const uint32_t *k, uint32_t nk, const char *s)
{
    uint32_t c[200], n = chars(s, c);
    for (uint32_t i = 0; i + nk <= n; i++) if (!memcmp(c + i, k, nk * 4u)) return 1;
    return 0;
}

/* does a word of s begin with it? Another way: from each place that a sign stands before, as if the name began there */
static int sign_at(const char *p, uint32_t l)
{
    char one[5] = { 0 };
    uint32_t c[8];
    memcpy(one, p, l);
    int keep = signs;
    signs = 0;
    int is = all_chars(one, c) && !chars(one, c) && !(l == 2 && (uint8_t)p[0] >= 0xCC && (uint8_t)p[0] < 0xCE);
    signs = keep;
    return is || *p == ' ';
}
static int begins(const uint32_t *k, uint32_t nk, const char *s)
{
    uint32_t c[200];
    int start = 1;
    for (const char *p = s; *p;) {
        uint32_t l = 1;
        while (((uint8_t)p[l] & 0xC0) == 0x80) l++;
        if (start && chars(p, c) >= nk && !memcmp(c, k, nk * 4u)) return 1;
        if (signs) return 0;
        if (*p != '\'' && memcmp(p, "\xE2\x80\x99", l < 3 ? l : 3)) start = sign_at(p, l);
        p += l;
    }
    return 0;
}
/* the name at `place` with its reading: 2, 1, 0 as the search's own */
static int level(const uint32_t *k, uint32_t nk, uint32_t place)
{
    const char *s = txt(place), *t = s + (strlen(s) / 4u + 1u) * 4u;
    int read = place + strlen(s) / 4u + 1u < x.part[LI_TEXTS].bytes / 4u && *t == LI_READING;
    if (begins(k, nk, s) || (read && begins(k, nk, t + 1))) return 2;
    return in(k, nk, s) || (read && in(k, nk, t + 1));
}

static uint8_t want_hit[3][MAXN];
static uint32_t hits, texts_read, most_slice;
static int wanted(unsigned kinds, int l)
{
    unsigned w = kinds & (LS_BEGINS | LS_WITHIN);
    return l && (!w || (w & (l > 1 ? LS_BEGINS : LS_WITHIN)));
}
/* everything `s` finds, `slice` sectors at a time, is what is there, each once, songs in their order */
static void search(const char *s, unsigned kinds, uint32_t slice)
{
    struct ls_text k;
    struct ls_hit h = { 0, 0 };
    uint32_t c[200], nk = (signs = 0, chars(s, c)), at = 0, last = 0, left, n = 0, first = 1;
    if (!nk) { signs = 1; nk = chars(s, c); }
    CHECK(ls_text(&k, s) == (nk < LS_MOST ? nk : LS_MOST));
    if (nk > LS_MOST) nk = LS_MOST;
    memset(want_hit, 0, sizeof want_hit);
    for (uint32_t i = 0; nk && i < m.songs; i++) want_hit[0][i] = (kinds & LS_SONGS) && wanted(kinds, level(c, nk, lr_title(rec(i))));
    for (uint32_t i = 0; nk && i < m.artists; i++) want_hit[1][i] = (kinds & LS_ARTISTS) && i != m.various && wanted(kinds, level(c, nk, nam(LI_ARTISTS, i)->text & LR_TITLE_MAX));
    for (uint32_t i = 0; nk && i < m.albums; i++) want_hit[2][i] = (kinds & LS_ALBUMS) && wanted(kinds, level(c, nk, nam(LI_ALBUMS, i)->text & LR_TITLE_MAX));
    begin();
    hits = texts_read = most_slice = 0;
    while (at != LIB_NOROW) {
        uint32_t was = at, r0 = nrd;
        left = slice;
        int e = ls_next(&q, &k, kinds, &at, &left, &h);
        CHECK(e >= 0 && left <= slice && (at > was || slice < 2u));
        if (at == was) { slice++; continue; }    /* (a text over the end of a sector needs two) */
        texts_read += slice - left;
        if (nrd - r0 > most_slice) most_slice = nrd - r0;
        if (!e) continue;
        unsigned w = h.kind == LIB_R_SONG ? 0 : h.kind == LIB_R_ARTIST ? 1 : 2;
        CHECK(h.kind == LIB_R_SONG || h.kind == LIB_R_ARTIST || h.kind == LIB_R_ALBUM);
        if (!want_hit[w][h.num]) printf("'%s' finds kind %u number %u\n", s, h.kind, h.num);
        CHECK(want_hit[w][h.num] == 1);
        want_hit[w][h.num] = 2;
        if (!w) { CHECK(first || h.num > last); last = h.num; first = 0; }
        hits++;
    }
    for (unsigned w = 0; w < 3; w++) for (uint32_t i = 0; i < MAXN; i++) {
        if (want_hit[w][i] == 1) printf("'%s' misses kind %u number %u\n", s, w, i);
        CHECK(want_hit[w][i] != 1);
        n += want_hit[w][i] == 2;
    }
    CHECK(n == hits && qbuf[LQ_BUFS * 128] == 0xC0FFEE11u);
}
/* some letters out of a name that is there, or changed so that hardly anything has them */
static void some(char *to)
{
    const char *s = rnd(3) ? txt(lr_title(rec(rnd(m.songs)))) : m.artists ? txt(nam(LI_ARTISTS, rnd(m.artists))->text & LR_TITLE_MAX) : "x";
    uint32_t n = (uint32_t)strlen(s), a = n ? rnd(n) : 0, k = 0, most = 1u + rnd(12);
    while (a && ((uint8_t)s[a] & 0xC0) == 0x80) a--;
    while (s[a] == ' ') a++;
    while (s[a] && (k < most || ((uint8_t)s[a] & 0xC0) == 0x80)) to[k++] = s[a++];
    to[k] = 0;
    if (!rnd(6)) strcat(to, "q");
}
static void volumes(int rounds)
{
    char s[100];
    for (int i = 0; i < rounds; i++) {
        clear();
        if (i % 3) mixed(1 + (int)rnd(20), 1 + (int)rnd(400)); else tidy(1 + (int)rnd(20), 1 + (int)rnd(15), i & 1);
        volume();
        card(6000, 6000);
        CHECK(build(0) == LB_OK);
        load();
        search("", 7, 100);
        search("   ", 7, 100);
        search("a", 7, 1000);
        for (int k = 0; k < 25; k++) { some(s); search(s, (k % 4 ? 7u : 1u + rnd(7)) | rnd(4) * LS_BEGINS, k % 3 ? 1u + rnd(9) : 1000u); }
        some(s);                                 /* both groups together are what is found without them */
        uint32_t n[3];
        for (unsigned g = 0; g < 3; g++) { search(s, 7u | g * LS_BEGINS, 1u + rnd(9)); n[g] = hits; }
        CHECK(n[0] == n[1] + n[2]);
    }
}
static void named(void)                          /* what counts as the same */
{
    static const struct { const char *title, *find; int yes; } t[] = {
        { "\xC3\x89toile", "eto", 1 }, { "Etoile", "\xC3\xA9TO", 1 }, { "\xE3\x82\xA2\xE3\x82\xA4", "\xE3\x81\x84", 1 }, { "stra\xC3\x9F" "e", "asse", 1 }, { "\xC3\x86on", "eon", 1 },
        { "\xEF\xBC\xA1\xEF\xBC\xA2", "ab", 1 }, { "aab", "ab", 1 }, { "ab", "abc", 0 }, { "a b", "ab", 1 }, { "a b", "a B", 1 }, { "ab", "a b", 1 }, { "Don't", "dont", 1 }, { "QX/ZV", "qx zv", 1 }, { "!!!", "!!", 1 }, { "a!", "!", 1 }, { "a", "!", 0 },
        { "A-1", "a1", 1 }, { "e\xCC\x81toile", "\xC3\xA9t", 1 }, { "が", "か", 1 }, { "か", "が", 1 }, { "パン", "はん", 1 }, { "か\xE3\x82\x99く", "かく", 1 }, { "きゃっと", "きやつと", 1 },
        { "ヴィ", "うい", 1 }, { "は", "ま", 0 }, { "ー", "か", 0 }, { "た", "な", 0 }, { "123", "12", 1 }, { "x", "  X", 1 },
        { "ababac", "abac", 1 }, { "012345678901234567890123456789", "0123456789012345678901234567", 1 }, { "0123456789012345678901234", "012345678901234567890123x", 1 } };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        clear();
        struct file *f = add_file(0, "f.mp3");
        strcpy(f->t.text.title, t[i].title);
        volume();
        card(2000, 2000);
        CHECK(build(0) == LB_OK);
        load();
        search(t[i].find, LS_SONGS, 100);
        if (hits != (uint32_t)t[i].yes) printf("%s in %s\n", t[i].find, t[i].title);
        CHECK(hits == (uint32_t)t[i].yes);
    }
    static const struct { const char *title, *reading, *find; unsigned group; } g[] = {
        { "The Lanterns", "", "l", LS_BEGINS }, { "Blue Hour", "", "h", LS_BEGINS }, { "Blue Hour", "", "our", LS_WITHIN }, { "Blue Hour", "", "blueh", LS_BEGINS },
        { "Blue Hour", "", "eh", LS_WITHIN }, { "Song (Live)", "", "l", LS_BEGINS }, { "Kel-V", "", "v", LS_BEGINS }, { "QM/DT", "", "d", LS_BEGINS },
        { "It's", "", "s", LS_WITHIN }, { "It\xE2\x80\x99s", "", "s", LS_WITHIN }, { "'Hollows'", "", "h", LS_BEGINS }, { "My 'Hollows'", "", "h", LS_BEGINS },
        { "Rock 'n' Roll", "", "n", LS_BEGINS }, { "Salsa", "", "sa", LS_BEGINS }, { "aab", "", "ab", LS_WITHIN }, { "xab ab", "", "ab", LS_BEGINS },
        { "B2", "", "2", LS_WITHIN }, { "中村", "なかむら", "な", LS_BEGINS }, { "渡辺", "わたなべ", "な", LS_WITHIN }, { "中なか", "", "な", LS_WITHIN },
        { "中村な", "なかむら", "な", LS_BEGINS }, { "中村な", "らむ", "な", LS_WITHIN }, { "!!!", "", "!", LS_BEGINS }, { "a!", "", "!", LS_WITHIN } };
    for (unsigned i = 0; i < sizeof g / sizeof *g; i++) {
        clear();
        for (int after = 0; after < 2; after++) {        /* with another name behind it, and as the last one */
            struct file *f = add_file(0, after ? "g.mp3" : "f.mp3");
            strcpy(f->t.text.title, g[i].title);
            strcpy(f->t.text.sort[0], g[i].reading);
        }
        volume();
        card(2000, 2000);
        CHECK(build(0) == LB_OK);
        load();
        for (uint32_t slice = 1; slice < 4u; slice++) for (unsigned w = LS_BEGINS; w <= LS_WITHIN; w *= 2u) {
            search(g[i].find, LS_SONGS | w, slice);
            if (hits != (w == g[i].group ? 2u : 0u)) printf("%s in %s: %u in group %u\n", g[i].find, g[i].title, hits, w);
            CHECK(hits == (w == g[i].group ? 2u : 0u));
        }
    }
    clear();                                     /* an empty card */
    volume();
    CHECK(build(0) == LB_OK);
    load();
    search("a", 7, 100);
    CHECK(!hits);
}
/* another way a name may have the letters (ls_more): asked only where the name hasn't them as they are wanted, never for
   a reading, and its answer counts as the name's own */
static int m_ready, m_texts, m_asked, m_wrong;
static int m_text(void *ctx, const struct ls_text *k) { CHECK(ctx == &m_ready && k->n); m_texts++; return m_ready; }
static int m_has(void *ctx, const char *name)
{
    CHECK(ctx == &m_ready);
    m_asked++;
    if (*name == LI_READING) m_wrong++;
    return !strcmp(name, "村") ? 2 : !strcmp(name, "中村") ? 1 : 0;
}
static void more(void)
{
    static const struct { const char *title, *reading, *find; int ready; unsigned group; } t[] = {
        { "村", "", "む", 1, LS_BEGINS }, { "中村", "", "む", 1, LS_WITHIN }, { "村", "", "む", 0, 0 }, { "川", "", "む", 1, 0 },
        { "村", "そん", "む", 1, LS_BEGINS }, { "中村", "むら", "む", 1, LS_BEGINS }, { "中村", "なかむら", "む", 1, LS_WITHIN },
        { "村", "", "!", 1, 0 }, { "むら", "", "む", 1, LS_BEGINS } };
    const struct ls_more way = { m_text, m_has, &m_ready };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        clear();
        struct file *f = add_file(0, "f.mp3");
        strcpy(f->t.text.title, t[i].title);
        strcpy(f->t.text.sort[0], t[i].reading);
        volume();
        card(2000, 2000);
        CHECK(build(0) == LB_OK);
        load();
        m_ready = t[i].ready;
        for (unsigned w = 0; w <= LS_WITHIN; w += LS_BEGINS) {
            struct ls_text k;
            struct ls_hit h;
            uint32_t at = 0, left = 1000, n = 0;
            begin();
            ls_text(&k, t[i].find);
            CHECK(!k.more);
            k.more = &way;
            m_asked = m_wrong = m_texts = 0;
            while (at != LIB_NOROW) n += ls_next(&q, &k, LS_SONGS | w, &at, &left, &h) > 0;
            CHECK(n == (uint32_t)(t[i].group && (!w || w == t[i].group)) && !m_wrong);
            CHECK((m_ready && m_texts) || !m_asked);
            CHECK(strcmp(t[i].find, "!") || !m_texts);           /* (signs: nothing to ask) */
        }
    }
}
static void failing(void)
{
    struct ls_text k;
    struct ls_hit h;
    clear();
    tidy(20, 10, 0);
    volume();
    card(6000, 6000);
    CHECK(build(0) == LB_OK && ls_text(&k, "a") == 1);
    uint32_t n = 0;
    for (uint32_t i = 1;; i++) {
        uint32_t at = 0, left = 1000;
        int e = 0;
        begin();
        fail_at = ops + i;
        for (uint32_t j = 0; j < 20u && e >= 0 && at != LIB_NOROW; j++) e = ls_next(&q, &k, 7, &at, &left, &h);
        int over = ops < fail_at;
        fail_at = 0;
        if (over) break;
        CHECK(e == LQ_EIO);
        n++;
    }
    CHECK(n > 10u);
}
static void cost(int albums)
{
    static const char *const s[] = { "a", "lo", "love", "nothing has this" };
    clear();
    tidy(albums, 12, 0);
    volume();
    card(9000, 9000);
    CHECK(build(0) == LB_OK);
    load();
    printf("%u songs, %u sectors of texts\n", m.songs, (x.part[LI_TEXTS].bytes + 511u) / 512u);
    for (unsigned i = 0; i < 4; i++) {
        struct ls_text k;
        struct ls_hit h;
        uint32_t at = 0, left = 0xFFFFFFu, r0, n = 0;
        search(s[i], 7, 1000000);
        begin();
        ls_text(&k, s[i]);
        r0 = nrd;
        while (n < 12u && ls_next(&q, &k, 7, &at, &left, &h) > 0) n++;
        printf("  '%s': %u found, all with ", s[i], hits);
        printf("the first %u after %u reads; ", n, nrd - r0);
        r0 = nrd;
        while (at != LIB_NOROW) (void)ls_next(&q, &k, 7, &at, &left, &h);
        printf("%u more to the end", nrd - r0);
        for (unsigned w = LS_BEGINS; w <= LS_WITHIN; w *= 2u) {
            begin();
            r0 = nrd;
            n = at = 0;
            while (at != LIB_NOROW) n += ls_next(&q, &k, 7u | w, &at, &left, &h) > 0;
            printf("; %s: %u, %u reads", w == LS_BEGINS ? "begin with it" : "the others", n, nrd - r0);
        }
        puts("");
    }
}

int main(void)
{
    named();
    more();
    volumes(30);
    failing();
    cost(100);
    cost(330);
    puts("ok");
    return 0;
}
