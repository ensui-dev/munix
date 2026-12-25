/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B module placement from core A (MUNIX specs architecture.md § 3.4, § 5.2): check an .mmod container,
 * copy its code into a HIGHRAM0 code slot and its data into the matching HIGHRAM1 data slot, zero the bss, apply
 * the relocations. The executive must not be using the slot (unload it first with COREB_R_MODULE slot, 0). A
 * container read into its own code slot is not moved: its code runs where it lies, 64 bytes into the slot.
 */
#include <stdint.h>
#include "armv7m.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_module.h"
#include "munix/crc32.h"

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* n words from src (any alignment) to dst; dst <= src when they overlap (the blob moved down within its code slot) */
static void copy_words(volatile uint32_t *dst, const uint8_t *src, uint32_t n)
{
    if (!((uintptr_t)src & 3u)) {
        const uint32_t *s = (const uint32_t *)(const void *)src;
        for (uint32_t i = 0; i < n; i++)
            dst[i] = s[i];
    } else
        for (uint32_t i = 0; i < n; i++)
            dst[i] = rd32(src + 4u * i);
}

/* check the container, then copy and relocate it to code at cbase (cmax bytes free) and data at dbase (dmax) */
static int place(uint32_t type, uint32_t entry_size, uint32_t cbase, uint32_t cmax, uint32_t dbase, uint32_t dmax,
                 const void *blob, uint32_t len, struct rk_coreb_mod *out)
{
    const uint8_t *b = (const uint8_t *)blob;
    struct mmod_header h;
    if (len < sizeof h)
        return RK_COREB_ESIZE;
    for (unsigned i = 0; i < sizeof h; i++)
        ((uint8_t *)&h)[i] = b[i];
    if (h.magic != MMOD_MAGIC || h.version != MMOD_VERSION || h.type != type ||
        (h.abi >> 16) != (COREB_MOD_ABI >> 16))
        return RK_COREB_EFORMAT;
    uint64_t body = (uint64_t)h.code_size + h.data_size + (uint64_t)h.nrel * 4u;
    if ((h.code_size | h.data_size) & 3u || sizeof h + body != len)
        return RK_COREB_ESIZE;
    if (h.code_size > cmax || (uint64_t)h.data_size + h.bss_size > dmax ||
        (uint64_t)h.entry + entry_size > h.code_size || (h.entry & 3u))
        return RK_COREB_ESIZE;
    if (munix_crc32(0, b + sizeof h, (uint32_t)body) != h.crc)
        return RK_COREB_EVERIFY;

    const uint8_t *src = b + sizeof h;
    uint32_t at = (uint32_t)(uintptr_t)src;
    if (!(at & 3u) && at >= cbase && at - cbase + h.code_size <= cmax)
        cbase = at;                             /* read into its slot: the code runs where it lies, behind the header */
    else
        copy_words((volatile uint32_t *)(uintptr_t)cbase, src, h.code_size / 4u);
    volatile uint32_t *data = (volatile uint32_t *)(uintptr_t)dbase;
    src += h.code_size;
    copy_words(data, src, h.data_size / 4u);
    src += h.data_size;
    for (uint32_t i = h.data_size / 4u; i < (h.data_size + h.bss_size + 3u) / 4u; i++)
        data[i] = 0;
    for (uint32_t i = 0; i < h.nrel; i++) {
        uint32_t r = (uintptr_t)src & 3u ? rd32(src + 4u * i) : ((const uint32_t *)(const void *)src)[i];
        uint32_t off = r & MMOD_REL_OFF;
        uint32_t limit = r & MMOD_REL_IN_DATA ? h.data_size : h.code_size;
        if ((off & 3u) || off + 4u > limit)
            return RK_COREB_EFORMAT;
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)((r & MMOD_REL_IN_DATA ? dbase : cbase) + off);
        *w += r & MMOD_REL_TO_DATA ? dbase : cbase;
    }
    cpu_dsb();
    out->entry = cbase + h.entry;
    out->formats[0] = h.formats[0];
    out->formats[1] = h.formats[1];
    out->code_size = h.code_size;
    out->data_size = h.data_size + h.bss_size;
    for (unsigned i = 0; i < sizeof out->name; i++)
        out->name[i] = i < sizeof h.name ? h.name[i] : 0;
    out->name[sizeof out->name - 1u] = 0;
    return 0;
}

int rk_coreb_module_place(unsigned slot, const void *blob, uint32_t len, struct rk_coreb_mod *out)
{
    if (slot >= COREB_SLOTS)
        return RK_COREB_ESIZE;
    return place(MMOD_TYPE_DECODER, sizeof(struct coreb_module), COREB_CODE_SLOT(slot), COREB_CODE_SIZE(slot),
                 COREB_DATA_SLOT(slot), COREB_DATA_SIZE, blob, len, out);
}

int rk_coreb_dsp_place(uint32_t code_off, uint32_t data_off, const void *blob, uint32_t len, struct rk_coreb_mod *out)
{
    if ((code_off | data_off) & 7u || code_off > COREB_DSP_CODE_SIZE || data_off > COREB_DSP_DATA_SIZE)
        return RK_COREB_ESIZE;
    return place(MMOD_TYPE_DSP, sizeof(struct coreb_dsp), COREB_DSP_CODE + code_off, COREB_DSP_CODE_SIZE - code_off,
                 COREB_DSP_DATA + data_off, COREB_DSP_DATA_SIZE - data_off, blob, len, out);
}
