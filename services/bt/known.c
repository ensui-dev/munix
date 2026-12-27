/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Bluetooth devices connected to before: munix/bt.h. */
#include "munix/bt.h"

#define VERSION 1u

static int same(const void *a, const void *b, uint32_t n)
{
    const uint8_t *p = a, *q = b;
    while (n && *p == *q) { p++; q++; n--; }
    return !n;
}
static unsigned find(const struct bt_known *k, const uint8_t *addr)
{
    unsigned i = 0;
    while (i < k->n && !same(k->d[i].addr, addr, 6)) i++;
    return i;
}

int bt_known_put(struct bt_known *k, const struct bt_dev *d)
{
    unsigned i = find(k, d->addr);
    struct bt_dev e = *d;
    if (i < k->n) {
        if (!e.name[0]) e = k->d[i];
        if (!i && same(&k->d[0], &e, sizeof e)) return 0;
    } else if (k->n < BT_KNOWN_MAX) k->n++;
    else i = BT_KNOWN_MAX - 1u;
    for (; i; i--) k->d[i] = k->d[i - 1u];
    k->d[0] = e;
    return 1;
}

int bt_known_drop(struct bt_known *k, const uint8_t addr[6])
{
    unsigned i = find(k, addr);
    if (i == k->n) return -1;
    for (k->n--; i < k->n; i++) k->d[i] = k->d[i + 1u];
    return 0;
}

uint32_t bt_known_save(const struct bt_known *k, uint8_t out[BT_KNOWN_BYTES])
{
    uint32_t w = 2;
    out[0] = VERSION;
    out[1] = k->n;
    for (unsigned i = 0; i < k->n; i++) {
        const struct bt_dev *d = &k->d[i];
        uint32_t at, j = 0;
        while (j < 6u) out[w++] = d->addr[j++];
        at = w++;
        for (j = 0; j < BT_NAME - 1u && d->name[j]; j++) out[w++] = (uint8_t)d->name[j];
        out[at] = (uint8_t)j;
    }
    return w;
}

int bt_known_load(struct bt_known *k, const uint8_t *p, uint32_t n)
{
    uint32_t r = 2, j;
    __builtin_memset(k, 0, sizeof *k);
    if (n < 2u || p[0] != VERSION || p[1] > BT_KNOWN_MAX) return -1;
    for (unsigned i = 0; i < p[1]; i++) {
        struct bt_dev *d = &k->d[i];
        if (n - r < 7u || p[r + 6u] > BT_NAME - 1u || n - r - 7u < p[r + 6u]) goto damaged;
        for (j = 0; j < 6u; j++) d->addr[j] = p[r + j];
        for (j = 0; j < p[r + 6u]; j++) {
            d->name[j] = (char)p[r + 7u + j];
            if ((uint8_t)d->name[j] < 0x20u) goto damaged;
        }
        r += 7u + j;
        if (find(k, d->addr) != i) goto damaged;             /* twice */
        k->n = (uint8_t)(i + 1u);
    }
    if (r == n) return 0;
damaged:
    __builtin_memset(k, 0, sizeof *k);
    return -1;
}
