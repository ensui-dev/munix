/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * App loader (specs architecture.md § 5.2, steps 1 and 3): checks a .mapp container (munix/mapp.h) and lays the app
 * out in its arena, in place. The caller reads the whole file to the start of the arena; the loader checks it,
 * relocates the code and data images where they lie, zeroes the bss, the heap and the stack and writes the start
 * block. The arena becomes the task's region:
 *
 *     header | code | data | bss | start block | heap ... | stack (top)
 *
 * The relocation words sit after the data image in the file; the bss is zeroed over them once they are applied.
 * Creating the task (step 4) is the caller's: entry, stack and region come back in struct app_image.
 */
#ifndef MUNIX_APP_LOADER_H
#define MUNIX_APP_LOADER_H

#include <stdint.h>
#include "munix/mapp.h"
#include "munix/app.h"

enum {
    APP_LOAD_OK = 0,
    APP_LOAD_EFORMAT = -1,              /* not a .mapp, another container version or type, inconsistent sizes */
    APP_LOAD_EABI = -2,                 /* built for another ABI major, or a newer minor than the system's */
    APP_LOAD_EHASH = -3,                /* the body's SHA-256 does not match */
    APP_LOAD_ENOMEM = -4,               /* does not fit the arena */
    APP_LOAD_ERELOC = -5,               /* a relocation outside its image */
    APP_LOAD_EUNSAFE = -6,              /* a confined app whose code could leave its memory */
};

struct app_image {
    struct mapp_header h;               /* a copy: the arena copy belongs to the app once it runs */
    uintptr_t code, data;               /* load addresses of the two images */
    uintptr_t entry;                    /* _start, Thumb bit set */
    struct app_start *start;            /* in the arena; the caller may fix perms and the window size */
    uint32_t *stack;                    /* lowest word */
    uint32_t stack_words;
    uintptr_t region_base;              /* = the arena */
    uint32_t region_size;
    uintptr_t pool_base;                /* MAPP_F_POOL: the rest of the arena, in whole KiB; size 0: no such app, or no rest */
    uint32_t pool_size;
};

/* a container of either type at `file` (len bytes): magic, version, ABI, sizes against len, SHA-256 of the body;
   *h gets a copy of the header. For a VM module (MAPP_TYPE_WASM) the module is file + sizeof *h, h->entry bytes. */
int app_check(const void *file, uint32_t len, uint32_t abi, struct mapp_header *h);
/* the file (len bytes) lies at the start of the arena, which is 8-byte aligned; abi = the system's
   SYS_ABI_VERSION. On success *img describes the laid-out app. */
int app_place(void *arena, uint32_t arena_size, uint32_t len, uint32_t abi, struct app_image *img);
/* the same; with APP_PLACE_TRUSTED the SHA-256 is not computed, because the caller has verified these very bytes (design review
   K5: the bundled UI app is hashed once a boot, later loads are checked against the resource store's CRC-32) */
#define APP_PLACE_TRUSTED 1u
#define APP_PLACE_SERVICE 2u                    /* takes MAPP_TYPE_SERVICE containers, and only those */
/* the guard zone (k_user_def.guard, a multiple of 8) that has to fit between an app and its pool */
#define APP_PLACE_GUARD(bytes) ((uint32_t)(bytes) << 8)
int app_place_ex(void *arena, uint32_t arena_size, uint32_t len, uint32_t abi, struct app_image *img, unsigned flags);
const char *app_load_error(int e);

/* the memory an app needs in all, for a list that says so before anything is loaded: with an arena of this size (a multiple
   of 8) app_place has room for it, with 8 bytes less it hasn't */
static inline uint64_t app_need(const struct mapp_header *h)
{
    uint64_t end = (sizeof *h + (uint64_t)h->code_size + h->data_size + h->bss_size + 7u) & ~(uint64_t)7u;
    return (end + sizeof(struct app_start) + h->stack_size + 7u) & ~(uint64_t)7u;
}

#endif
