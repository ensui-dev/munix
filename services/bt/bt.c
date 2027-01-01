/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Bluetooth module's protocol, the host's side: munix/bt.h. */
#include "munix/bt.h"

#define RESET_MS    100u                         /* the pins low: the module starts afresh */
#define READY_MS    6000u
#define SCAN_MS     30000u
#define CONNECT_MS  30000u
#define STOP_MS     300u                         /* its answer to "stop the search" (measured: 113 ms) */
#define AGAIN_MS    9000u                        /* a connect without an answer is asked once more: the first call may last 8 s, and
                                                    a command into it makes the module late */
#define ECHO_MS     3000u                        /* after a connect or our own start or stop, a word that says what is so already
                                                    is the module's report, not a key */
#define CALM_MS     10000u                       /* no routine poll so soon after a key: the two together make it late */
#define GAP_MS      300u                         /* between two commands: the answer to one takes 108 ms (measured) */
#define QUIET_MS    500u                         /* no command right after the module spoke up by itself: it comes in between and
                                                    from then on every command is carried out one later (M-144) */
#define STREAM_MS   1000u                        /* the stream starts and stops no faster (M-144): only the last wish counts */
#define PUSHES      5u                           /* each command moves the module on by one: this many polls, 300 ms apart, until
                                                    it has done the one that matters */
#define LEAVE_MS    4000u
#define POLL_MS     3000u
#define DEAF        3u                           /* polls in a row without an answer: it no longer hears us */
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
    b->tries = b->later = b->pushes = b->gone = 0;
    b->ops->changed();
}

/* ---- to the module: 'C', a letter, two digits (the payload's length), the payload; without one a NUL ends it */
static int ready(const struct bt *b)
{
    return b->now - b->sent >= GAP_MS && !(b->spoke && b->now - b->noise < QUIET_MS);
}
static void put(struct bt *b, char c)
{
    const uint8_t *addr = c == 'L' || c == 'H' ? b->dev.addr : 0;
    uint8_t f[10] = { 'C', (uint8_t)c, '0', '0', 0 };
    uint32_t n = 5;
    if (c == 'P') b->stopping = 1;
    if (addr) {
        f[3] = '6';
        for (n = 4; n < 10u; n++) f[n] = addr[n - 4u];
    }
    b->sent = b->now;
    b->ops->send(f, n);
}
/* now, or as soon as the module can take it. A newer one replaces it */
static void flush(struct bt *b)
{
    if (!b->next || !ready(b)) return;
    char c = (char)b->next;
    b->next = 0;
    put(b, c);
}
static void cmd(struct bt *b, char c) { b->next = (uint8_t)c; flush(b); }
/* whether music runs. After a key or a connect nobody knows what the stream does: the headphones may have stopped it while
   the module still counts it as running, and then a start alone changes nothing. So it is stopped first, then started */
static void tell(struct bt *b)
{
    int on = b->playing && !b->stir;
    b->redo = b->stir && b->playing;
    b->stir = 0;
    b->asked = b->sent = b->now;
    b->said = (uint8_t)on;
    b->sure = b->pushes = 0;
    b->owed = 1;
    b->ops->send((const uint8_t[5]){ 'C', 'Y', '0', on ? 0x14u : 0u, 0 }, 5);
}

void bt_init(struct bt *b, const struct bt_ops *ops)
{
    __builtin_memset(b, 0, sizeof *b);
    b->ops = ops;
}
static void reset(struct bt *b, unsigned fail, uint32_t now)
{
    b->ops->power(0);
    b->unanswered = b->deaf = b->next = b->spoke = b->owed = b->stopping = b->sure = b->keyed = 0;
    b->sent = now - GAP_MS;
    enter(b, BT_RESET, fail, now);
}
void bt_on(struct bt *b, const struct bt_dev *last, uint32_t now)
{
    if (b->state != BT_OFF) return;
    b->now = now;
    b->want = last != 0;
    if (last) b->dev = *last;
    b->nfound = 0;
    reset(b, BT_F_NONE, now);
}
static void off(struct bt *b, unsigned fail)
{
    b->ops->power(0);
    enter(b, BT_OFF, fail, 0);
}
/* it no longer hears us, or does something else than it was told: from the start, and to the same device again */
static void restart(struct bt *b, uint32_t now)
{
    b->want = 1;
    b->nfound = 0;
    reset(b, BT_F_LOST, now);
}
void bt_off(struct bt *b) { if (b->state != BT_OFF) off(b, BT_F_NONE); }

int bt_scan(struct bt *b, uint32_t now)
{
    if (b->state != BT_IDLE) return -1;
    b->now = now;
    b->nfound = 0;
    cmd(b, 'S');
    enter(b, BT_SCANNING, BT_F_NONE, now);
    return 0;
}
int bt_scan_stop(struct bt *b, uint32_t now)
{
    if (b->state != BT_SCANNING) return -1;
    b->now = now;
    cmd(b, 'P');
    enter(b, BT_IDLE, BT_F_NONE, now);
    return 0;
}
int bt_connect(struct bt *b, const struct bt_dev *d, uint32_t now)
{
    if (b->state != BT_IDLE && b->state != BT_SCANNING) return -1;
    int busy = b->state == BT_SCANNING;
    b->now = now;
    b->dev = *d;
    if (busy) cmd(b, 'P');                       /* a connect sent along with it is not heard (measured) */
    else cmd(b, 'L');
    enter(b, BT_CONNECTING, BT_F_NONE, now);
    b->later = (uint8_t)busy;
    return 0;
}
int bt_disconnect(struct bt *b, uint32_t now)
{
    if (b->state != BT_CONNECTING && b->state != BT_CONNECTED) return -1;
    b->now = now;
    cmd(b, 'T');
    enter(b, BT_LEAVING, BT_F_NONE, now);
    return 0;
}
void bt_playing(struct bt *b, int on)
{
    if (b->playing == (on != 0)) return;
    b->playing = on != 0;
    /* (bt_tick() tells it, once it may) */
    if (b->state == BT_CONNECTED && b->deaf) b->deaf = 2;                    /* what it does now is no longer what is wanted */
}

/* ---- from the module */
static void linked(struct bt *b, uint32_t now)
{
    if (b->state == BT_CONNECTED || b->state == BT_LEAVING) return;     /* (leaving: said before it heard us) */
    enter(b, BT_CONNECTED, BT_F_NONE, now);
    b->polled = now;
    b->sure = b->owed = b->next = b->proved = b->redo = 0;       /* (a connect that still waited is not wanted any more) */
    b->stir = 1;
    b->asked = now - STREAM_MS;
}
static void unlinked(struct bt *b, unsigned fail, uint32_t now)
{
    if (b->state == BT_LEAVING) fail = BT_F_NONE;
    if (b->state != BT_IDLE) b->next = 0;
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

enum { R_READY, R_ALIVE, R_SCAN_END, R_SCAN_ERR, R_LINK_ERR, R_LINKED, R_CALLED, R_LEFT, R_IDLE, R_PLAY, R_PAUSE, R_NEXT, R_PREV, R_STOPPED, R_TOLD, R_NOTHING };
/* the longer ones first: "CL" begins "CLOK" */
static const struct { char s[4]; uint8_t n, what; } words[] = {
    { "KKK", 3, R_ALIVE }, { "SEN", 3, R_SCAN_END }, { "SER", 3, R_SCAN_ERR }, { "LER", 3, R_LINK_ERR },
    { "HER", 3, R_LINK_ERR }, { "LOK", 3, R_CALLED }, { "HOK", 3, R_LINKED }, { "TOK", 3, R_LEFT }, { "POK", 3, R_STOPPED },
    { "YOK", 3, R_TOLD }, { "V1", 2, R_READY },
    { "QS", 2, R_NOTHING }, { "QL", 2, R_NOTHING }, { "QI", 2, R_IDLE }, { "H", 1, R_LINKED }, { "L", 1, R_LEFT },
    { "P", 1, R_PAUSE }, { "C", 1, R_PLAY }, { "A", 1, R_NEXT }, { "B", 1, R_PREV }, { "D", 1, R_NOTHING },
    { "U", 1, R_NOTHING }, { "M", 1, R_NOTHING },
};

static void connect_now(struct bt *b)
{
    if (b->state != BT_CONNECTING || !b->later) return;
    b->later = 0;
    cmd(b, 'L');
}
/* the headphones' play (on) or pause. Which one it was is kept, as they may be out of step with us. One that says what is so
   already is a report right after a change, else a key of headphones that only ever send one of the two */
static void play_key(struct bt *b, int on, uint32_t now)
{
    if (b->state != BT_CONNECTED) return;
    b->sure = 0;                                 /* whatever it was, the stream may have changed */
    b->stir = 1;
    if (on == b->playing) {
        if (now - b->since < ECHO_MS || now - b->asked < ECHO_MS) return;
        on = !on;
    }
    b->ops->key(on ? BT_K_PLAY : BT_K_PAUSE);
}
static void heard(struct bt *b, unsigned what, uint32_t now)
{
    int key = what == R_PLAY || what == R_PAUSE || what == R_NEXT || what == R_PREV || (what == R_STOPPED && !b->stopping);
    if (key || what == R_LINKED || (what == R_CALLED && b->state != BT_LEAVING)) {
        b->spoke = 1;                            /* by itself: no answer to anything */
        b->noise = now;
        if (key) b->keyed = 1;
    }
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
    case R_LINK_ERR:                             /* (also right after "connected": it was not. Not once a poll has shown it) */
        if (b->state != BT_CONNECTED || !b->proved) unlinked(b, BT_F_CONNECT, now);
        break;
    case R_CALLED:                               /* the answer to a connect, and with some modules to a disconnect */
        if (b->state == BT_LEAVING && !b->gone) { b->gone = 1; b->pushes = 0; }
        linked(b, now);
        break;
    case R_LINKED: linked(b, now); break;
    case R_LEFT: unlinked(b, b->state == BT_CONNECTED ? BT_F_LOST : BT_F_CONNECT, now); break;
    case R_IDLE:                                 /* the poll's answer. A connect has its own; until then it may be idle */
        if (b->state != BT_CONNECTING) unlinked(b, BT_F_LOST, now);
        break;
    case R_STOPPED:                              /* the same words for a pause key */
        if (b->stopping) { b->stopping = 0; connect_now(b); }
        else play_key(b, 0, now);
        break;
    case R_TOLD:
        b->confirms = 1;
        if (!b->owed) break;
        b->owed = 0;
        b->sure = !b->stir;                      /* (a key since then: told again) */
        b->lag = b->pushes;
        b->ops->changed();
        break;
    case R_PLAY: play_key(b, 1, now); break;
    case R_PAUSE: play_key(b, 0, now); break;
    case R_NEXT: if (b->state == BT_CONNECTED) b->ops->key(BT_K_NEXT); break;
    case R_PREV: if (b->state == BT_CONNECTED) b->ops->key(BT_K_PREV); break;
    default: break;
    }
}

void bt_rx(struct bt *b, const uint8_t *p, uint32_t n, uint32_t now)
{
    if (b->state == BT_OFF || b->state == BT_RESET) return;
    b->now = now;
    b->unanswered = 0;
    if (b->deaf) { b->deaf = 0; b->ops->changed(); }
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
                unsigned was = b->state;
                linked(b, now);
                b->proved = 1;
                if (b->gone > 1u) { b->gone = 0; b->pushes = 0; b->next = 'T'; }       /* not left after all: told again */
                if (was == BT_SCANNING) cmd(b, 'P');
                k += 2u;
            } else if (b->state != BT_STARTING && left && (q[0] == 'H' || q[0] == 'L') && (k = device(q + 1, left - 1u, &d)) != 0) {
                k += 1u;                         /* whom it is calling: not connected yet, "CHOK" or the poll says that */
            } else {
                while (w < sizeof words / sizeof *words && !(words[w].n <= left && same(q, (const uint8_t *)words[w].s, words[w].n))) w++;
                if (w < sizeof words / sizeof *words) {
                    k = words[w].n;
                    if (k == 1u && left > 2u && q[1] == 'O' && q[2] == 'K') k = 3u;      /* "CAOK": the module's keys */
                    if (words[w].what == R_READY && k < left && q[k] >= '0' && q[k] <= '9') k++;     /* "CV13" */
                    /* while it starts only its ready frame counts */
                    if (b->state != BT_STARTING || words[w].what == R_READY) heard(b, words[w].what, now);
                }
            }
        }
        if (!k && p[i] && p[i] != 0xFFu && p[i] != '\r' && p[i] != '\n' && !lost) { lost = 1; b->bad++; }
        if (k) lost = 0;
        i += 1u + k;
    }
}

static void poll(struct bt *b, uint32_t now)
{
    if (b->unanswered) {
        if (b->unanswered == 1u && b->ops->again) b->ops->again();            /* our end first */
        if (b->unanswered >= DEAF) {
            if (b->state != BT_CONNECTED) { off(b, BT_F_LOST); return; }
            /* deaf, but what it streams still plays (measured): left alone until something else is wanted */
            if (!b->playing || !b->said || !b->sure) { restart(b, now); return; }
            if (!b->deaf) { b->deaf = 1; b->ops->changed(); }
        }
    }
    if (b->unanswered < DEAF) b->unanswered++;
    b->polled = now;
    b->stopping = 0;
    put(b, 'Q');
}
void bt_tick(struct bt *b, uint32_t now)
{
    uint32_t in = now - b->since;
    b->now = now;
    if (b->spoke && now - b->noise >= QUIET_MS) b->spoke = 0;
    if (b->state >= BT_IDLE) flush(b);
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
            cmd(b, 'T');
            enter(b, BT_IDLE, BT_F_TIMEOUT, now);
            return;
        }
        if (!b->next && now - b->sent >= STOP_MS) connect_now(b);
        if (!b->tries && in >= AGAIN_MS) { b->tries = 1; cmd(b, 'H'); b->polled = now; }
        break;
    case BT_CONNECTED:
        if (b->deaf == 2u) { restart(b, now); return; }
        if (!ready(b)) return;
        if (b->owed) {
            if (b->pushes < PUSHES) { b->pushes++; poll(b, now); return; }
            if (b->confirms) { restart(b, now); return; }        /* too far behind: sooner afresh than told twice, as the
                                                                    answer to the first would be taken for the second's */
            b->owed = 0;                         /* a module that never says so */
            b->sure = !b->stir;
        }
        if (b->sure && b->said == b->playing) break;
        if (b->deaf || (now - b->asked < STREAM_MS && !b->redo)) break;
        tell(b);
        return;
    case BT_LEAVING:
        if (in >= LEAVE_MS) { b->want = 0; reset(b, BT_F_NONE, now); return; }       /* it still plays: so without its help */
        if (!ready(b)) return;
        if (b->gone > 2u) { unlinked(b, BT_F_NONE, now); return; }         /* two polls since, and none found it connected */
        if (b->gone) b->gone++;
        if (b->pushes < PUSHES) { b->pushes++; put(b, 'Q'); }
        return;
    default: break;
    }
    if (b->keyed && now - b->noise >= CALM_MS) b->keyed = 0;
    if (b->keyed || now - b->polled < POLL_MS || (b->state != BT_CONNECTED && in < POLL_MS) || !ready(b)) return;
    poll(b, now);
}
