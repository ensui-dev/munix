/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of the library's name order (services/library/collate.c), driven by tools/tests/test_collate_host.py: names
 * in their right order, their letters, and on random names that it is an order and that the letter follows it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/collate.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)
static const struct { const char *s; unsigned l; } right[] = {
    { "", 0 }, { "(Intro)", 0 }, { "007", 0 }, { "1999", 0 }, { "50 Cups", 0 }, { "[x]", 0 }, { "×", 0 }, { "「あ」", 0 },
    { "Aa", 1 }, { "Æon", 1 }, { "Ähnlich", 1 }, { "Aim", 1 }, { "Åre", 1 }, { "azz", 1 }, { "Beach", 2 }, { "Bjölm", 2 },
    { "blub", 2 }, { "Ｃup", 3 }, { "Édel", 5 }, { "Edit", 5 }, { "Łoma", 12 }, { "Loop", 12 }, { "Œuvre", 15 }, { "Of", 15 },
    { "ØP", 15 }, { "strasse", 19 }, { "straße", 19 }, { "Strassen", 19 }, { "The Wug", 20 }, { "zz", 26 }, { "Żz", 26 },
    { "あい", 27 }, { "アウ", 27 }, { "お", 27 }, { "か", 28 }, { "ガ", 28 }, { "かあさ", 28 }, { "カード", 28 }, { "がか", 28 },
    { "カギ", 28 }, { "そ", 29 }, { "ど", 30 }, { "ナ", 31 },
    { "はは", 32 }, { "はば", 32 }, { "ばは", 32 }, { "ぱは", 32 }, { "はひ", 32 }, { "ぽ", 32 }, { "モ", 33 }, { "ゃ", 34 }, { "ヨ", 34 }, { "ろ", 35 }, { "わ", 36 }, { "ん", 36 }, { "Ωmega", 37 },
    { "Слово", 37 }, { "々", 37 }, { "夜空", 37 }, { "日本", 37 }, { "한", 37 }, { "𝄞", 37 },
};
#define N (sizeof right / sizeof right[0])

static int keyed(const char *a, const char *b)    /* the keys never say another order than col_cmp */
{
    unsigned char x[COL_KEY], y[COL_KEY];
    col_key(a, x);
    col_key(b, y);
    int k = memcmp(x, y, COL_KEY), c = col_cmp(a, b);
    return !k || (k < 0) == (c < 0);
}
static int qcmp(const void *a, const void *b) { return col_cmp(*(char *const *)a, *(char *const *)b); }

/* each text as its characters, for the test that knows Unicode's tables */
static int spelled(int n, char **s)
{
    for (int i = 1; i < n; i++) {
        struct col_walk w = { (const unsigned char *)s[i], 0, 0, 0 };
        for (unsigned c; (c = col_next(&w)) != 0;) printf("%x.%u ", c, (unsigned)w.mark);
        puts("");
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) return spelled(argc, argv);
    for (unsigned i = 0; i < N; i++) {
        if (col_letter(right[i].s) != right[i].l) { printf("%s: letter %u\n", right[i].s, col_letter(right[i].s)); return 1; }
        for (unsigned j = 0; j < N; j++) {
            int c = col_cmp(right[i].s, right[j].s);
            CHECK(keyed(right[i].s, right[j].s));
            if ((i < j) != (c < 0) || (i == j) != (c == 0)) { printf("%s / %s: %d\n", right[i].s, right[j].s, c); return 1; }
        }
    }
    CHECK(col_cmp("  abc", "abd") < 0 && col_cmp("abc", "ABC") > 0 && col_cmp("ABC", "abd") < 0);
    CHECK(col_cmp("カ", "か") != 0 && col_cmp("カa", "かb") < 0 && col_cmp("かa", "カb") < 0);
    CHECK(col_cmp("きやく", "きゃく") > 0 && col_cmp("きゃく", "ぎやく") < 0 && col_cmp("ラーメン", "らあめん") < 0);
    CHECK(col_cmp("ﾗｰﾒﾝ", "ラーメン") != 0 && col_cmp("ﾗｰﾒﾝa", "ラーメンb") < 0 && col_cmp("ラーメンa", "ﾗｰﾒﾝb") < 0);
    /* random: every byte string, whole characters or not */
    enum { M = 3000 };
    static char buf[M][24];
    static char *p[M];
    srand(5);
    for (int i = 0; i < M; i++) {
        p[i] = buf[i];
        int n = rand() % 9, k = 0;
        while (n--) {
            unsigned r = (unsigned)rand() % 10u, c = (unsigned)rand();
            if (r < 4) buf[i][k++] = (char)(' ' + c % 95u);
            else if (r < 6) { buf[i][k++] = (char)(0xC3 + c % 3u); buf[i][k++] = (char)(0x80 + (c >> 8) % 64u); }
            else if (r < 9) { buf[i][k++] = (char)0xE3; buf[i][k++] = (char)(0x80 + c % 4u); buf[i][k++] = (char)(0x80 + (c >> 8) % 64u); }
            else buf[i][k++] = (char)(1u + c % 255u);
            if (k > 19) break;
        }
        buf[i][k] = 0;
    }
    qsort(p, M, sizeof p[0], qcmp);
    for (int i = 0; i + 1 < M; i++) {
        CHECK(col_cmp(p[i], p[i + 1]) <= 0 && col_cmp(p[i + 1], p[i]) >= 0);
        CHECK(col_letter(p[i]) <= col_letter(p[i + 1]) && col_letter(p[i + 1]) < COL_LETTERS);
        CHECK((col_cmp(p[i], p[i + 1]) == 0) == !strcmp(p[i], p[i + 1]));
    }
    for (int i = 0; i < 2000000; i++) {          /* the order holds between any two, not only neighbours */
        int a = rand() % M, b = rand() % M, c = col_cmp(p[a], p[b]);
        CHECK(keyed(p[a], p[b]));
        CHECK(a < b ? c <= 0 : a > b ? c >= 0 : c == 0);
    }
    puts("ok");
    return 0;
}
