/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/kanjiread, driven by tools/tests/test_kanjiread_host.py.
 *   ask TABLE: lines "letters TAB name" from stdin, each answered with kr_has (or -: nothing to look for)
 *   cost TABLE: the same lines; prints the reads for going through all names with each of the letters
 *   bad TABLE: opens it and asks with every byte of it changed once, and with each read failing */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/kanjiread.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static uint8_t *file;
static uint32_t sectors, reads, fail;
static int rd(void *ctx, uint32_t s, void *dst)
{
    (void)ctx;
    if (++reads == fail || s >= sectors) return -1;
    memcpy(dst, file + 512u * s, 512);
    return 0;
}
static struct kanjiread r = { .read = rd, .next = ls_char };
static char name[200000][100];

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    FILE *f = fopen(argv[2], "rb");
    CHECK(f && !fseek(f, 0, SEEK_END));
    sectors = (uint32_t)ftell(f) / 512u;
    rewind(f);
    file = malloc(sectors * 512u);
    CHECK(file && fread(file, 512, sectors, f) == sectors);
    fclose(f);
    struct ls_text k;
    char line[400];
    if (!strcmp(argv[1], "ask")) {
        CHECK(!kr_open(&r));
        while (fgets(line, sizeof line, stdin)) {
            char *t = strchr(line, '\t');
            CHECK(t);
            *t++ = 0;
            t[strcspn(t, "\n")] = 0;
            ls_text(&k, line);
            if (kr_text(&r, &k)) printf("%d\n", kr_has(&r, t)); else puts("-");
        }
    } else if (!strcmp(argv[1], "cost")) {
        uint32_t n = 0;
        CHECK(!kr_open(&r) && fgets(line, sizeof line, stdin));
        while (n < 200000u && fgets(name[n], sizeof name[0], stdin)) { name[n][strcspn(name[n], "\n")] = 0; n++; }
        line[strcspn(line, "\n")] = 0;
        for (char *q = strtok(line, " "); q; q = strtok(0, " ")) {
            uint32_t found = 0, a = reads;
            ls_text(&k, q);
            CHECK(kr_text(&r, &k));
            uint32_t b = reads;
            for (uint32_t i = 0; i < n; i++) found += kr_has(&r, name[i]) != 0;
            printf("%s: %u reads for the letters, %u for %u names, %u found\n", q, b - a, reads - b, n, found);
        }
    } else {
        static const char *const q[] = { "な", "かつ", "なかむらわたる" };
        uint32_t seed = 1, opened = 0;
        for (uint32_t i = 0; i < sectors * 512u; i++) {
            uint8_t was = file[i];
            file[i] = (uint8_t)(was ^ (1u + (seed = seed * 1103515245u + 12345u) % 255u));
            if (!kr_open(&r)) {
                opened++;
                ls_text(&k, q[i % 3u]);
                if (kr_text(&r, &k)) { int g = kr_has(&r, "中村学校々渡"); CHECK(g >= 0 && g <= 2); }
            }
            file[i] = was;
        }
        for (fail = 1; fail < 60u; fail++) {
            reads = 0;
            if (kr_open(&r)) continue;
            ls_text(&k, "なか");
            if (kr_text(&r, &k)) (void)kr_has(&r, "中村渡");
            uint32_t at = fail;
            fail = 0;                            /* the next try has it all */
            CHECK(kr_text(&r, &k) && kr_has(&r, "中村") == 2);
            fail = at;
        }
        CHECK(opened);
    }
    puts("ok");
    return 0;
}
