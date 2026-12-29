/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* App loader: munix/app_loader.h. Nothing in the file is trusted: every size and offset is checked before use. */
#include "munix/app_loader.h"
#include "munix/sha256.h"

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

const char *app_load_error(int e)
{
    switch (e) {
    case APP_LOAD_OK: return "OK";
    case APP_LOAD_EFORMAT: return "NOT AN APP";
    case APP_LOAD_EABI: return "WRONG ABI";
    case APP_LOAD_EHASH: return "HASH MISMATCH";
    case APP_LOAD_ENOMEM: return "TOO BIG";
    case APP_LOAD_ERELOC: return "BAD RELOCATION";
    default: return "?";
    }
}

int app_check(const void *file, uint32_t len, uint32_t abi, struct mapp_header *hp)
{
    const uint8_t *a = (const uint8_t *)file;
    struct mapp_header h;
    if (len < sizeof h)
        return APP_LOAD_EFORMAT;
    for (unsigned i = 0; i < sizeof h; i++)
        ((uint8_t *)&h)[i] = a[i];
    if (h.magic != MAPP_MAGIC || h.version != MAPP_VERSION || (h.type != MAPP_TYPE_APP && h.type != MAPP_TYPE_WASM))
        return APP_LOAD_EFORMAT;
    if ((h.abi >> 16) != (abi >> 16) || (h.abi & 0xFFFFu) > (abi & 0xFFFFu))
        return APP_LOAD_EABI;
    uint64_t body = (uint64_t)h.code_size + h.data_size + (uint64_t)h.nrel * 4u;
    if ((h.code_size | h.data_size | h.bss_size) & 3u || sizeof h + body != len)
        return APP_LOAD_EFORMAT;
    if (h.type == MAPP_TYPE_WASM && (h.data_size || h.bss_size || h.nrel || h.entry > h.code_size ||
                                     h.entry + 4u <= h.code_size || h.entry < 8u))
        return APP_LOAD_EFORMAT;
    struct sha256 s;
    uint8_t d[32];
    sha256_init(&s);
    sha256_update(&s, a + sizeof h, (uint32_t)body);
    sha256_final(&s, d);
    unsigned diff = 0;
    for (unsigned i = 0; i < 32; i++)
        diff |= d[i] ^ h.sha256[i];
    if (diff)
        return APP_LOAD_EHASH;
    *hp = h;
    return APP_LOAD_OK;
}

int app_place(void *arena, uint32_t arena_size, uint32_t len, uint32_t abi, struct app_image *img)
{
    return app_place_ex(arena, arena_size, len, abi, img, 0);
}

#if defined(__arm__)
_Static_assert(sizeof(struct app_start) == 36, "tools/appfit.py counts a 36-byte start block");
#endif

int app_place_ex(void *arena, uint32_t arena_size, uint32_t len, uint32_t abi, struct app_image *img, unsigned flags)
{
    uint8_t *a = (uint8_t *)arena;
    struct mapp_header h;
    if ((uintptr_t)a & 7u)
        return APP_LOAD_ENOMEM;
    if (len < sizeof h || len > arena_size)
        return len < sizeof h ? APP_LOAD_EFORMAT : APP_LOAD_ENOMEM;
    for (unsigned i = 0; i < sizeof h; i++)
        ((uint8_t *)&h)[i] = a[i];
    if (h.magic != MAPP_MAGIC || h.version != MAPP_VERSION ||
        h.type != (flags & APP_PLACE_SERVICE ? MAPP_TYPE_SERVICE : MAPP_TYPE_APP))
        return APP_LOAD_EFORMAT;
    if ((h.abi >> 16) != (abi >> 16) || (h.abi & 0xFFFFu) > (abi & 0xFFFFu))
        return APP_LOAD_EABI;
    uint64_t body = (uint64_t)h.code_size + h.data_size + (uint64_t)h.nrel * 4u;
    if ((h.code_size | h.data_size | h.bss_size) & 3u || sizeof h + body != len || !(h.entry & 1u) ||
        (h.entry & ~1u) >= h.code_size || h.stack_size < MAPP_STACK_MIN || (h.stack_size & 7u))
        return APP_LOAD_EFORMAT;

    /* fit: header + code + data + bss, the start block, the stack; the relocations lie where the bss goes */
    uint64_t bss_end = sizeof h + (uint64_t)h.code_size + h.data_size + h.bss_size;
    uint64_t start_at = (bss_end + 7u) & ~(uint64_t)7u;
    uint64_t heap_at = start_at + sizeof(struct app_start);
    uint32_t top = arena_size & ~7u;
    if (heap_at > top || h.stack_size > top - heap_at)
        return APP_LOAD_ENOMEM;
    uint32_t pool_at = top;
    if (h.flags & MAPP_F_POOL) {                 /* the app ends where its guard zone ends on a whole KiB; the odd bytes are heap */
        uint32_t guard = flags >> 8, need = (uint32_t)heap_at + h.stack_size + guard;
        uint32_t odd = (uint32_t)(-(uintptr_t)a - need) & 1023u;
        if (need + odd < top) {
            pool_at = need + odd;
            top = pool_at - guard;
        }
    }
    uint32_t stack_at = top - h.stack_size;

    if (!(flags & APP_PLACE_TRUSTED)) {
        struct sha256 s;
        uint8_t d[32];
        sha256_init(&s);
        sha256_update(&s, a + sizeof h, (uint32_t)body);
        sha256_final(&s, d);
        unsigned diff = 0;
        for (unsigned i = 0; i < 32; i++)
            diff |= d[i] ^ h.sha256[i];
        if (diff)
            return APP_LOAD_EHASH;
    }

    uintptr_t code = (uintptr_t)(a + sizeof h), data = code + h.code_size;
    const uint8_t *rel = a + sizeof h + h.code_size + h.data_size;
    for (uint32_t i = 0; i < h.nrel; i++) {
        uint32_t r = rd32(rel + 4u * i), off = r & MAPP_REL_OFF;
        if ((off & 3u) || off + 4u > (r & MAPP_REL_IN_DATA ? h.data_size : h.code_size))
            return APP_LOAD_ERELOC;
    }
    for (uint32_t i = 0; i < h.nrel; i++) {
        uint32_t r = rd32(rel + 4u * i), off = r & MAPP_REL_OFF;
        uint32_t *w = (uint32_t *)((r & MAPP_REL_IN_DATA ? data : code) + off);
        *w += (uint32_t)(r & MAPP_REL_TO_DATA ? data : code);
    }
    /* bss (over the relocation words), start block, heap and stack: zero, in whole words as before; through memset
       (four words a pass): the loop this replaced cost 0.4 ms more or less of a 160 KiB arena with where it landed */
    uint32_t z = sizeof h + h.code_size + h.data_size;
    if (z < top)
        __builtin_memset(a + z, 0, (top - z + 3u) & ~3u);

    struct app_start *st = (struct app_start *)(a + start_at);
    st->abi = abi;
    st->perms = h.perms;
    st->heap_base = (uintptr_t)(a + heap_at);
    st->heap_size = (uint32_t)(stack_at - heap_at);
    st->region_base = (uintptr_t)a;
    st->region_size = top;

    img->h = h;
    img->code = code;
    img->data = data;
    img->entry = code + h.entry;
    img->start = st;
    img->stack = (uint32_t *)(a + stack_at);
    img->stack_words = h.stack_size / 4u;
    img->region_base = (uintptr_t)a;
    img->region_size = top;
    img->pool_base = (uintptr_t)a + pool_at;
    img->pool_size = pool_at == top ? 0 : ((arena_size & ~7u) - pool_at) & ~1023u;
    return APP_LOAD_OK;
}
