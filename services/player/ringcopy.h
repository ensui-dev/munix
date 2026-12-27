/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Copies into the core-B input ring (services/player/player.c). The ring lies in HIGHRAM1, across the bus from core
 * A: a byte loop there was 30 % of core A's busy time while M12a played (ap30emu profile, 2026-12-22). Words instead:
 * the destination is word-aligned after at most 3 head bytes; a source with another alignment is read as aligned
 * words and shifted together (little-endian), never reading past the word that holds its last byte.
 * Host-tested over every alignment pair and length (tests/host/test_ringcopy.c).
 */
#ifndef MUNIX_RINGCOPY_H
#define MUNIX_RINGCOPY_H

#include <stdint.h>

typedef uint32_t __attribute__((may_alias)) ringcopy_w;   /* word access to byte buffers, aliasing-safe */

#if defined(__GNUC__) && !defined(__clang__)
#define RINGCOPY_NO_LIBCALL __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define RINGCOPY_NO_LIBCALL
#endif

/* n bytes from s to d (no overlap) */
static inline RINGCOPY_NO_LIBCALL void ringcopy_bytes(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n && ((uintptr_t)d & 3u)) {
        *d++ = *s++;
        n--;
    }
    ringcopy_w *dw = (ringcopy_w *)(void *)d;
    uint32_t k = (uint32_t)(uintptr_t)s & 3u;
    if (!k) {
        const ringcopy_w *sw = (const ringcopy_w *)(const void *)s;
        for (; n >= 16u; n -= 16u, dw += 4, sw += 4) {
            dw[0] = sw[0];
            dw[1] = sw[1];
            dw[2] = sw[2];
            dw[3] = sw[3];
        }
        for (; n >= 4u; n -= 4u)
            *dw++ = *sw++;
        s = (const uint8_t *)sw;
    } else if (n >= 4u) {
        const ringcopy_w *sw = (const ringcopy_w *)(const void *)(s - k);
        const unsigned lo = 8u * k, hi = 32u - lo;
        uint32_t cur = *sw++;
        for (; n >= 4u; n -= 4u, s += 4) {
            uint32_t next = *sw++;              /* the word holding s[3]: within the source */
            *dw++ = cur >> lo | next << hi;
            cur = next;
        }
    }
    d = (uint8_t *)dw;
    while (n--)
        *d++ = *s++;
}

/* n bytes from s into a ring of size bytes (a power of two) starting at ring position pos */
static inline void ringcopy_in(uint8_t *ring, uint32_t size, uint32_t pos, const uint8_t *s, uint32_t n)
{
    uint32_t at = pos & (size - 1u), first = size - at;
    if (first > n)
        first = n;
    ringcopy_bytes(ring + at, s, first);
    if (n > first)
        ringcopy_bytes(ring, s + first, n - first);
}

/* n zero bytes into the ring at ring position pos (a cover left out: player.c feed_step) */
static inline RINGCOPY_NO_LIBCALL void ringcopy_zero(uint8_t *ring, uint32_t size, uint32_t pos, uint32_t n)
{
    while (n) {
        uint32_t at = pos & (size - 1u);
        if (!(at & 3u) && n >= 4u) {
            uint32_t k = (size - at < n ? size - at : n) & ~3u;
            ringcopy_w *w = (ringcopy_w *)(void *)(ring + at), *e = w + k / 4u;
            while (w < e) *w++ = 0;
            pos += k;
            n -= k;
        } else {
            ring[at] = 0;
            pos++;
            n--;
        }
    }
}

#endif /* MUNIX_RINGCOPY_H */
