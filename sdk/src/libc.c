/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The few C library functions GCC may call on its own (structure copies and clears) for apps, which link no C
 * library: memset, memcpy, memmove, memcmp. The same algorithm as the base's (soc/rknanod/src/libc.c).
 */
#include <stddef.h>
#include <stdint.h>

/* Word-wise once the destination is aligned (four words a pass), so a structure clear or copy moves words, not
   bytes (specs D-030; design review K5): on the RKNanoD every access costs about 3 cycles at 200 MHz (T10), so the
   count of accesses is the cost. A copy whose source is misaligned against the destination reads it with unaligned
   word loads (the Cortex-M3 takes them on normal memory: RAM, never registers). GCC must not turn these loops back
   into calls to themselves (its loop-pattern pass), hence the attribute. */
#if defined(__GNUC__) && !defined(__clang__)
#define LIBC_FN __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define LIBC_FN
#endif

typedef struct __attribute__((packed, may_alias)) { uint32_t v; } libc_u32u;   /* an unaligned word */
typedef uint32_t __attribute__((may_alias)) libc_u32;

LIBC_FN void *memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    unsigned char b = (unsigned char)c;
    if (n >= 8u) {
        while ((uintptr_t)p & 3u) { *p++ = b; n--; }
        uint32_t v = b * 0x01010101u;
        libc_u32 *w = (libc_u32 *)(void *)p;
        for (; n >= 16u; n -= 16u, w += 4) { w[0] = v; w[1] = v; w[2] = v; w[3] = v; }
        for (; n >= 4u; n -= 4u) *w++ = v;
        p = (unsigned char *)w;
    }
    while (n--) *p++ = b;
    return d;
}

LIBC_FN void *memcpy(void *restrict d, const void *restrict s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    if (n >= 8u) {
        while ((uintptr_t)p & 3u) { *p++ = *q++; n--; }
        libc_u32 *w = (libc_u32 *)(void *)p;
        if (!((uintptr_t)q & 3u)) {
            const libc_u32 *r = (const libc_u32 *)(const void *)q;
            for (; n >= 16u; n -= 16u, w += 4, r += 4) {
                uint32_t a = r[0], b = r[1], c = r[2], e = r[3];
                w[0] = a; w[1] = b; w[2] = c; w[3] = e;
            }
            for (; n >= 4u; n -= 4u) *w++ = *r++;
            q = (const unsigned char *)r;
        } else {
            const libc_u32u *r = (const libc_u32u *)(const void *)q;
            for (; n >= 16u; n -= 16u, w += 4, r += 4) {
                uint32_t a = r[0].v, b = r[1].v, c = r[2].v, e = r[3].v;
                w[0] = a; w[1] = b; w[2] = c; w[3] = e;
            }
            for (; n >= 4u; n -= 4u) *w++ = (r++)->v;
            q = (const unsigned char *)r;
        }
        p = (unsigned char *)w;
    }
    while (n--) *p++ = *q++;
    return d;
}

/* forwards whenever that cannot overwrite a byte before it is read (the destination below the source, or no
   overlap): memcpy reads each word before it writes it, a word or four words ahead, and never behind */
LIBC_FN void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    if (p <= q || p >= q + n)
        return memcpy(d, s, n);
    p += n;
    q += n;
    while (n--) *--p = *--q;
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q)
            return *p < *q ? -1 : 1;
    return 0;
}
