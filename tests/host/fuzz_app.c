/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer target for the app loader (services/apps): the input is a .mapp file as read from the card. The body
 * hash is fixed up first (the fuzzer would otherwise never get past it), then app_place() runs in a 16 KiB arena.
 * Build: clang -fsanitize=fuzzer,address,undefined (tools/fuzz_modules.sh app).
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "munix/app_loader.h"
#include "munix/sha256.h"

#define ARENA 0x4000u
static uint64_t arena[ARENA / 8];

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > ARENA)
        return 0;
    uint8_t *a = (uint8_t *)arena;
    memset(a, 0xA5, ARENA);
    memcpy(a, data, size);
    if (size >= sizeof(struct mapp_header)) {
        struct sha256 s;
        sha256_init(&s);
        sha256_update(&s, a + sizeof(struct mapp_header), (uint32_t)(size - sizeof(struct mapp_header)));
        sha256_final(&s, ((struct mapp_header *)a)->sha256);
    }
    struct app_image img;
    int rc = app_place(a, ARENA, (uint32_t)size, SYS_ABI_VERSION, &img);
    if (rc == APP_LOAD_OK) {
        /* everything it hands back lies inside the arena */
        uintptr_t lo = (uintptr_t)a, hi = lo + ARENA;
        if (img.entry < lo || img.entry >= hi || (uintptr_t)img.stack < lo ||
            (uintptr_t)img.stack + img.stack_words * 4u > hi || img.start->heap_base < lo ||
            img.start->heap_base + img.start->heap_size > hi)
            abort();
    }
    return 0;
}
