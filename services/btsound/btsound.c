/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Where the music is heard. See munix/btsound.h. */
#include <stddef.h>
#include "munix/btsound.h"

#define REST_MS 300000u                          /* on, but nobody connected: the module off, to save power */

#define HOLD_MS 2500u                            /* the module carries out a command up to 1.1 s after a key, then answers */

enum { WANT_NONE, WANT_IDLE /* the module on, no more */, WANT_SEARCH, WANT_USE, WANT_LEAVE };
enum { TO_NONE, TO_DEVICE, TO_CABLE };

_Static_assert(BT_ROWS_KNOWN == BT_KNOWN_MAX && BT_ROWS_MAX >= BT_KNOWN_MAX + BT_FOUND_MAX, "a row for each device");
_Static_assert(sizeof ((struct bts_row *)0)->name == BT_NAME, "a device's name");

static struct bso *self;                         /* the module's callbacks carry nothing; there is one module */

static int same6(const uint8_t *a, const uint8_t *b) { return !__builtin_memcmp(a, b, 6); }

/* ---- the page */
static void begin(struct bso *s) { s->page.seq++; __asm volatile("" ::: "memory"); }
static void end(struct bso *s, int rows)
{
    if (rows) s->page.c_rows++; else s->page.c_state++;
    __asm volatile("" ::: "memory");
    s->page.seq++;
    s->ops->news();
}
static int row_of(const struct bso *s, const uint8_t addr[6])
{
    for (int i = 0; i < s->page.n; i++) if (same6(s->addr[i], addr)) return i;
    return -1;
}
static int row_by_id(const struct bso *s, uint32_t id)
{
    for (int i = 0; i < s->page.n; i++) if (s->page.row[i].id == id) return i;
    return -1;
}
static void row_drop(struct bso *s, int i)       /* (inside begin / end) */
{
    if (s->page.fail_id == s->page.row[i].id) s->page.fail_id = 0;
    for (s->page.n--; i < s->page.n; i++) {
        s->page.row[i] = s->page.row[i + 1];
        __builtin_memcpy(s->addr[i], s->addr[i + 1], 6);
    }
}
static int row_add(struct bso *s, const struct bt_dev *d, unsigned flags)
{
    int i = row_of(s, d->addr);
    if (i < 0) {
        if (s->page.n == BT_ROWS_MAX) {          /* one of an earlier search makes room */
            for (i = 0; i < s->page.n; i++) {
                unsigned k = 0;
                while (k < s->bt.nfound && !same6(s->bt.found[k].addr, s->addr[i])) k++;
                if (s->page.row[i].flags == BTR_FOUND && k == s->bt.nfound) break;
            }
            if (i == s->page.n) return -1;
            row_drop(s, i);
        }
        i = s->page.n++;
        __builtin_memcpy(s->addr[i], d->addr, 6);
        s->page.row[i].id = 0;
        do { if (!++s->last_id) s->last_id = 1; } while (row_by_id(s, s->last_id) >= 0);
        s->page.row[i].id = s->last_id;
        s->page.row[i].flags = 0;
        s->page.row[i].name[0] = 0;
    }
    s->page.row[i].flags |= (uint8_t)flags;
    if (d->name[0]) __builtin_memcpy(s->page.row[i].name, d->name, BT_NAME);
    return i;
}
/* the flags that follow from elsewhere, and rows nobody needs any more */
static void rows_settle(struct bso *s)
{
    for (int i = s->page.n - 1; i >= 0; i--) {
        struct bts_row *r = &s->page.row[i];
        unsigned known = 0, use = s->bt.state == BT_CONNECTING || s->bt.state == BT_CONNECTED;
        for (unsigned k = 0; k < s->known.n; k++) known |= same6(s->known.d[k].addr, s->addr[i]);
        r->flags = (uint8_t)((r->flags & BTR_FOUND) | (known ? BTR_KNOWN : 0u) | (use && same6(s->bt.dev.addr, s->addr[i]) ? BTR_IN_USE : 0u));
        if (!r->flags) row_drop(s, i);
    }
}
static void fail(struct bso *s, unsigned why, const uint8_t *addr)
{
    int i = addr ? row_of(s, addr) : -1;
    s->page.fail = (uint8_t)why;
    s->page.fail_id = i >= 0 ? s->page.row[i].id : 0;
}
static unsigned shown(const struct bso *s)
{
    static const uint8_t of[] = { [BT_OFF] = BTS_RESTING, [BT_RESET] = BTS_STARTING, [BT_STARTING] = BTS_STARTING, [BT_IDLE] = BTS_IDLE,
        [BT_SCANNING] = BTS_SEARCHING, [BT_CONNECTING] = BTS_CONNECTING, [BT_CONNECTED] = BTS_CONNECTED, [BT_LEAVING] = BTS_LEAVING };
    return s->on ? of[s->bt.state] : BTS_OFF;
}

/* ---- the sound's way */
static void move(struct bso *s, unsigned to)
{
    if (s->to == to) return;
    s->to = (uint8_t)to;
}
static void soon(struct bso *s, int on)
{
    if (s->page.soon == on) return;
    begin(s);
    s->page.soon = (uint8_t)on;
    end(s, 0);
}
static void hold(struct bso *s)
{
    soon(s, 1);
    s->hold_ms = s->bt.now;
    bt_playing(&s->bt, 1);
}
static void step_hold(struct bso *s, uint32_t now)
{
    if (!s->page.soon) return;
    if (!s->page.heard || s->to || s->ops->playing()) { soon(s, 0); return; }     /* moved on, or Play was pressed here */
    if ((s->bt.sure && s->bt.said && s->bt.stream) || now - s->hold_ms >= HOLD_MS) {
        soon(s, 0);
        s->ops->pause(0);
    }
}
static void step_way(struct bso *s)
{
    if (!s->to) return;
    int bt = s->to == TO_DEVICE && s->bt.state == BT_CONNECTED;
    if (!s->ops->way(bt)) return;
    s->to = TO_NONE;
    if (bt != s->page.heard) {
        begin(s);
        s->page.heard = (uint8_t)bt;
        end(s, 0);
    }
    if (bt) {
        if (s->go_on) hold(s);
        s->go_on = s->chosen = 0;
    }
}

/* ---- what the module did */
static void linked(struct bso *s)
{
    struct bt_dev d = s->bt.dev;
    int back = s->page.fail == BTS_F_LOST && s->last_id && row_by_id(s, s->page.fail_id) >= 0 &&
               row_by_id(s, s->page.fail_id) == row_of(s, d.addr) && !s->ops->playing();
    int mine = s->chosen && same6(s->dev.addr, d.addr), known = 0;
    for (unsigned k = 0; k < s->known.n; k++) known |= same6(s->known.d[k].addr, d.addr);
    begin(s);
    (void)row_add(s, &d, 0);
    if (mine || (known && (s->take || back))) {
        if (bt_known_put(&s->known, &d)) s->ops->keep();
        fail(s, BTS_F_NONE, 0);
        move(s, TO_DEVICE);
    } else if (!known && row_of(s, d.addr) >= 0) {
        s->page.row[row_of(s, d.addr)].flags |= BTR_FOUND;       /* a stranger that called us: in the list, silent */
    }
    if (s->want == WANT_USE && mine) s->want = WANT_NONE;
    s->take = 0;
    rows_settle(s);
    end(s, 1);
}
static void changed(void)
{
    struct bso *s = self;
    unsigned now = s->bt.state, was = s->was;
    s->was = (uint8_t)now;
    if (now == BT_SCANNING || was == BT_SCANNING) {
        begin(s);
        for (unsigned i = 0; i < s->bt.nfound; i++) (void)row_add(s, &s->bt.found[i], BTR_FOUND);
        if (now != BT_SCANNING) s->page.searched = 1;
        rows_settle(s);
        end(s, 1);
    }
    if (now == was) return;
    if (now == BT_CONNECTED) linked(s);
    else if (was == BT_CONNECTED && now != BT_LEAVING) {         /* gone without being told to */
        begin(s);
        if (s->page.heard || s->to == TO_DEVICE) fail(s, BTS_F_LOST, s->bt.dev.addr);
        rows_settle(s);
        end(s, 1);
        s->go_on = s->chosen = 0;
        if (s->page.heard || s->to == TO_DEVICE) move(s, TO_CABLE);
    } else if (was == BT_CONNECTING || now == BT_CONNECTING) {
        begin(s);
        if (was == BT_CONNECTING && now != BT_LEAVING && s->bt.fail) {
            fail(s, BTS_F_CONNECT, s->bt.dev.addr);
            if (s->want == WANT_USE && same6(s->dev.addr, s->bt.dev.addr)) s->want = WANT_NONE;
            s->chosen = s->go_on = s->take = 0;  /* (the music waits: it was on its way to that device) */
        }
        rows_settle(s);
        end(s, 1);
    }
    if (now == BT_OFF && s->bt.fail == BT_F_SILENT) {
        begin(s); fail(s, BTS_F_SILENT, 0); end(s, 0);
        s->want = WANT_NONE;
        s->chosen = s->go_on = 0;
    } else if (now == BT_IDLE && s->bt.fail == BT_F_SCAN) { begin(s); fail(s, BTS_F_SEARCH, 0); end(s, 0); }
    begin(s);
    s->page.state = (uint8_t)shown(s);
    end(s, 0);
}
static void key(unsigned k)
{
    struct bso *s = self;
    if (!s->page.heard || s->to) return;         /* not its music */
    if (k == BT_K_NEXT || k == BT_K_PREV) s->ops->skip(k == BT_K_NEXT ? 1 : -1);
    else {
        if (k == BT_K_PLAY) { hold(s); return; }
        soon(s, 0);
        s->ops->pause(1);
        bt_playing(&s->bt, 0);                   /* (the player follows within a moment) */
    }
}
static void power(int on) { self->ops->power(on); }
static void send(const uint8_t *b, uint32_t n) { self->ops->send(b, n); }
static void again(void) { self->ops->again(); }
static const struct bt_ops bt_ops = { power, send, changed, key, again };

/* ---- what was asked */
static void step_want(struct bso *s, uint32_t now)
{
    struct bt *b = &s->bt;
    if (!s->want || !s->on) return;
    int to_it = s->want == WANT_USE && (b->state == BT_CONNECTING || b->state == BT_CONNECTED) && same6(b->dev.addr, s->dev.addr);
    switch (b->state) {
    case BT_OFF: bt_on(b, 0, now); return;
    case BT_IDLE:
        if (s->want == WANT_SEARCH) {
            s->want = WANT_NONE;                 /* (what was found before stays: nothing moves under the selection) */
            (void)bt_scan(b, now);
        } else if (s->want == WANT_USE) (void)bt_connect(b, &s->dev, now);
        else s->want = WANT_NONE;
        return;
    case BT_SCANNING:
        if (s->want == WANT_USE) (void)bt_connect(b, &s->dev, now);
        else s->want = WANT_NONE;
        return;
    case BT_CONNECTED:
        if (to_it) {                             /* there already, but silent */
            s->want = WANT_NONE;
            if (!s->page.heard) linked(s);
            return;
        }
        if (s->want == WANT_IDLE) { s->want = WANT_NONE; return; }
        if (s->page.heard || s->to) { move(s, TO_CABLE); if (s->page.heard) return; }
        (void)bt_disconnect(b, now);
        return;
    case BT_CONNECTING:
        if (!to_it && s->want != WANT_IDLE) (void)bt_disconnect(b, now);
        return;
    default: return;                             /* it starts or leaves: a moment */
    }
}

static void wish(struct bso *s, unsigned want)
{
    s->want = (uint8_t)want;
    s->take = 0;
    s->chosen = want == WANT_USE;
    if (want != WANT_USE) s->go_on = 0;
}
static void switch_on(struct bso *s, int take_last, int search, uint32_t now)
{
    begin(s);
    s->page.n = 0;
    s->page.searched = 0;
    fail(s, BTS_F_NONE, 0);
    for (unsigned k = 0; k < s->known.n; k++) (void)row_add(s, &s->known.d[k], BTR_KNOWN);
    s->was = BT_OFF;
    end(s, 1);
    s->want = WANT_NONE;
    s->take = take_last && s->known.n && !s->ops->playing();
    if (s->take) bt_on(&s->bt, &s->known.d[0], now);
    else if (search) s->want = s->known.n ? WANT_IDLE : WANT_SEARCH;
    begin(s);
    s->page.state = (uint8_t)shown(s);
    end(s, 0);
}

int32_t bso_request(struct bso *s, uint32_t what, uint32_t arg, int take_last, uint32_t now)
{
    int i;
    if (what == BTS_POWER) {
        if (arg > 1u) return SYS_EINVAL;
        if (arg == s->on) return APP_OK;
        s->on = (uint8_t)arg;
        s->ops->keep();
        if (arg) { switch_on(s, take_last, 1, now); return APP_OK; }
        s->go_on = s->chosen = s->take = 0;
        s->want = WANT_LEAVE;                    /* (bso_tick(): the sound first, then the module) */
        begin(s);
        fail(s, BTS_F_NONE, 0);
        s->page.state = BTS_OFF;
        end(s, 0);
        return APP_OK;
    }
    if (what < BTS_SEARCH || what > BTS_FORGET) return SYS_EINVAL;
    if (!s->on) return SYS_ENOSYS;
    switch (what) {
    case BTS_SEARCH:
        if (arg > 1u) return SYS_EINVAL;
        if (arg) wish(s, WANT_SEARCH);
        else {
            if (s->want == WANT_SEARCH) s->want = WANT_NONE;
            (void)bt_scan_stop(&s->bt, now);
        }
        break;
    case BTS_USE:
        if ((i = row_by_id(s, arg)) < 0) return SYS_EINVAL;
        __builtin_memcpy(s->dev.addr, s->addr[i], 6);
        __builtin_memcpy(s->dev.name, s->page.row[i].name, BT_NAME);
        s->go_on |= (uint8_t)(s->ops->playing() != 0);           /* (asked twice: it may be paused for the first already) */
        wish(s, WANT_USE);
        break;
    case BTS_DISCONNECT:
        wish(s, WANT_LEAVE);
        break;
    default:
        if ((i = row_by_id(s, arg)) < 0 || !(s->page.row[i].flags & BTR_KNOWN)) return SYS_EINVAL;
        if (s->page.row[i].flags & BTR_IN_USE) wish(s, WANT_LEAVE);
        (void)bt_known_drop(&s->known, s->addr[i]);
        s->ops->keep();
        begin(s);
        rows_settle(s);
        end(s, 1);
    }
    return APP_OK;
}

void bso_tick(struct bso *s, uint32_t now)
{
    int plays = s->ops->playing();
    if (plays && !s->to && !s->page.heard) {
        s->take = 0;                             /* by cable, and it stays there */
        if (s->page.fail == BTS_F_LOST) { begin(s); fail(s, BTS_F_NONE, 0); end(s, 0); }
    }
    if (!s->on) {
        if (s->page.heard || s->to) move(s, TO_CABLE);
        step_hold(s, now);
        step_way(s);
        if (!s->page.heard && !s->to && s->bt.state != BT_OFF) bt_off(&s->bt);
        return;
    }
    step_want(s, now);
    step_way(s);
    step_hold(s, now);
    bt_playing(&s->bt, s->page.heard && !s->to && (s->page.soon || s->ops->playing()));
    bt_tick(&s->bt, now);
    if (s->bt.state == BT_IDLE && now - s->bt.since >= REST_MS) bt_off(&s->bt);
}
void bso_rx(struct bso *s, const uint8_t *p, uint32_t n, uint32_t now) { bt_rx(&s->bt, p, n, now); }
void bso_off(struct bso *s) { s->on = 0; bt_off(&s->bt); }

void bso_init(struct bso *s, const struct bso_ops *ops)
{
    __builtin_memset(s, 0, sizeof *s);
    self = s;
    s->ops = ops;
    s->page.size = (uint16_t)sizeof s->page;
    s->page.version = BTS_STATUS_VERSION;
    bt_init(&s->bt, &bt_ops);
    s->bt.stay = 1;                              /* (how long it stays on alone is decided here) */
}
void bso_start(struct bso *s, int on, int take_last, uint32_t now)
{
    s->on = on != 0;
    if (s->on) switch_on(s, take_last, 0, now);
}
