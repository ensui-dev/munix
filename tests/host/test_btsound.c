/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/btsound with the real driver (services/bt), a module that answers and a player that pauses after a moment. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/btsound.h"

static unsigned checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %d: %s (t=%u)\n", __LINE__, #c, t); } } while (0)

static struct bso s;
static uint32_t t;
/* the player */
static int plays, fade, way, keeps, skips, switched;
/* the module */
static int powered, mute_module, link, calls_itself;
static uint32_t ready_at, answer_at;
static char answer[64];
static unsigned answer_n;
static const uint8_t *dev_of[3] = { (const uint8_t *)"\1\2\3\4\5\6", (const uint8_t *)"\1\2\3\4\5\7", (const uint8_t *)"\1\2\3\4\5\10" };
static const char *const name_of[3] = { "One", "Two", "Three" };
static int away[3];                              /* doesn't answer */

static void say(const char *b, unsigned n, uint32_t in) { memcpy(answer, b, n); answer_n = n; answer_at = t + in; }
static unsigned frame(char *b, const char *head, int d)
{
    unsigned h = (unsigned)strlen(head), l = (unsigned)strlen(name_of[d]);
    memcpy(b, head, h);
    b[h] = (char)('0' + (6 + l) / 10); b[h + 1] = (char)('0' + (6 + l) % 10);
    memcpy(b + h + 2, dev_of[d], 6);
    memcpy(b + h + 8, name_of[d], l);
    return h + 8 + l;
}
static void m_power(int on)
{
    powered = on; link = -1; answer_n = 0;
    ready_at = on && !mute_module ? t + 500 : 0;
}
static void m_send(const uint8_t *b, uint32_t n)
{
    char f[64];
    (void)n;
    if (!powered) return;
    switch (b[1]) {
    case 'Q':
        if (link >= 0) say(f, frame(f, "CQO", link), 100); else say("CQI", 3, 100);
        break;
    case 'S': { unsigned k = frame(f, "CS", 0); k += frame(f + k, "CS", 1); k += frame(f + k, "CS", 2); say(f, k, 1500); break; }
    case 'P': say("CPOK", 4, 100); break;
    case 'L': case 'H':
        for (int i = 0; i < 3; i++) if (!memcmp(b + 4, dev_of[i], 6)) {
            if (away[i]) say("CLER", 4, 2000); else { link = i; say("CLOK", 4, 1000); }
        }
        break;
    case 'T': link = -1; say("CTOK", 4, 100); break;
    case 'Y': say("CYOK", 4, 100); break;
    case 'C': say("CKKK", 4, 100); break;
    default: break;
    }
}
static void m_again(void) { }
static int p_playing(void) { return plays; }
static int early;                                /* the music went on before the module let it through */
static void p_pause(int on)
{
    if (on && plays) fade = 3;
    if (!on && !plays && way && !(s.bt.sure && s.bt.said && s.bt.stream)) early++;
    plays = !on;
}
static void p_skip(int by) { skips += by; }
static int asked;                                /* the output asked for last: the player does it when it is silent */
static int p_way(int bt)
{
    if (asked != bt) { asked = bt; if (bt != way) p_pause(1); }
    return way == bt;
}
static void p_keep(void) { keeps++; }
static void p_news(void) { if (s.page.seq & 1u) { /* never told in the middle */ failed++; } }
static const struct bso_ops ops = { m_power, m_send, m_again, p_playing, p_pause, p_skip, p_way, p_keep, p_news };

static void step(void)
{
    t += 100;
    if (fade) fade--;
    if (!plays && !fade && way != asked) { way = asked; switched++; }
    if (ready_at && t >= ready_at) { ready_at = 0; say("CV13", 4, 0); if (calls_itself) link = calls_itself - 1; }
    if (answer_n && t >= answer_at) { unsigned n = answer_n; char a[64]; memcpy(a, answer, n); answer_n = 0; bso_rx(&s, (const uint8_t *)a, n, t); }
    bso_tick(&s, t);
    CHECK(s.page.heard == way || s.to);
    CHECK(!s.page.soon || (way && !plays && t - s.hold_ms <= 2600u));
    CHECK(!way || s.bt.state == BT_CONNECTED || s.to);
    for (int i = 0; i < s.page.n; i++) for (int k = 0; k < i; k++)
        CHECK(s.page.row[i].id != s.page.row[k].id && memcmp(s.addr[i], s.addr[k], 6));
}
static void run(uint32_t ms) { for (uint32_t e = t + ms; t < e;) step(); }
static void fresh(int known)
{
    t += 1000; plays = fade = way = asked = keeps = skips = switched = 0; mute_module = calls_itself = 0; link = -1; powered = 0;
    answer_n = 0; ready_at = 0; memset(away, 0, sizeof away);
    bso_init(&s, &ops);
    for (int i = known - 1; i >= 0; i--) {
        struct bt_dev d = { { 0 }, { 0 } };
        memcpy(d.addr, dev_of[i], 6); strcpy(d.name, name_of[i]);
        bt_known_put(&s.known, &d);
    }
}
static int row_add_for_test(const struct bt_dev *d)            /* as a search finds it */
{
    s.bt.state = BT_SCANNING; s.was = BT_SCANNING; s.bt.nfound = 1; s.bt.found[0] = *d;
    s.bt.ops->changed();
    return 0;
}
static int row(int d) { for (int i = 0; i < s.page.n; i++) if (!memcmp(s.addr[i], dev_of[d], 6)) return i; return -1; }
static uint32_t id(int d) { return row(d) < 0 ? 0u : s.page.row[row(d)].id; }
static int32_t ask(uint32_t w, uint32_t a) { return bso_request(&s, w, a, 1, t); }

int main(void)
{
    /* off: nothing is powered, nothing can be asked */
    fresh(0); bso_start(&s, 0, 1, t); run(3000);
    CHECK(!powered && s.page.state == BTS_OFF && ask(BTS_SEARCH, 1) == SYS_ENOSYS && ask(99, 0) == SYS_EINVAL);
    /* on with no known device: it searches at once; the rows keep their order; a device is used, the music goes on there */
    plays = 1;
    CHECK(ask(BTS_POWER, 1) == APP_OK && keeps == 1);
    run(1200); CHECK(s.page.state == BTS_SEARCHING);
    run(3000); CHECK(s.page.n == 3 && row(0) == 0 && row(2) == 2 && plays && !way);
    CHECK(!strcmp(s.page.row[1].name, "Two") && s.page.row[1].flags == BTR_FOUND);
    uint32_t two = id(1);
    CHECK(ask(BTS_USE, two) == APP_OK && ask(BTS_USE, 200) == SYS_EINVAL);
    run(4000);
    CHECK(s.page.state == BTS_CONNECTED && s.page.heard && plays && way == 1 && switched == 1);
    CHECK(s.page.row[1].id == two && s.page.row[1].flags == (BTR_KNOWN | BTR_FOUND | BTR_IN_USE) && s.known.n == 1 && keeps == 2);
    /* its keys */
    bso_rx(&s, (const uint8_t *)"CBOK", 4, t); CHECK(skips == 1);
    run(1500); bso_rx(&s, (const uint8_t *)"CAOK", 4, t); CHECK(skips == 0);
    run(1500); bso_rx(&s, (const uint8_t *)"CPOK", 4, t); CHECK(!plays);
    run(2000); bso_rx(&s, (const uint8_t *)"CCOK", 4, t); CHECK(!plays && s.page.soon);
    run(2600); CHECK(plays && !early);
    /* the key again while the music still waits: it stays paused */
    bso_rx(&s, (const uint8_t *)"CPOK", 4, t); run(2000); CHECK(!plays);
    bso_rx(&s, (const uint8_t *)"CCOK", 4, t); run(300); CHECK(s.page.soon);
    bso_rx(&s, (const uint8_t *)"CPOK", 4, t); run(3000); CHECK(!plays && !s.page.soon);
    bso_rx(&s, (const uint8_t *)"CCOK", 4, t); run(3000); CHECK(plays && !early);
    /* another one: a pause, there, and on */
    CHECK(ask(BTS_USE, id(2)) == APP_OK); run(8000);
    CHECK(s.page.heard && plays && link == 2 && s.known.n == 2 && s.page.row[2].flags & BTR_IN_USE && !(s.page.row[1].flags & BTR_IN_USE));
    /* lost: paused, by cable, and it says who; nothing starts by itself */
    link = -1; bso_rx(&s, (const uint8_t *)"CLOFF", 2, t); run(3000);
    CHECK(!plays && !way && s.page.fail == BTS_F_LOST && s.page.fail_id == id(2) && s.page.state == BTS_IDLE);
    /* it comes back by itself while paused: there again, still paused */
    link = 2; run(4000); CHECK(way == 1 && !plays && s.page.fail == BTS_F_NONE);
    /* lost again, then play by cable: the note goes; it comes back: silent, the music stays by cable */
    link = -1; run(4000); CHECK(!way && s.page.fail == BTS_F_LOST);
    plays = 1; run(200); CHECK(s.page.fail == BTS_F_NONE && s.page.fail_id == 0);
    link = 2; run(4000); CHECK(s.page.state == BTS_CONNECTED && !way && plays && !s.page.heard);
    /* chosen now: there, and the music goes on */
    CHECK(ask(BTS_USE, id(2)) == APP_OK); run(2000); CHECK(way == 1 && plays);
    /* search while connected: paused, by cable, the search runs, the known ones stay */
    CHECK(ask(BTS_SEARCH, 1) == APP_OK); run(2000); CHECK(!plays && !way && s.page.state == BTS_SEARCHING && row(1) == 1);
    CHECK(ask(BTS_SEARCH, 0) == APP_OK && s.page.state == BTS_IDLE && s.page.searched);
    /* forget the one in use */
    CHECK(ask(BTS_USE, id(2)) == APP_OK); run(4000); CHECK(way == 1);
    plays = 1; run(1500);
    CHECK(ask(BTS_FORGET, id(0)) == SYS_EINVAL && ask(BTS_FORGET, id(2)) == APP_OK); run(3000);
    CHECK(!way && !plays && link < 0 && s.known.n == 1);
    /* five minutes alone: it rests; a device wakes it */
    run(301000); CHECK(!powered && s.page.state == BTS_RESTING);
    CHECK(ask(BTS_USE, id(1)) == APP_OK); run(5000); CHECK(way == 1 && !plays);
    /* off while the music waits for the module: no longer "soon" */
    bso_rx(&s, (const uint8_t *)"CCOK", 4, t); run(300); CHECK(s.page.soon && !plays);
    CHECK(ask(BTS_POWER, 0) == APP_OK); run(1000); CHECK(!s.page.soon && !plays && !way && !powered);
    CHECK(ask(BTS_POWER, 1) == APP_OK); run(5000); CHECK(way == 1 && !plays);      /* (known: taken by itself) */
    /* off while it plays there: paused, by cable, then the module off */
    plays = 1; run(1500);
    CHECK(ask(BTS_POWER, 0) == APP_OK && powered); run(1000); CHECK(!plays && !way && !powered && s.page.state == BTS_OFF);

    /* a start with a known device: taken by itself, without playing */
    fresh(2); bso_start(&s, 1, 1, t); CHECK(s.page.n == 2); run(4000);
    CHECK(way == 1 && !plays && link == 0);
    /* not with the setting off, nor while music plays; a device that calls stays silent then */
    fresh(2); bso_start(&s, 1, 0, t); run(4000); CHECK(!powered && s.page.state == BTS_RESTING && !way);
    fresh(2); plays = 1; bso_start(&s, 1, 1, t); run(4000); CHECK(!way && plays);
    fresh(2); calls_itself = 1; plays = 1; CHECK(ask(BTS_POWER, 1) == APP_OK); run(6000);
    CHECK(s.page.state == BTS_CONNECTED && !way && plays);
    /* music starts by cable before the known device answers: it stays by cable */
    fresh(1); bso_start(&s, 1, 1, t); run(900); plays = 1; run(5000); CHECK(!way && plays);
    /* away: it says so, the music waits */
    fresh(2); away[1] = 1; bso_start(&s, 1, 0, t); plays = 1; CHECK(ask(BTS_USE, id(1)) == APP_OK); run(8000);
    CHECK(s.page.fail == BTS_F_CONNECT && s.page.fail_id == id(1) && s.page.state == BTS_IDLE && !way);
    /* another row while it is still trying */
    fresh(2); away[1] = 1; bso_start(&s, 1, 0, t); CHECK(ask(BTS_USE, id(1)) == APP_OK); run(1500);
    CHECK(s.page.state == BTS_CONNECTING && ask(BTS_USE, id(0)) == APP_OK); run(8000); CHECK(way == 1 && link == 0);
    /* a full list: those of an earlier search make room, known ones and today's stay */
    fresh(1); bso_start(&s, 1, 0, t);
    for (int i = 0; i < 20; i++) {
        struct bt_dev d = { { 9, 9, 9, 9, 9, (uint8_t)i }, "x" };
        (void)row_add_for_test(&d);
        CHECK(s.page.n <= BT_ROWS_MAX && row(0) == 0);
    }
    CHECK(s.page.n == BT_ROWS_MAX && s.addr[BT_ROWS_MAX - 1][5] == 19 && s.addr[1][5] == 9);
    /* a module that doesn't start */
    fresh(0); mute_module = 1; bso_start(&s, 0, 1, t); CHECK(ask(BTS_POWER, 1) == APP_OK); run(8000);
    CHECK(s.page.fail == BTS_F_SILENT && !powered && s.on);
    mute_module = 0; CHECK(ask(BTS_SEARCH, 1) == APP_OK); run(4000); CHECK(s.page.n == 3);

    /* anything in any order: the rules hold (step() checks them) */
    srand(7);
    fresh(2); bso_start(&s, 1, 1, t);
    for (int i = 0; i < 60000; i++) {
        int r = rand() % 400;
        if (r < 6) (void)ask(BTS_POWER + (uint32_t)(rand() % 5), (uint32_t)(rand() % 9));
        else if (r == 6) (void)ask(BTS_USE, id(rand() % 3));
        else if (r == 7) { link = -1; }
        else if (r == 8 && powered) link = rand() % 3;
        else if (r == 9) { if (plays) p_pause(1); else plays = 1; }
        else if (r == 10) away[rand() % 3] ^= 1;
        else if (r == 11) { uint8_t b[12]; for (int k = 0; k < 12; k++) b[k] = (uint8_t)("CLHQSOKPT0\0B"[rand() % 12]); bso_rx(&s, b, 12, t); }
        else if (r == 12) mute_module = !(rand() % 4);
        step();
    }
    printf("%s %u checks, %u failed\n", failed ? "FAILED" : "PASS", checks, failed);
    return failed != 0;
}
