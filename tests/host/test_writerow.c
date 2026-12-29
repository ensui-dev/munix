/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T25's long row of writes (tests/images/t25/writerow.h): the places stay inside the file, the counts and the longest are right */
#include <stdio.h>
#include <string.h>
#include "writerow.h"

static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

int main(void)
{
    static uint32_t seen[16384];
    uint32_t ones = 0;
    for (uint32_t i = 0; i < WROW_WRITES; i++) {
        uint32_t n, s = wrow_place(i, 16384u, &n);
        CHECK((n == 1u || n == 8u) && s <= 16384u - n && (n == 1u || s % 8u == 0));
        ones += n == 1u;
        for (uint32_t k = 0; k < n && s + k < 16384u; k++) seen[s + k]++;
    }
    CHECK(ones == WROW_WRITES / 4u * 3u);
    for (uint32_t s = 0; s < 16384u; s++) CHECK(seen[s] >= 6u && seen[s] <= 49u);
    uint32_t n;
    CHECK(wrow_place(3, 32, &n) == 24u && n == 8u && wrow_place(7, 32, &n) == 24u && wrow_place(33, 32, &n) == 8u);

    struct wrow r = { 0 };
    struct wrow_top top[WROW_TOP] = { { 0 } };
    static const uint32_t us[] = { 1500, 10000, 10001, 20001, 50001, 100001, 200001, 900000, 1500, 20001 };
    for (uint32_t i = 0; i < 10u; i++) wrow_add(&r, top, i, us[i]);
    CHECK(r.done == 10u && r.most == 900000u && r.sum == 1313006u);
    CHECK(r.over[0] == 7u && r.over[1] == 6u && r.over[2] == 4u && r.over[3] == 3u && r.over[4] == 2u);
    CHECK(top[0].us == 900000u && top[0].at == 7u && top[1].at == 6u && top[2].at == 5u && top[3].at == 4u);
    CHECK(top[4].us == 20001u && top[4].at == 3u && top[5].us == 20001u && top[5].at == 9u);

    char t[96];
    r = (struct wrow){ .done = 75000, .most = 123456, .over = { 1234, 999, 99, 9, 0 }, .sum = 75000ull * 1700u };
    wrow_text(&r, 1, t);
    CHECK(!strcmp(t, " 1  75000   1700  123456 1234  999  99   9   0"));
    CHECK(strlen(WROW_HEAD) == strlen(t) && strlen(t) == 46u);
    r = (struct wrow){ 0 };
    wrow_text(&r, 8, t);
    CHECK(strlen(t) == strlen(WROW_HEAD));
    printf("BAD %d\n", bad);
    return bad != 0;
}
