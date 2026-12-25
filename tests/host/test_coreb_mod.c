/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of the core-B module placer (soc/rknanod/coreb/coreb_mod.c): core B's memory is mapped at its own
 * addresses (HIGHRAM0 / HIGHRAM1, 0x01000000 up), containers are built here with a bit-by-bit CRC-32, and each
 * placement is checked word by word: the code where it must run, relocations against that address, the data, the
 * bss zeroed, the entry. Covers a blob in other memory (aligned and not), one read into its own code slot (runs
 * where it lies, behind the header), one too large for that (moved down within the slot), a DSP stage, and the
 * refusals (CRC, sizes, a relocation out of range). Built with -Itests/host/coreb_mod_shim (armv7m.h).
 * Driven by tools/tests/test_coreb_mod_host.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "munix/rk_coreb.h"
#include "munix/coreb_module.h"

#define CORE_B_BASE 0x01000000u
#define CORE_B_SIZE 0x00060000u

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t crc_ref(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (c & 1u ? 0xEDB88320u : 0u);
    }
    return ~c;
}

static uint32_t rng = 12345u;
static uint32_t rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

/* a container: code words (random but for the entry and the relocated words), data words, the relocations */
struct spec {
    uint16_t type;
    uint32_t code_words, data_words, bss, entry, nrel;
    uint32_t rel[8];
};
static uint32_t code_in[0x4000], data_in[0x1000];

static uint32_t build(uint8_t *dst, const struct spec *s)
{
    struct mmod_header h;
    memset(&h, 0, sizeof h);
    h.magic = MMOD_MAGIC;
    h.version = MMOD_VERSION;
    h.type = s->type;
    h.abi = COREB_MOD_ABI;
    memcpy(h.name, "testmod", 7);
    h.formats[0] = 0x31544554u;
    h.code_size = s->code_words * 4u;
    h.data_size = s->data_words * 4u;
    h.bss_size = s->bss;
    h.entry = s->entry;
    h.nrel = s->nrel;
    for (uint32_t i = 0; i < s->code_words; i++) code_in[i] = rnd();
    for (uint32_t i = 0; i < s->data_words; i++) data_in[i] = rnd();
    uint8_t *b = dst + sizeof h;
    memcpy(b, code_in, h.code_size);
    memcpy(b + h.code_size, data_in, h.data_size);
    memcpy(b + h.code_size + h.data_size, s->rel, s->nrel * 4u);
    uint32_t body = h.code_size + h.data_size + s->nrel * 4u;
    h.crc = crc_ref(b, body);
    memcpy(dst, &h, sizeof h);
    return (uint32_t)sizeof h + body;
}

/* the expected image: code at run address cb, data at db */
static int placed_ok(const struct spec *s, uint32_t cb, uint32_t db, const struct rk_coreb_mod *m)
{
    static uint32_t code_x[0x4000], data_x[0x1000];
    memcpy(code_x, code_in, s->code_words * 4u);
    memcpy(data_x, data_in, s->data_words * 4u);
    for (uint32_t i = 0; i < s->nrel; i++) {
        uint32_t r = s->rel[i], off = r & MMOD_REL_OFF;
        uint32_t *w = r & MMOD_REL_IN_DATA ? &data_x[off / 4u] : &code_x[off / 4u];
        *w += r & MMOD_REL_TO_DATA ? db : cb;
    }
    const uint32_t *code = (const uint32_t *)(uintptr_t)cb, *data = (const uint32_t *)(uintptr_t)db;
    int ok = !memcmp(code, code_x, s->code_words * 4u) && !memcmp(data, data_x, s->data_words * 4u);
    for (uint32_t i = s->data_words; i < s->data_words + (s->bss + 3u) / 4u; i++)
        ok &= data[i] == 0;
    ok &= m->entry == cb + s->entry && m->code_size == s->code_words * 4u &&
          m->data_size == s->data_words * 4u + s->bss && m->formats[0] == 0x31544554u && !strcmp(m->name, "testmod");
    return ok;
}

static void fill_core_b(void) { memset((void *)(uintptr_t)CORE_B_BASE, 0xA5, CORE_B_SIZE); }

static const struct spec dec = {
    MMOD_TYPE_DECODER, 3000, 700, 1001, 64, 5,
    { 0x10, 64, MMOD_REL_TO_DATA | 0x200, MMOD_REL_IN_DATA | 8, MMOD_REL_IN_DATA | MMOD_REL_TO_DATA | 0x100 },
};

static uint8_t other[0x10000 + 8];             /* "SYSRAM": a blob that is not in core B's memory */

static void test_other_memory(void)
{
    for (unsigned mis = 0; mis < 4; mis++) {
        fill_core_b();
        uint8_t *blob = other + mis;            /* 0: aligned (word loads), 1-3: any alignment (byte loads) */
        uint32_t len = build(blob, &dec);
        struct rk_coreb_mod m;
        CHECK(rk_coreb_module_place(1, blob, len, &m) == 0);
        CHECK(placed_ok(&dec, COREB_CODE_SLOT(1), COREB_DATA_SLOT(1), &m));
    }
}

static void test_in_slot(void)
{
    /* read into its code slot (the player's store path): the code stays 64 bytes in and runs there */
    fill_core_b();
    uint8_t *slot = (uint8_t *)(uintptr_t)COREB_CODE_SLOT(0);
    uint32_t len = build(slot, &dec);
    struct rk_coreb_mod m;
    CHECK(rk_coreb_module_place(0, slot, len, &m) == 0);
    CHECK(placed_ok(&dec, COREB_CODE_SLOT(0) + 64u, COREB_DATA_SLOT(0), &m));
    /* the largest code that fits behind its header, a relocation in its last word */
    struct spec big = dec;
    big.code_words = (COREB_CODE_SIZE(0) - 64u - 16u * 4u - 2u * 4u) / 4u;
    big.data_words = 16;
    big.nrel = 2;
    big.rel[0] = 4;
    big.rel[1] = MMOD_REL_TO_DATA | (big.code_words * 4u - 4u);
    fill_core_b();
    len = build(slot, &big);
    CHECK(len == COREB_CODE_SIZE(0));
    CHECK(rk_coreb_module_place(0, slot, len, &m) == 0);
    CHECK(placed_ok(&big, COREB_CODE_SLOT(0) + 64u, COREB_DATA_SLOT(0), &m));
}

static void test_moved_down(void)
{
    /* a blob inside core B's memory whose code does not fit behind its header in the slot: copied down
       (dst < src, overlapping): the slot's first bytes, header at slot + 8 */
    fill_core_b();
    struct spec s = dec;
    s.code_words = (COREB_CODE_SIZE(0) - 32u) / 4u;          /* in place at slot + 8 + 64 it would pass the end */
    s.data_words = 4;
    s.bss = 8;
    s.nrel = 2;
    s.rel[0] = 0;
    s.rel[1] = MMOD_REL_IN_DATA | MMOD_REL_TO_DATA | 4;
    uint8_t *blob = (uint8_t *)(uintptr_t)(COREB_CODE_SLOT(0) + 8u);
    uint32_t len = build(blob, &s);
    struct rk_coreb_mod m;
    CHECK(rk_coreb_module_place(0, blob, len, &m) == 0);
    CHECK(placed_ok(&s, COREB_CODE_SLOT(0), COREB_DATA_SLOT(0), &m));
}

static void test_dsp(void)
{
    fill_core_b();
    struct spec s = { MMOD_TYPE_DSP, 300, 40, 64, 16, 2, { 8, MMOD_REL_IN_DATA | MMOD_REL_TO_DATA | 0 } };
    uint32_t len = build(other, &s);
    struct rk_coreb_mod m;
    CHECK(rk_coreb_dsp_place(0x800, 0x100, other, len, &m) == 0);
    CHECK(placed_ok(&s, COREB_DSP_CODE + 0x800, COREB_DSP_DATA + 0x100, &m));
}

static void test_refusals(void)
{
    struct rk_coreb_mod m;
    uint32_t len = build(other, &dec);
    other[64 + 100] ^= 1;                                     /* one bit of the code */
    CHECK(rk_coreb_module_place(1, other, len, &m) == RK_COREB_EVERIFY);
    len = build(other, &dec);
    other[len - 1] ^= 0x80;                                   /* one bit of the last relocation */
    CHECK(rk_coreb_module_place(1, other, len, &m) == RK_COREB_EVERIFY);
    len = build(other, &dec);
    CHECK(rk_coreb_module_place(1, other, len - 4, &m) == RK_COREB_ESIZE);
    CHECK(rk_coreb_module_place(2, other, len, &m) == RK_COREB_ESIZE);
    CHECK(rk_coreb_dsp_place(0, 0, other, len, &m) == RK_COREB_EFORMAT);  /* a decoder is not a DSP stage */
    struct spec s = dec;
    s.rel[1] = dec.code_words * 4u;                          /* a relocation past the code */
    len = build(other, &s);
    CHECK(rk_coreb_module_place(1, other, len, &m) == RK_COREB_EFORMAT);
    s = dec;
    s.code_words = COREB_CODE_SIZE(1) / 4u + 1u;              /* larger than the slot */
    s.nrel = 0;
    static uint8_t big[0x10000 + 0x2000];
    len = build(big, &s);
    CHECK(rk_coreb_module_place(1, big, len, &m) == RK_COREB_ESIZE);
}

int main(void)
{
    void *p = mmap((void *)(uintptr_t)CORE_B_BASE, CORE_B_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)(uintptr_t)CORE_B_BASE) {
        printf("SKIP: core B's addresses cannot be mapped here\n");
        return 0;
    }
    test_other_memory();
    test_in_slot();
    test_moved_down();
    test_dsp();
    test_refusals();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
