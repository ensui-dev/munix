/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Bluetooth module's protocol, the host's side: munix/bt.h. */
#include "munix/bt.h"

#define RESET_MS    100u                         /* the pins low: the module starts afresh */
#define READY_MS    6000u
#define SCAN_MS     30000u
#define CONNECT_MS  30000u
#define AGAIN_MS    5000u                        /* a connect without an answer is asked once more */
#define LEAVE_MS    3000u
#define POLL_MS     3000u
#define DEAF        4u                           /* polls in a row without any byte: the module is gone */
#define ALONE_MS    45000u                       /* on, nobody connected: off again */

static int same(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    while (n && *a == *b) { a++; b++; n--; }
    return !n;
}
static void enter(struct bt *b, unsigned state, unsigned fail, uint32_t now)
{
    b->state = (uint8_t)state;
    b->fail = (uint8_t)fail;
    b->since = now;
    b->tries = 0;
    b->ops->changed();
}

/* ---- to the module: 'C', a letter, two digits (the payload's length), the payload; without one a NUL ends it */
static void cmd(struct bt *b, char c, const uint8_t *addr)
{
    uint8_t f[10] = { 'C', (uint8_t)c, '0', '0', 0 };
    uint32_t n = 5;
    if (addr) {
        f[3] = '6';
        for (n = 4; n < 10u; n++) f[n] = addr[n - 4u];
    }
    b->ops->send(f, n);
}
static void stream(struct bt *b) { b->ops->send((const uint8_t[5]){ 'C', 'Y', '0', b->playing ? 0x14u : 0u, 0 }, 5); }

void bt_init(struct bt *b, const struct bt_ops *ops)
{
    __builtin_memset(b, 0, sizeof *b);
    b->ops = ops;
}
void bt_on(struct bt *b, const struct bt_dev *last, uint32_t now)
{
    if (b->state != BT_OFF) return;
    b->want = last != 0;
    if (last) b->dev = *last;
    b->nfound = b->unanswered = 0;
    b->ops->power(0);
    enter(b, BT_RESET, BT_F_NONE, now);
}
static void off(struct bt *b, unsigned fail)
{
    b->ops->power(0);
    enter(b, BT_OFF, fail, 0);
}
void bt_off(struct bt *b) { if (b->state != BT_OFF) off(b, BT_F_NONE); }

int bt_scan(struct bt *b, uint32_t now)
{
    if (b->state != BT_IDLE) return -1;
    b->nfound = 0;
    cmd(b, 'S', 0);
    enter(b, BT_SCANNING, BT_F_NONE, now);
    return 0;
}
int bt_scan_stop(struct bt *b, uint32_t now)
{
    if (b->state != BT_SCANNING) return -1;
    cmd(b, 'P', 0);
    enter(b, BT_IDLE, BT_F_NONE, now);
    return 0;
}
int bt_connect(struct bt *b, const struct bt_dev *d, uint32_t now)
{
    if (b->state != BT_IDLE && b->state != BT_SCANNING) return -1;
    if (b->state == BT_SCANNING) cmd(b, 'P', 0);
    b->dev = *d;
    cmd(b, 'L', b->dev.addr);
    enter(b, BT_CONNECTING, BT_F_NONE, now);
    return 0;
}
int bt_disconnect(struct bt *b, uint32_t now)
{
    if (b->state != BT_CONNECTING && b->state != BT_CONNECTED) return -1;
    cmd(b, 'T', 0);
    enter(b, BT_LEAVING, BT_F_NONE, now);
    return 0;
}
void bt_playing(struct bt *b, int on)
{
    if (b->playing == (on != 0)) return;
    b->playing = on != 0;
    if (b->state == BT_CONNECTED) stream(b);
}

/* ---- from the module */
static void linked(struct bt *b, uint32_t now)
{
    if (b->state == BT_CONNECTED || b->state == BT_LEAVING) return;     /* (leaving: said before it heard us) */
    enter(b, BT_CONNECTED, BT_F_NONE, now);
    stream(b);
}
static void unlinked(struct bt *b, unsigned fail, uint32_t now)
{
    if (b->state == BT_LEAVING) fail = BT_F_NONE;
    if (b->state == BT_CONNECTING || b->state == BT_CONNECTED || b->state == BT_LEAVING) enter(b, BT_IDLE, fail, now);
}

/* nn, an address and a name behind the letters: its length in all, 0 if it is none. The name is cut at a whole character,
   and what a screen can't show becomes '?' */
static uint32_t device(const uint8_t *p, uint32_t n, struct bt_dev *d)
{
    if (n < 2u || p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return 0;
    uint32_t len = (p[0] - '0') * 10u + p[1] - '0', k = 0;
    if (len < 6u || len > n - 2u) return 0;
    for (; k < 6u; k++) d->addr[k] = p[2u + k];
    const uint8_t *s = p + 8;
    uint32_t m = len - 6u;
    if (m > BT_NAME - 1u) {
        m = BT_NAME - 1u;
        while (m && (s[m] & 0xC0u) == 0x80u) m--;
    }
    for (k = 0; k < m && s[k]; k++) d->name[k] = (char)(s[k] < 0x20u || s[k] == 0x7Fu ? '?' : s[k]);
    for (; k < BT_NAME; k++) d->name[k] = 0;     /* (whole structs are compared) */
    return 2u + len;
}
static void found(struct bt *b, const struct bt_dev *d)
{
    unsigned i = 0;
    if (b->state != BT_SCANNING) return;
    while (i < b->nfound && !same(b->found[i].addr, d->addr, 6)) i++;
    if (i == BT_FOUND_MAX) return;
    if (i < b->nfound && (!d->name[0] || same((const uint8_t *)b->found[i].name, (const uint8_t *)d->name, BT_NAME))) return;
    b->found[i] = *d;
    if (i == b->nfound) b->nfound++;
    b->ops->changed();
}

enum { R_READY, R_ALIVE, R_SCAN_END, R_SCAN_ERR, R_LINK_ERR, R_LINKED, R_LEFT, R_IDLE, R_PLAY, R_NEXT, R_PREV, R_NOTHING };
/* the longer ones first: "CL" begins "CLOK" */
static const struct { char s[4]; uint8_t n, what; } words[] = {
    { "KKK", 3, R_ALIVE }, { "SEN", 3, R_SCAN_END }, { "SER", 3, R_SCAN_ERR }, { "LER", 3, R_LINK_ERR },
    { "HER", 3, R_LINK_ERR }, { "LOK", 3, R_LINKED }, { "HOK", 3, R_LINKED }, { "TOK", 3, R_LEFT }, { "V1", 2, R_READY },
    { "QS", 2, R_NOTHING }, { "QL", 2, R_NOTHING }, { "QI", 2, R_IDLE }, { "H", 1, R_LINKED }, { "L", 1, R_LEFT },
    { "P", 1, R_PLAY }, { "C", 1, R_PLAY }, { "A", 1, R_NEXT }, { "B", 1, R_PREV }, { "D", 1, R_NOTHING },
    { "U", 1, R_NOTHING }, { "M", 1, R_NOTHING },
};

static void heard(struct bt *b, unsigned what, uint32_t now)
{
    switch (what) {
    case R_READY:
        if (b->state != BT_STARTING) {           /* it started again by itself: whatever was, is over */
            b->nfound = 0;
            enter(b, BT_IDLE, b->state == BT_CONNECTED || b->state == BT_CONNECTING ? BT_F_LOST : BT_F_NONE, now);
            break;
        }
        enter(b, BT_IDLE, BT_F_NONE, now);
        if (b->want) {
            b->want = 0;
            struct bt_dev d = b->dev;
            (void)bt_connect(b, &d, now);
        }
        break;
    case R_SCAN_END: if (b->state == BT_SCANNING) enter(b, BT_IDLE, BT_F_NONE, now); break;
    case R_SCAN_ERR: if (b->state == BT_SCANNING) enter(b, BT_IDLE, BT_F_SCAN, now); break;
    case R_LINK_ERR: unlinked(b, BT_F_CONNECT, now); break;
    case R_LINKED: linked(b, now); break;
    case R_LEFT: unlinked(b, b->state == BT_CONNECTED ? BT_F_LOST : BT_F_CONNECT, now); break;
    case R_IDLE:                                 /* the poll's answer. A connect has its own; until then it may be idle */
        if (b->state != BT_CONNECTING) unlinked(b, BT_F_LOST, now);
        break;
    case R_PLAY: if (b->state == BT_CONNECTED) b->ops->key(BT_K_PLAY); break;
    case R_NEXT: if (b->state == BT_CONNECTED) b->ops->key(BT_K_NEXT); break;
    case R_PREV: if (b->state == BT_CONNECTED) b->ops->key(BT_K_PREV); break;
    default: break;
    }
}

void bt_rx(struct bt *b, const uint8_t *p, uint32_t n, uint32_t now)
{
    if (b->state == BT_OFF || b->state == BT_RESET) return;
    b->unanswered = 0;
    for (uint32_t i = 0, lost = 0; i < n;) {
        const uint8_t *q = p + i + 1;
        uint32_t left = n - i - 1u, k = 0;
        struct bt_dev d;
        if (p[i] == 'C') {
            unsigned w = 0;
            if (b->state != BT_STARTING && left && q[0] == 'S' && (k = device(q + 1, left - 1u, &d)) != 0) {
                found(b, &d);
                k += 1u;
            } else if (b->state != BT_STARTING && left > 1u && q[0] == 'Q' && q[1] == 'O' && (k = device(q + 2, left - 2u, &d)) != 0) {
                if (b->state != BT_LEAVING && !same((const uint8_t *)&b->dev, (const uint8_t *)&d, sizeof d)) {
                    if (!d.name[0] && same(b->dev.addr, d.addr, 6)) d = b->dev;
                    b->dev = d;
                    if (b->state == BT_CONNECTED) b->ops->changed();
                }
                if (b->state == BT_SCANNING) cmd(b, 'P', 0);
                linked(b, now);
                k += 2u;
            } else {
                while (w < sizeof words / sizeof *words && !(words[w].n <= left && same(q, (const uint8_t *)words[w].s, words[w].n))) w++;
                if (w < sizeof words / sizeof *words) {
                    k = words[w].n;
                    /* while it starts only its ready frame counts */
                    if (b->state != BT_STARTING || words[w].what == R_READY) heard(b, words[w].what, now);
                }
            }
        }
        if (!k && p[i] && p[i] != '\r' && p[i] != '\n' && !lost) { lost = 1; b->bad++; }
        if (k) lost = 0;
        i += 1u + k;
    }
}

void bt_tick(struct bt *b, uint32_t now)
{
    uint32_t in = now - b->since;
    switch (b->state) {
    case BT_OFF: return;
    case BT_RESET:
        if (in < RESET_MS) return;
        b->ops->power(1);
        enter(b, BT_STARTING, BT_F_NONE, now);
        return;
    case BT_STARTING:
        if (in >= READY_MS) off(b, BT_F_SILENT);
        return;
    case BT_IDLE:
        if (in >= ALONE_MS && !b->stay) { off(b, BT_F_NONE); return; }
        break;
    case BT_SCANNING:
        if (in >= SCAN_MS) (void)bt_scan_stop(b, now);
        return;                                  /* (not polled: it is busy, and what it finds says that it lives) */
    case BT_CONNECTING:
        if (in >= CONNECT_MS) {
            cmd(b, 'T', 0);
            enter(b, BT_IDLE, BT_F_TIMEOUT, now);
            return;
        }
        if (!b->tries && in >= AGAIN_MS) { b->tries = 1; cmd(b, 'H', b->dev.addr); b->polled = now; }
        break;
    case BT_LEAVING:
        if (in >= LEAVE_MS) enter(b, BT_IDLE, BT_F_NONE, now);
        return;
    default: break;
    }
    if (now - b->polled < POLL_MS || in < POLL_MS) return;
    b->polled = now;
    if (b->unanswered++ >= DEAF) { off(b, BT_F_LOST); return; }
    cmd(b, 'Q', 0);
}
