/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* See ui_bt.h. */
#include "ui_bt.h"
#include "munix/svc_bt.h"
#include "munix/svc_settings.h"

/* the rows: the switch, the devices, the search, the setting. What a row stands for, as they come and go: */
enum { R_SWITCH = 0, /* 1..255: a device's id */ R_SEARCH = 256, R_AUTO };

static const volatile struct bts_status *page;
/* the page as it is shown: what a key does goes by this, whatever the system writes meanwhile. The names stay where they are
   (they always end in a NUL, and a changed one counts in c_rows) */
struct row { uint8_t id, flags; const char *name; };
static struct { uint16_t c_state, c_rows; uint8_t state, fail, heard, searched, soon, n, fail_id; struct row row[BT_ROWS_MAX]; } s;
static void take(const struct bts_status *p)
{
    s.c_state = p->c_state;
    s.c_rows = p->c_rows;
    s.state = p->state;
    s.fail = p->fail;
    s.heard = p->heard;
    s.searched = p->searched;
    s.soon = p->soon;
    s.fail_id = p->fail_id;
    s.n = p->n < BT_ROWS_MAX ? p->n : BT_ROWS_MAX;
    for (unsigned i = 0; i < s.n; i++) s.row[i] = (struct row){ p->row[i].id, p->row[i].flags, (const char *)page->row[i].name };
}
static uint8_t dev;                              /* the page of this device is open (its id), 0: the list */
static uint16_t asked;                           /* what OK asked for on this row (its key, 0: nothing): said there while the old link ends */
static uint8_t ends;                             /* ... and that is its end, not a new link */
static uint8_t self;                             /* SETK_BT_AUTO */
static char b_page[48], b_lost[48];              /* the two lines with a device's name in them */

static int ready(void) { return s.state >= BTS_IDLE; }
static const struct row *row_of(unsigned id)
{
    for (unsigned i = 0; id && i < s.n; i++) if (s.row[i].id == id) return &s.row[i];
    return 0;
}
static const struct row *in_use(void)
{
    for (unsigned i = 0; i < s.n; i++) if (s.row[i].flags & BTR_IN_USE) return &s.row[i];
    return 0;
}
static const char *name_of(const struct row *r) { return !r ? "Your device" : r->name[0] ? r->name : "Unnamed device"; }
/* in a sentence: a long name would push the rest of it out */
static const char *said(const struct row *r, const char *other)
{
    unsigned n = 0;
    while (r && r->name[n]) n++;
    return n && n <= 14u ? r->name : other;
}
static void line(char *b, unsigned n, const char *x, const char *y, const char *z)
{
    (void)ui_put(b, n, ui_put(b, n, ui_put(b, n, 0, x), y), z);
}

static int key_at(int i) { return !i ? R_SWITCH : i <= s.n ? s.row[i - 1].id : i == s.n + 1 ? R_SEARCH : R_AUTO; }
static int row_at(int key)
{
    for (int i = 1; i <= s.n; i++) if (s.row[i - 1].id == key) return i;
    return key == R_SEARCH ? s.n + 1 : key == R_AUTO ? s.n + 2 : 0;
}

static int p_count(void *c) { (void)c; return dev ? 2 : ready() ? s.n + 3 : 1; }
static const char *p_title(void *c) { (void)c; return dev ? name_of(row_of(dev)) : "Bluetooth"; }

enum { H_WHAT, H_SILENT, H_RESTS, H_PAIR, H_NONE, H_CANT, H_THERE, H_HERE, H_ANSWER, H_ENDS, H_LEAVES, H_AUTO, H_DROP, H_FORGET };
static const char *const help[][2] = {
    [H_WHAT] = { "Play on wireless headphones", "or a speaker." },
    [H_SILENT] = { "It didn't start.", "A tries again." },
    [H_RESTS] = { "Nothing was connected, so it", "saves the battery." },
    [H_PAIR] = { "Set your device to pairing. Often", "you hold its Bluetooth button." },
    [H_NONE] = { "Is your device set to pairing?", "A looks again." },
    [H_CANT] = { "It couldn't look just now.", "A tries again." },
    [H_THERE] = { "Your music goes on there.", "" },
    [H_HERE] = { "Your music plays here now.", "The device has its own volume too." },
    [H_ANSWER] = { "Is it on, and close by?", "A tries again." },
    [H_ENDS] = { b_page, "The music waits." },
    [H_LEAVES] = { b_page, "" },
    [H_AUTO] = { "After switching on, to the", "device you used last." },
    [H_DROP] = { "The music pauses.", "Play goes on by cable." },
    [H_FORGET] = { "To use it again, set it to", "pairing once more." },
};
static const char *p_item(void *c, int i, struct ui_item *it, char *val, unsigned vs, const char *t[2])
{
    static const char *const states[] = { [BTS_OFF] = "Off", [BTS_STARTING] = "One moment", [BTS_IDLE] = "On", [BTS_SEARCHING] = "On",
                                          [BTS_CONNECTING] = "On", [BTS_CONNECTED] = "On", [BTS_LEAVING] = "On", [BTS_RESTING] = "On, resting" };
    const struct row *on = in_use();
    const char *v = "", *act = "START", *name;
    int h, off = s.state == BTS_LEAVING;         /* (a moment: OK does nothing meanwhile) */
    (void)c;
    if (dev) {
        name = i ? "Forget this device" : "Disconnect";
        h = i ? H_FORGET : H_DROP;
    } else if (!i) {
        name = "Bluetooth";
        v = states[s.state & 7u];
        act = "CHANGE";
        off |= s.state == BTS_STARTING;
        h = s.state == BTS_SEARCHING ? H_PAIR : s.state == BTS_RESTING ? H_RESTS : s.state == BTS_OFF && s.fail == BTS_F_SILENT ? H_SILENT : H_WHAT;
    } else if (i <= s.n) {
        const struct row *r = &s.row[i - 1];
        name = name_of(r);
        act = "USE";
        h = H_THERE;
        if (r == on && s.state == BTS_CONNECTED) {
            v = "Connected";
            if (s.heard) {
                act = "OPEN";
                h = H_HERE;
            } else if (asked == r->id) {         /* chosen, the sound is on its way. (By itself it isn't: then OK brings it there) */
                v = "One moment";
                off = ends;
            }
        } else if (r == on && s.state == BTS_CONNECTING) {
            v = "Connecting";
            off = 1;
        } else if (s.state == BTS_LEAVING && asked == r->id) {
            v = ends ? "One moment" : "Connecting";
        } else if (s.fail == BTS_F_CONNECT && s.fail_id == r->id) {
            v = "No answer";
            h = H_ANSWER;
        }
    } else if (i == s.n + 1) {
        name = s.n ? "Look for more" : "Look for devices";
        h = H_PAIR;
        if (s.state == BTS_LEAVING && asked == R_SEARCH) v = "One moment";
        else if (s.state == BTS_SEARCHING) {
            name = "Looking for devices";
            off = 2;
        } else if (on) {
            line(b_page, sizeof b_page, "This disconnects ", said(on, "your device"), ".");
            h = H_ENDS + !s.heard;               /* (by cable it plays on) */
        } else if (s.fail == BTS_F_SEARCH) {
            h = H_CANT;
        } else if (s.searched && !s.n) {
            v = "None found";
            h = H_NONE;
        }
    } else {
        name = "Connect by itself";
        v = self ? "On" : "Off";
        act = "CHANGE";
        h = H_AUTO;
    }
    *it = (struct ui_item){ UI_ICON_NONE, off != 2, name, v[0] ? val : 0, { 0, 0 } };
    (void)ui_put(val, vs, 0, v);
    t[0] = help[h][0];
    t[1] = help[h][1];
    return off ? 0 : act;
}

static int p_ok(void *c, int i)
{
    struct ui_item it;
    char v[16];
    const char *t[2];
    int key = key_at(i);
    if (!p_item(c, i, &it, v, sizeof v, t)) return 0;
    if (dev) {
        int at = row_at(dev);
        (void)bts_req(i ? BTS_FORGET : BTS_DISCONNECT, dev);
        asked = dev;
        ends = 1;
        dev = 0;
        return 1 + at;
    }
    asked = (uint16_t)key;
    ends = 0;
    if (key == R_SWITCH) (void)bts_req(BTS_POWER, s.state == BTS_OFF);
    else if (key == R_SEARCH) (void)bts_req(BTS_SEARCH, 1);
    else if (key == R_AUTO) { self ^= 1u; (void)set_put(SETK_BT_AUTO, &self, 1); }
    else if (s.state == BTS_CONNECTED && s.heard && s.row[i - 1].flags & BTR_IN_USE) { asked = 0; dev = (uint8_t)key; return 1; }
    else (void)bts_req(BTS_USE, (uint32_t)key);
    return 0;
}
static int p_up(void *c)
{
    int at = dev ? 1 + row_at(dev) : 0;
    (void)c;
    dev = 0;
    return at;
}
const struct ui_page_ops bt_page_ops = { 0, p_title, p_count, p_item, p_ok, p_up };

int bt_init(void)
{
    struct bts_status n;
    self = 1;
    (void)set_get(SETK_BT_AUTO, &self, 1);
    page = bts_page();
    if (!page || !app_page_read(page, &n, sizeof n)) return 0;
    take(&n);
    return 1;
}

int bt_news(int *row)
{
    struct bts_status n;
    if (!page || !app_page_read(page, &n, sizeof n) || (n.c_state == s.c_state && n.c_rows == s.c_rows)) return 0;
    int key = dev ? dev : key_at(*row), was = ready();
    take(&n);
    if (s.state != BTS_LEAVING && s.state != BTS_CONNECTED && s.state != BTS_CONNECTING) asked = 0;     /* (the sound goes first, then the link) */
    if (s.state == BTS_CONNECTED && s.heard && !ends && in_use() && asked == in_use()->id) asked = 0;     /* it is there */
    if (dev) {                                   /* its page is about the device in use, and goes with it */
        const struct row *r = in_use();
        if (s.state == BTS_CONNECTED && r && r->id == dev) return 1;
        dev = 0;
    }
    *row = !ready() || !was ? 0 : row_at(key);
    return 1;
}

int bt_soon(void) { return s.soon; }
const char *bt_out(void) { return s.heard ? name_of(in_use()) : 0; }

int bt_lost(const char *t[3])
{
    if (s.fail != BTS_F_LOST) return 0;
    line(b_lost, sizeof b_lost, said(row_of(s.fail_id), "Your device"), ": off or too far.", "");
    t[0] = "Connection lost";
    t[1] = b_lost;
    t[2] = "Play goes on by cable.";
    return 1;
}
