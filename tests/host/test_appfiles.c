/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/appfiles with the real file system and the real app loader, on volumes made by test_appfiles_host.py:
   test_appfiles VOLUME ARENA MAX EXPECTED. EXPECTED: a line per app, "why|name|file's path or -", in the list's order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appfiles.h"
#include "munix/app_loader.h"
#include "munix/sysno.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static FILE *img;
static int fail_at = -1, reads, largest;
static struct fs_vol v;
static int swap_at = -1;
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (reads == swap_at) v.gen += 2;            /* another card in the middle of it */
    if (reads++ == fail_at) return -1;
    if ((int)n > largest) largest = (int)n;
    return fseek(img, (long)lba * 512, SEEK_SET) || fread(buf, 512, n, img) != n ? -1 : 0;
}
static struct fs_dir dir;
static struct fs_entry ent;
static uint32_t sect[128];
static struct app_item f[64];

int main(int argc, char **argv)
{
    if (argc == 1) return printf("%u\n", (unsigned)sizeof(struct app_start)) < 0;     /* (wider here than on the device) */
    if (argc == 2) {                             /* a root folder whose first cluster, with 4 files, names itself as the next */
        int r;
        unsigned n = 0;
        if (!(img = fopen(argv[1], "rb"))) return 2;
        CHECK(fs_mount(&v, rd, 0, 0, 0xFFFFFFFFu) == FS_OK && fs_opendir(&v, &dir, 0) == FS_OK);
        while ((r = fs_readdir(&dir, &ent)) > 0) n++;
        CHECK(r == FS_ERANGE && n == 4);        /* each file of the lap once */
        printf("%s\n", bad ? "BAD" : "OK");
        return bad;
    }
    if (argc != 5 || !(img = fopen(argv[1], "rb"))) return 2;
    uint32_t arena = (uint32_t)atoi(argv[2]);
    uint8_t *mem = aligned_alloc(8, arena), *want = malloc(1u << 20);
    static uint32_t places[APPS_MAX];
    struct appfiles a = { .f = f, .max = (uint16_t)atoi(argv[3]), .arena = arena, .bare = 1, .allow = MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_FONT,
                          .abi = SYS_ABI_VERSION, .dir = &dir, .ent = &ent, .sect = sect, .place = places };
    CHECK(fs_mount(&v, rd, 0, 0, 0xFFFFFFFFu) == FS_OK);
    reads = 0;                                   /* (without the mount's) */
    CHECK(appfiles_scan(&a, &v, 1) == FS_OK);
    int scan_reads = reads;
    for (unsigned k = 0; k < a.n; k++) CHECK(places[k] == APPFILES_PLACE(&f[k]));
    FILE *x = fopen(argv[4], "r");
    char line[600];
    unsigned i = 0, more = 0;
    while (fgets(line, sizeof line, x)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] == '+') { more = (unsigned)atoi(line + 1); continue; }
        char *name = strchr(line, '|') + 1, *path = strchr(name, '|') + 1;
        path[-1] = 0;
        if (i >= a.n) { printf("missing: %s\n", name); bad++; break; }
        if (f[i].why != atoi(line) || strcmp(f[i].name, name) || f[i].vol != 1) {
            printf("%u: %u|%s, wanted %s|%s\n", i, f[i].why, f[i].name, line, name);
            bad++;
        }
        CHECK(f[i].name[0] != '=' || !strcmp(f[i].version, f[i].name + 1));   /* (an app called =X says it is version X) */
        if (f[i].why == APP_WHY_OK) {            /* it loads, whole and unchanged, and the loader takes it */
            FILE *w = fopen(path, "rb");
            size_t len = fread(want, 1, 1u << 20, w);
            fclose(w);
            struct app_image im;
            memset(mem, 0xAA, arena);
            largest = 0;
            CHECK(appfiles_load(&v, &f[i], mem, arena) == (int32_t)len && !memcmp(mem, want, len));
            CHECK(largest <= 64);
            CHECK(app_place(mem, arena, (uint32_t)len, SYS_ABI_VERSION, &im) == APP_LOAD_OK);
            CHECK(im.h.perms == f[i].perms && (!f[i].version[0] || !strcmp(im.h.app_version, f[i].version)));
            /* a buffer one sector short, a card that fails, one that is swapped at any read */
            uint32_t whole = ((uint32_t)len + 511u) & ~511u;
            CHECK(appfiles_load(&v, &f[i], mem, whole) == (int32_t)len);
            CHECK(appfiles_load(&v, &f[i], mem, whole - 1u) == FS_ENOSPC);
            reads = 0;
            CHECK(appfiles_load(&v, &f[i], mem, arena) == (int32_t)len);
            int n = reads;
            for (int k = 0; k < n; k++) {
                reads = 0; fail_at = k; v.fat_cached = 0xFFFFFFFFu;
                CHECK(appfiles_load(&v, &f[i], mem, arena) < 0);
                fail_at = -1; reads = 0; swap_at = k; v.fat_cached = 0xFFFFFFFFu;
                uint32_t g = v.gen;
                CHECK(appfiles_load(&v, &f[i], mem, arena) == FS_ESTALE);
                swap_at = -1; v.gen = g;
            }
            v.changes++; CHECK(appfiles_load(&v, &f[i], mem, arena) == FS_ESTALE); v.changes--;
            struct app_item w1 = f[i]; w1.cluster = 0; CHECK(appfiles_load(&v, &w1, mem, arena) == FS_ERANGE);
            w1.cluster = v.clusters + 2u; CHECK(appfiles_load(&v, &w1, mem, arena) == FS_ERANGE);
            w1.cluster = v.clusters + 1u; w1.how = APP_ITEM_RUN; w1.size = 40000; CHECK(appfiles_load(&v, &w1, mem, arena) == FS_ERANGE);
        } else if (f[i].why == APP_WHY_BIG && path[0] != '-') {      /* what the list calls too big, the loader does too */
            FILE *w = fopen(path, "rb");
            size_t len = fread(want, 1, 1u << 20, w);
            fclose(w);
            struct app_image im;
            if (len <= arena) {
                memcpy(mem, want, len);
                CHECK(app_place(mem, arena, (uint32_t)len, SYS_ABI_VERSION, &im) == APP_LOAD_ENOMEM);
            }
        }
        i++;
    }
    CHECK(i == a.n && a.more == more);
    /* the card fails at any read of the walk: an error or a shorter list, never anything else */
    for (int k = 0; k < scan_reads; k++) {
        a.n = a.more = 0;
        reads = 0; fail_at = k; v.fat_cached = 0xFFFFFFFFu;
        int r = appfiles_scan(&a, &v, 1);
        int lost = 0;
        for (unsigned j = 0; j < a.n; j++) lost += f[j].why == APP_WHY_READ;
        CHECK(r < 0 || lost == 1 || a.more);     /* (a full list may have left just that one out) */
    }
    fclose(x);
    fclose(img);
    free(mem);
    free(want);
    if (bad) return 1;
    printf("APPFILES OK %u\n", i);
    return 0;
}
