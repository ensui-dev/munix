/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for services/apps (built and driven by tools/tests/test_apps_host.py):
 *   test_app_loader sha FILE                       SHA-256 of FILE in uneven chunks, as hex
 *   test_app_loader place FILE ARENA ABI OUT       app_place() on FILE in an ARENA-byte arena (placet: with
 *                                                  APP_PLACE_TRUSTED, no hash); prints the result and
 *                                                  the layout (offsets in the arena), writes the arena to OUT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/app_loader.h"
#include "munix/sha256.h"

static unsigned char *slurp(const char *path, long *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)*n + 1);
    if (fread(b, 1, (size_t)*n, f) != (size_t)*n) { perror(path); exit(2); }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "sha")) {
        long n;
        unsigned char *b = slurp(argv[2], &n), d[32];
        struct sha256 s;
        sha256_init(&s);
        for (long at = 0, k = 1; at < n; at += k, k = k * 7 % 131 + 1)
            sha256_update(&s, b + at, (uint32_t)(at + k > n ? n - at : k));
        sha256_final(&s, d);
        for (int i = 0; i < 32; i++) printf("%02x", d[i]);
        printf("\n");
        free(b);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "check")) {
        long n;
        unsigned char *b = slurp(argv[2], &n);
        struct mapp_header h;
        int rc = app_check(b, (uint32_t)n, (uint32_t)strtoul(argv[3], 0, 0), &h);
        printf("rc %d %s\n", rc, app_load_error(rc));
        if (rc == APP_LOAD_OK) printf("type %u\nentry %u\n", h.type, h.entry);
        free(b);
        return 0;
    }
    int trusted = argc == 6 && !strcmp(argv[1], "placet");   /* app_place_ex with APP_PLACE_TRUSTED (K5) */
    if (argc != 6 || (strcmp(argv[1], "place") && !trusted)) {
        fprintf(stderr, "usage: see the source\n");
        return 2;
    }
    long n;
    unsigned char *file = slurp(argv[2], &n);
    uint32_t size = (uint32_t)strtoul(argv[3], 0, 0), abi = (uint32_t)strtoul(argv[4], 0, 0);
    unsigned char *arena = aligned_alloc(8, (size + 7u) & ~7u);
    memset(arena, 0xA5, size);
    memcpy(arena, file, (size_t)n < size ? (size_t)n : size);
    struct app_image img;
    memset(&img, 0, sizeof img);
    int rc = trusted ? app_place_ex(arena, size, (uint32_t)n, abi, &img, APP_PLACE_TRUSTED)
                     : app_place(arena, size, (uint32_t)n, abi, &img);
    printf("rc %d %s\n", rc, app_load_error(rc));
    if (rc == APP_LOAD_OK) {
        uintptr_t a = (uintptr_t)arena;
        printf("base_lo32 %u\n", (unsigned)(uint32_t)a);
        printf("code %lu\ndata %lu\nentry %lu\nstart %lu\nstack %lu\nstack_words %u\nregion %u\n",
               (unsigned long)(img.code - a), (unsigned long)(img.data - a), (unsigned long)(img.entry - a),
               (unsigned long)((uintptr_t)img.start - a), (unsigned long)((uintptr_t)img.stack - a), img.stack_words,
               img.region_size);
        printf("startsize %u\nregion_fields %lu %u\n", (unsigned)sizeof(struct app_start),
               (unsigned long)(img.start->region_base - a), img.start->region_size);
        printf("heap %lu %u\nperms %u\nabi %u\n", (unsigned long)(img.start->heap_base - a), img.start->heap_size,
               img.start->perms, img.start->abi);
    }
    FILE *o = fopen(argv[5], "wb");
    fwrite(arena, 1, size, o);
    fclose(o);
    free(arena);
    free(file);
    return 0;
}
