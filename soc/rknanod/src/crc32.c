/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * CRC-32 from two tables of 16 words in code memory (128 B, no RAM), a word loaded at a time once p is aligned: one
 * load for four bytes matters most where the bytes lie in HIGHRAM (each load crosses to core B's domain; design
 * review K9). Little-endian word loads (the RKNanoD and the hosts the tests run on). One table of 256 words takes
 * 816 B more and is 1.8 times as fast (ap30emu: 7 ms against 13 ms of checksums in 12 s with the library open): the
 * bytes come from a card or the flash, which takes far longer than either.
 */
#include "munix/crc32.h"

static const uint32_t crc_lo[16] = {
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
    0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
};
static const uint32_t crc_hi[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

/* one byte's step: the table entry of a byte is the XOR of its two halves' entries */
#define STEP(c) (((c) >> 8) ^ crc_lo[(c) & 15u] ^ crc_hi[((c) >> 4) & 15u])

uint32_t munix_crc32(uint32_t crc, const void *p, uint32_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint32_t c = ~crc;
    for (; n && ((uintptr_t)b & 3u); n--)
        c ^= *b++, c = STEP(c);
    for (; n >= 4u; n -= 4u, b += 4) {
        uint32_t w = *(const uint32_t *)(const void *)b ^ c;
        c = STEP(w);
        c = STEP(c);
        c = STEP(c);
        c = STEP(c);
    }
    for (; n; n--)
        c ^= *b++, c = STEP(c);
    return ~c;
}
