/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/bt/bt.c against a module that answers as the stock firmware expects (peripherals.md § 3), then against one
   that says anything: with an argument, that many random bursts and calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/bt.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 12) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static struct bt b;
static int pw, changes, keys, lastkey, tells;
static uint8_t sent[10];
static uint32_t nsent, t, ytime, ygap = ~0u;
static int agains;
static void again(void) { agains++; }
static void power(int on) { pw = on; }
static void m_send(const uint8_t *p);
static int m_on;
static void send(const uint8_t *p, uint32_t n)
{
    if (m_on) m_send(p);
    CHECK(pw == 1 && n >= 5 && n <= 10 && p[0] == 'C');       /* nothing is driven into a module that is off */
    memcpy(sent, p, n); nsent = n; tells += p[1] == 'Y';
    if (p[1] == 'Y') { if (t - ytime < ygap) ygap = t - ytime; ytime = t; }
}
static void changed(void) { changes++; }
static int follow;                               /* the player does what a key says */
static void key(unsigned k)
{
    keys++; lastkey = (int)k;
    if (follow && (k == BT_K_PLAY || k == BT_K_PAUSE)) bt_playing(&b, k == BT_K_PLAY);
}
static const struct bt_ops ops = { power, send, changed, key, again };
static void rx(const char *s) { bt_rx(&b, (const uint8_t *)s, (uint32_t)strlen(s), t); }
static void run(uint32_t ms) { for (uint32_t e = t + ms; t != e;) { t += 100; bt_tick(&b, t); } }
static int was(const char *s, uint32_t n) { int r = nsent == n && !memcmp(sent, s, n); nsent = 0; return r; }
/* everything it is told, answered at once */
static void gap(void) { t += 300; }                 /* the last command is long done */
static void ok(void) { if (nsent) { char c = (char)sent[1]; nsent = 0; rx(c == 'Y' ? "CKKKCYOK" : c == 'Q' ? "CQO06\1\2\3C\5\6" : "CKKK"); } }
static void calm(uint32_t ms) { for (uint32_t i = 0; i < ms; i += 100) { run(100); ok(); } }
static const struct bt_dev A = { { 1, 2, 3, 'C', 5, 6 }, "Ear" }, B = { { 1, 2, 3, 6, 5, 'C' }, "" };

static void start(uint32_t t0, const struct bt_dev *last)
{
    t = t0; pw = 1; keys = 0; nsent = 0;
    bt_init(&b, &ops);
    bt_on(&b, last, t);
    CHECK(pw == 0 && b.state == BT_RESET);
    run(100);
    CHECK(pw == 1 && b.state == BT_STARTING && !nsent);
    rx("CQI"); rx("CH");
    CHECK(b.state == BT_STARTING);
    rx("CV1");
}
static void link(void) { CHECK(bt_connect(&b, &A, t) == 0); rx("CLOK"); CHECK(b.state == BT_CONNECTED); }

/* ---- a module as the AP30's behaves (M-144): it takes one command from its queue each time the line wakes it. A command
   that comes while it is at work, or speaks by itself, stays in the queue: from then on it is late by one more */
static char mq[64];
static uint8_t mv[64];
static uint32_t mt, mn, mbusy, mdue, mdepth, msends;
static int mlink, mstream, mopen, mpend, mpw, restarts;      /* two gates (T37): the stream, which the speaker's key and CC00 turn
                                                    over, and the one CY0 sets. Heard only through both */
static int mword;                                /* the key's next word: they take turns, whatever CC00 did */
static int msis;                                 /* a sister module: "left" in the words of a connect */
static int heard_now(void) { return mlink && mstream && mopen; }
static uint32_t mup;
static void m_wake(void) { mbusy = t + 108; mdue = t + 108; mpend = 1; }
static void m_send(const uint8_t *p)
{
    msends++;
    CHECK(mn < 60);
    mq[mn] = (char)p[1]; mv[mn++] = p[3];
    if ((int32_t)(t - mbusy) >= 0) m_wake();
    if (mn > mdepth) mdepth = mn;
}
static void m_run(uint32_t ms)
{
    for (uint32_t e = t + ms; t != e;) {
        t += 20;
        if (pw != mpw) {                         /* the power: it starts with nothing queued, and says so after 1.3 s */
            mpw = pw; mup = t + 1300; mn = 0; mpend = mlink = mstream = mopen = 0;
        }
        if (mup && pw && (int32_t)(t - mup) >= 0) { mup = 0; restarts++; mbusy = t; rx("CV13"); }
        if (mpend && (int32_t)(t - mdue) >= 0) {
            char c = mq[0]; uint8_t v = mv[0];
            mpend = 0;
            memmove(mq, mq + 1, mn); memmove(mv, mv + 1, mn); mn--;
            if (c == 'Y') { mopen = v != 0; rx("CKKKCYOK"); }
            else if (c == 'C') { mstream = mlink && !mstream; rx("CKKK"); }
            else if (c == 'T') { mlink = mstream = 0; rx(msis ? "CKKKCLOK" : "CKKKCTOK"); }
            else if (c == 'Q') { if (mlink) bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); else rx(msis ? "CKKK" : "CQI"); }
            else if (c == 'L') { mlink = mstream = mopen = 1; mword = 0; rx("CKKKCLOK"); }
            else rx("CKKK");
        }
        if (++mt % 5u == 0) bt_tick(&b, t);
    }
}
static void m_key(void)
{
    if (!mlink) return;
    if (mn && mpend && msends % 3u == 0) { mq[mn] = 'Q'; mv[mn++] = 0; }
    mbusy = t + 108;
    mstream = !mstream;
    mword = !mword;
    rx(mword ? "CCOK" : "CPOK");
}
static void late(uint32_t t0, int sis)
{
    uint32_t most = 0;
    msis = sis; follow = 1;
    start(t0, 0);
    mn = mdepth = 0; mpend = 0; mbusy = t; mlink = mstream = mopen = 1; mword = 0; m_on = 1; mpw = 1; mup = 0; restarts = 0;
    link();
    m_run(1500); CHECK(b.sure && !heard_now() && mstream);
    /* without anything in between it never falls behind */
    for (int i = 0; i < 20; i++) { bt_playing(&b, !b.playing); m_run(2000); CHECK(b.sure && heard_now() == b.playing && b.lag == 0); }
    /* one key at a time: each turns the music over, at once, whoever started or stopped it before */
    for (int i = 0; i < 60; i++) {
        int p0 = b.playing;
        if (i % 3 == 2) { bt_playing(&b, !p0); m_run(4000); CHECK(heard_now() == !p0); p0 = !p0; }
        m_key(); CHECK(b.playing == !p0); m_run(4000);
        CHECK(b.sure && heard_now() == b.playing && mstream == b.stream && b.lag == 0);
    }
    /* keys, 0.1 to 1.5 s apart: some seconds after the last it does what is wanted, whatever is queued */
    for (int i = 0; i < 300; i++) {
        for (uint32_t k = 1u + (uint32_t)i % 7u; k--;) { m_key(); m_run(100u + 20u * ((uint32_t)i * 37u % 70u)); }
        m_run(7000);                             /* (a restart in it) */
        CHECK(b.state == BT_CONNECTED && b.sure && heard_now() == b.playing);
        if (b.lag > most) most = b.lag;
        if (bad) return;
    }
    CHECK(most >= 3);
    /* a finger's rhythm, 0.44 to 0.94 s (T37, third build: a poll 0.5 s after each word met the next one, five times in a
       row, and the module was started again): nothing is sent in between, and nobody has to start it again */
    int r0 = restarts;
    for (int i = 0; i < 40; i++) {
        for (int k = 0; k < 10; k++) { m_key(); m_run(440u + 20u * (uint32_t)((i * 7 + k * 11) % 26)); }
        m_run(5000);
        CHECK(b.state == BT_CONNECTED && b.sure && heard_now() == b.playing);
    }
    CHECK(restarts == r0);
    if (getenv("BT_SHOW")) printf("finger's rhythm: started again %d times in 40 rounds\n", restarts - r0);
    if (getenv("BT_SHOW")) printf("late: %u deep, %u polls at most, started again %d times\n", mdepth, most, restarts);
    /* late by four: start, stop and disconnect get through all the same */
    while (mn < 4) { mq[mn] = 'Q'; mv[mn++] = 0; }
    bt_playing(&b, !b.playing); m_run(4000); CHECK(b.sure && heard_now() == b.playing && b.lag >= 3);
    CHECK(bt_disconnect(&b, t) == 0); m_run(3500); CHECK(!mlink && b.state == BT_IDLE);
    /* later than we care to wait: the power ends it */
    m_on = 0; start(t0, 0); link(); bt_playing(&b, 1);
    CHECK(bt_disconnect(&b, t) == 0);
    for (int i = 0; i < 40; i++) { run(100); if (nsent) { nsent = 0; rx("CQO06\1\2\3C\5\6"); } }
    CHECK(b.state == BT_RESET && pw == 0); run(200); rx("CV13"); CHECK(b.state == BT_IDLE);
}

static void talk(uint32_t t0)
{
    char f[64];
    /* no module: off again after 6 s */
    t = t0; bt_init(&b, &ops); bt_on(&b, 0, t); run(6000);
    CHECK(b.state == BT_STARTING);
    run(200);
    CHECK(b.state == BT_OFF && b.fail == BT_F_SILENT && pw == 0);
    CHECK(bt_scan(&b, t) < 0 && bt_connect(&b, &A, t) < 0 && bt_disconnect(&b, t) < 0);

    start(t0, 0);
    CHECK(b.state == BT_IDLE && !nsent);
    CHECK(bt_scan(&b, t) == 0 && was("CS00\0", 5) && bt_scan(&b, t) < 0);
    /* two devices in one burst, an address with a 'C' in it; one again, now with a name; one twice */
    bt_rx(&b, (const uint8_t *)"CS09\1\2\3C\5\6EarCS06\1\2\3\6\5C", 23, t);
    CHECK(b.nfound == 2 && !memcmp(&b.found[0], &A, sizeof A) && !memcmp(&b.found[1], &B, sizeof B) && !b.bad);
    bt_rx(&b, (const uint8_t *)"CS09\1\2\3\6\5CTwoCS09\1\2\3C\5\6Ear", 26, t);
    CHECK(b.nfound == 2 && !strcmp(b.found[1].name, "Two"));
    /* a name too long, cut at a whole character; a control character; more devices than fit */
    memcpy(f, "CS39\7\7\7\7\7\7", 10); memset(f + 10, 'x', 30); memcpy(f + 40, "\xC3\xA9z", 3); f[12] = 7;
    bt_rx(&b, (const uint8_t *)f, 43, t);
    CHECK(b.nfound == 3 && strlen(b.found[2].name) == 30 && b.found[2].name[2] == '?');
    for (int i = 0; i < 9; i++) { memcpy(f, "CS06\11\1\1\1\1", 9); f[9] = (char)i; bt_rx(&b, (const uint8_t *)f, 10, t); }
    CHECK(b.nfound == BT_FOUND_MAX && !b.bad);
    rx("CSEN");
    CHECK(b.state == BT_IDLE && b.nfound == BT_FOUND_MAX);
    /* a scan without an end */
    bt_scan(&b, t); run(2900); CHECK(was("CS00\0", 5)); run(100); CHECK(was("CQ00\0", 5)); run(2900); CHECK(!nsent);   /* asked meanwhile whether it is connected */
    run(24000); CHECK(b.state == BT_SCANNING);
    run(100); CHECK(b.state == BT_IDLE && was("CP00\0", 5));
    bt_scan(&b, t); rx("CSER"); CHECK(b.state == BT_IDLE && b.fail == BT_F_SCAN);

    /* connecting: asked again after 9 s, given up after 30 */
    gap(); nsent = 0; CHECK(bt_connect(&b, &A, t) == 0 && was("CL06\1\2\3C\5\6", 10));
    int saw = 0;
    for (int i = 0; i < 299; i++) { run(100); if (nsent == 10) saw += was("CH06\1\2\3C\5\6", 10); if (nsent == 5 && sent[1] == 'Q') rx("CQL"); }
    CHECK(saw == 1 && b.state == BT_CONNECTING);
    run(100); CHECK(b.state == BT_IDLE && b.fail == BT_F_TIMEOUT && was("CT00\0", 5)); rx("CKKK"); gap();
    bt_connect(&b, &A, t); rx("CLER"); CHECK(b.state == BT_IDLE && b.fail == BT_F_CONNECT); gap();
    bt_connect(&b, &A, t); rx("CQI"); CHECK(b.state == BT_CONNECTING);
    nsent = 0; rx("CLOK"); CHECK(b.state == BT_CONNECTED && !nsent);
    run(400); CHECK(!nsent); run(100); CHECK(was("CY0\0\0", 5)); rx("CKKKCYOK");
    bt_playing(&b, 1); CHECK(!nsent); run(900); CHECK(!nsent); run(100); CHECK(was("CY0\x14\0", 5));
    bt_playing(&b, 1); CHECK(!nsent);
    /* the headphones' keys, two in one burst */
    t += 3000; rx("CC"); CHECK(keys == 1 && lastkey == BT_K_PAUSE && !b.stream);
    rx("CACB"); CHECK(keys == 3 && lastkey == BT_K_NEXT && !b.bad);
    /* the poll, and a name that comes with its answer */
    rx("CYOK"); CHECK(b.sure && b.said);
    /* the player went on all the same: the stream is turned on again, once, and nothing else is told */
    int n1 = tells; nsent = 0; run(1200); CHECK(was("CC00\0", 5) && b.turn); rx("CKKK"); CHECK(b.stream && !b.turn); calm(3000); CHECK(tells == n1);
    nsent = 0; for (int i = 0; i < 90 && !nsent; i++) run(100);
    CHECK(was("CQ00\0", 5) && t - b.noise >= 10000u); int c0 = changes;      /* no poll for 10 s after a key */
    bt_rx(&b, (const uint8_t *)"CQO10\1\2\3C\5\6Ears", 15, t); CHECK(!strcmp(b.dev.name, "Ears") && changes == c0 + 1);
    bt_rx(&b, (const uint8_t *)"CQO10\1\2\3C\5\6Ears", 15, t); CHECK(changes == c0 + 1);
    bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); CHECK(!strcmp(b.dev.name, "Ears"));
    /* gone by itself; by us, with its last words late */
    rx("CQI"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    link(); rx("CL"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    link(); run(500); ok(); gap(); nsent = 0; CHECK(bt_disconnect(&b, t) == 0 && was("CT00\0", 5));
    bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); CHECK(b.state == BT_LEAVING);
    rx("CTOK"); CHECK(b.state == BT_IDLE && b.fail == BT_F_NONE);
    link(); nsent = 0; bt_disconnect(&b, t); CHECK(!nsent); run(500); CHECK(was("CT00\0", 5)); run(300); CHECK(was("CQ00\0", 5)); rx("CQI"); CHECK(b.state == BT_IDLE && !b.fail);
    /* "left" in the words of a connect (a sister module): two polls that find nothing confirm it; one that does: told again */
    link(); run(500); ok(); gap(); bt_disconnect(&b, t); CHECK(was("CT00\0", 5)); rx("CKKKCLOK"); CHECK(b.state == BT_LEAVING);
    for (int i = 0; i < 12 && b.state == BT_LEAVING; i++) { run(100); if (nsent) { CHECK(was("CQ00\0", 5)); rx("CKKK"); } }
    CHECK(b.state == BT_IDLE && !b.fail && pw == 1);
    link(); run(500); ok(); gap(); bt_disconnect(&b, t); rx("CKKKCLOK"); nsent = 0; run(400); CHECK(was("CQ00\0", 5));
    bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); run(400); CHECK(was("CT00\0", 5) && b.state == BT_LEAVING); rx("CKKKCTOK"); CHECK(b.state == BT_IDLE);
    /* "connected", and then that it is not: true until a poll has found it connected */
    gap(); link(); rx("CHERCLER"); CHECK(b.state == BT_IDLE && b.fail == BT_F_CONNECT);
    gap(); link(); bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); rx("CLER"); CHECK(b.state == BT_CONNECTED); rx("CTOK"); gap();
    /* the module started again; the module went deaf */
    link(); rx("CV1"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    CHECK(b.playing); link(); calm(2000); agains = 0; run(20000);
    CHECK(b.state == BT_CONNECTED && b.deaf == 1 && pw == 1 && agains == 1);      /* it streams: left alone */
    bt_playing(&b, 0); run(100); CHECK(b.state == BT_RESET && pw == 0); run(100); CHECK(b.state == BT_STARTING && pw == 1);
    nsent = 0; rx("CV13"); CHECK(b.state == BT_CONNECTING && was("CL06\1\2\3C\5\6", 10)); rx("CLOK"); CHECK(b.state == BT_CONNECTED);
    for (int i = 0; i < 130 && b.state == BT_CONNECTED; i++) run(100);
    CHECK(b.state == BT_RESET && b.want); run(7000);               /* resting: started again; no answer: off */
    CHECK(b.state == BT_OFF && b.fail == BT_F_SILENT && pw == 0);
    start(t0, 0); link(); bt_playing(&b, 1); calm(2000); run(20000); CHECK(b.deaf == 1); rx("CKKK"); CHECK(!b.deaf && b.state == BT_CONNECTED);
    /* nobody connects: off after 45 s, not while its screen is open */
    start(t0, 0);
    for (int i = 0; i < 449; i++) { run(100); if (nsent) { nsent = 0; rx("CQI"); } }
    CHECK(b.state == BT_IDLE); run(100); CHECK(b.state == BT_OFF && !b.fail);
    start(t0, 0); b.stay = 1;
    for (int i = 0; i < 900; i++) { run(100); if (nsent) { nsent = 0; rx("CQI"); } }
    CHECK(b.state == BT_IDLE);
    /* the last device by itself; a device that connected while a scan ran */
    start(t0, &A); CHECK(b.state == BT_CONNECTING && was("CL06\1\2\3C\5\6", 10));
    rx("CHOK"); CHECK(b.state == BT_CONNECTED); bt_off(&b); CHECK(pw == 0 && b.state == BT_OFF);
    rx("CP"); CHECK(b.state == BT_OFF);
    start(t0, 0); bt_scan(&b, t); bt_rx(&b, (const uint8_t *)"CQO09\1\2\3C\5\6Ear", 14, t);
    CHECK(b.state == BT_CONNECTED && !strcmp(b.dev.name, "Ear"));
    /* as the AP30's module says it: noise, "CV13"; the connect waits for the end of the search; "CH" with a device is
       the call, "CHOK" the link */
    t = t0; bt_init(&b, &ops); bt_on(&b, 0, t); run(100); rx("\xFF"); rx("\xFF"); rx("CV13");
    CHECK(b.state == BT_IDLE && !b.bad);
    bt_scan(&b, t); rx("CKKK"); gap(); nsent = 0;
    CHECK(bt_connect(&b, &A, t) == 0 && was("CP00\0", 5)); gap();
    rx("CKKKCPOK"); CHECK(was("CL06\1\2\3C\5\6", 10) && b.state == BT_CONNECTING);
    rx("CKKKCL09\1\2\3C\5\6Ear"); CHECK(b.state == BT_CONNECTING);
    rx("CKKKCH09\1\2\3C\5\6Ear"); CHECK(b.state == BT_CONNECTING && !b.bad);
    rx("CHOK"); CHECK(b.state == BT_CONNECTED); rx("CKKKCYOK"); CHECK(b.state == BT_CONNECTED && !b.bad);
    /* told whether music runs, then polled until it confirms that; then started again */
    calm(1700); bt_playing(&b, 1); run(100); CHECK(was("CY0\x14\0", 5));
    for (int i = 0; i < 5; i++) { rx("CKKK"); run(200); CHECK(!nsent); run(100); CHECK(was("CQ00\0", 5) && b.pushes == i + 1); }
    { int n0 = tells; rx("CKKKCYOK"); CHECK(b.sure && b.lag == 5);
      bt_playing(&b, 0); bt_playing(&b, 1); run(1000); CHECK(tells == n0);         /* back in time */
      bt_playing(&b, 0); for (int i = 0; i < 80 && b.state == BT_CONNECTED; i++) { run(100); if (nsent) { nsent = 0; rx("CKKK"); } }
      CHECK(b.state == BT_RESET && tells == n0 + 1 && b.want); run(100); rx("CV13"); rx("CKKK"); rx("CLOK"); CHECK(b.state == BT_CONNECTED); calm(1500); CHECK(b.sure);
      bt_playing(&b, 1); calm(1500); CHECK(b.sure && b.said); }
    /* one that never confirms: told once, and left at that */
    { struct bt keep = b; int n0 = tells; b.confirms = 0; bt_playing(&b, 0);
      for (int i = 0; i < 90; i++) { run(100); if (nsent) { nsent = 0; rx("CKKK"); } }
      CHECK(tells == n0 + 1 && b.state == BT_CONNECTED && b.sure); b = keep; b.now = t; }
    /* a key pressed again and again: at most one change a second, the last wish wins */
    ygap = ~0u; for (int i = 0; i < 100; i++) { if (i < 50 && i % 3 == 0) bt_playing(&b, !b.playing); calm(100); }
    CHECK(ygap >= 1000 && b.sure && b.said == b.playing);
    /* its keys as the AP30's module says them; "CPOK" is a key unless a search was just stopped */
    { int k0 = keys; uint32_t b0 = b.bad;
      bt_playing(&b, 1); calm(4000); CHECK(b.sure && b.said);
      follow = 1;
      /* each word is a key that has turned the stream over. Without a CC00 in between "CCOK" means that it stopped */
      rx("CCOK"); CHECK(keys == k0 + 1 && lastkey == BT_K_PAUSE && !b.playing && !b.stream); calm(4000); CHECK(b.sure && !b.said && !b.stream);
      int n0 = tells;
      rx("CPOK"); CHECK(keys == k0 + 2 && lastkey == BT_K_PLAY && b.playing && b.stream); calm(1500); CHECK(tells == n0 + 1 && b.sure && b.said && b.stream);
      /* paused here with the stream open, then the key: it closes the stream, but means play; after the CC00 for that the
         words have changed places */
      bt_playing(&b, 0); calm(5000); CHECK(b.sure && !b.said && b.stream);
      rx("CCOK"); CHECK(keys == k0 + 3 && lastkey == BT_K_PLAY && b.playing && !b.stream); calm(3000); CHECK(b.sure && b.said && b.stream && b.odd);
      rx("CPOK"); CHECK(keys == k0 + 4 && lastkey == BT_K_PAUSE && !b.stream); calm(3000);
      rx("CCOK"); CHECK(keys == k0 + 5 && lastkey == BT_K_PLAY && b.stream); calm(3000); CHECK(b.sure && b.said && b.stream);
      /* CC00 answered late: polls until it is, and never a second one */
      calm(3000); rx("CPOK"); CHECK(keys == k0 + 6 && !b.playing && !b.stream); calm(4000); bt_playing(&b, 1); nsent = 0; run(100); CHECK(was("CC00\0", 5));
      for (int i = 0; i < 12; i++) { run(100); if (nsent) { CHECK(was("CQ00\0", 5)); rx("CQO06\1\2\3C\5\6"); } }
      CHECK(!b.stream && b.pushes == 4); rx("CKKK"); CHECK(b.stream); calm(3000); CHECK(b.sure && b.said);
      k0 = keys; follow = 0;
      rx("CAOK"); CHECK(lastkey == BT_K_PREV); rx("CBOKCUOK"); CHECK(lastkey == BT_K_NEXT && keys == k0 + 2 && b.bad == b0); }
    start(t0, 0); bt_scan(&b, t); gap(); bt_rx(&b, (const uint8_t *)"CQO09\1\2\3C\5\6Ear", 14, t);
    CHECK(b.state == BT_CONNECTED && !keys); rx("CPOK"); CHECK(!keys); calm(4000); rx("CPOK"); CHECK(keys == 1);
    /* the search's end is not said: the connect goes out all the same, once */
    start(t0, 0); bt_scan(&b, t); rx("CKKK"); gap(); bt_connect(&b, &A, t); nsent = 0; run(200); CHECK(!nsent);
    run(200); CHECK(was("CL06\1\2\3C\5\6", 10)); run(1000); CHECK(!nsent);
    /* given up before it went out: never sent */
    start(t0, 0); bt_scan(&b, t); rx("CKKK"); gap(); bt_connect(&b, &A, t); bt_disconnect(&b, t); nsent = 0; rx("CPOK"); run(300);
    CHECK(was("CT00\0", 5)); run(1000); CHECK(nsent == 5 && sent[1] == 'Q');
    start(t0, 0); bt_scan(&b, t); bt_rx(&b, (const uint8_t *)"CQO09\1\2\3C\5\6Ear", 14, t);
    keys = 0; calm(4000);
    { uint32_t b1 = b.bad; rx("CQSOK"); rx("CQIOK"); CHECK(b.bad == b1 && b.state == BT_IDLE); link(); t += 4000; }
    /* not understood: counted, and what follows is */
    uint32_t bad0 = b.bad;
    rx("??CS99zzCP"); CHECK(b.bad == bad0 + 1 && keys == 1);          /* (one run of them) */
}

static uint32_t rs = 1;
static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }
static void anything(uint32_t n)
{
    static const char *const w[] = { "CV1", "CSEN", "CSER", "CLER", "CLOK", "CHOK", "CHER", "CTOK", "CQI", "CQS", "CQL", "CKKK", "CH", "CL",
                                     "CP", "CC", "CA", "CB", "CS", "CQO", "CS09\1\2\3C\5\6Ear", "CQO07\1\1\1\1\1\1x", "C" };
    start(0xFFFFF000u, 0);
    while (n--) {
        uint32_t len = 0;
        uint8_t *p = malloc(BT_BURST);                         /* (its end is watched by ASan) */
        uint8_t q[BT_BURST + 32];
        for (uint32_t k = rnd(4) + 1; k--;) {
            if (rnd(3)) { const char *s = w[rnd(sizeof w / sizeof *w)]; memcpy(q + len, s, strlen(s)); len += (uint32_t)strlen(s); }
            else for (uint32_t j = rnd(12); j--;) q[len++] = (uint8_t)(rnd(2) ? rnd(256) : (uint32_t)"C0369SQOL"[rnd(9)]);
        }
        free(p); p = malloc(len + !len); memcpy(p, q, len);
        bt_rx(&b, p, len, t);
        free(p);
        switch (rnd(12)) {
        case 0: bt_on(&b, rnd(2) ? &A : 0, t); break;
        case 1: if (!rnd(20)) bt_off(&b); break;
        case 2: bt_scan(&b, t); break;
        case 3: bt_connect(&b, b.nfound ? &b.found[rnd(b.nfound)] : &B, t); break;
        case 4: bt_disconnect(&b, t); break;
        case 5: bt_scan_stop(&b, t); break;
        case 6: bt_playing(&b, (int)rnd(2)); break;
        default: run(100 * rnd(40)); break;
        }
        int up = b.state != BT_OFF && b.state != BT_RESET;
        CHECK(pw == up && b.nfound <= BT_FOUND_MAX && !b.dev.name[BT_NAME - 1] && b.state <= BT_LEAVING);
        for (unsigned i = 0; i < b.nfound; i++) {
            CHECK(!b.found[i].name[BT_NAME - 1]);
            for (unsigned j = 0; j < i; j++) CHECK(memcmp(b.found[i].addr, b.found[j].addr, 6) != 0);
        }
        if (bad) return;
    }
}

static void known(void)
{
    struct bt_known k = { 0 }, m;
    uint8_t *o = malloc(BT_KNOWN_BYTES);
    struct bt_dev d = A, x = A;
    CHECK(bt_known_save(&k, o) == 2 && bt_known_load(&m, o, 2) == 0 && m.n == 0);
    CHECK(bt_known_put(&k, &A) == 1 && bt_known_put(&k, &A) == 0 && k.n == 1);
    memset(x.name, 0, sizeof x.name);
    CHECK(bt_known_put(&k, &x) == 0 && !strcmp(k.d[0].name, "Ear"));               /* without a name: the old one stays */
    CHECK(bt_known_put(&k, &B) == 1 && bt_known_put(&k, &x) == 1 && k.n == 2 && !strcmp(k.d[0].name, "Ear"));
    for (int i = 0; i < 6; i++) {                                                  /* full, with the longest names */
        d.addr[0] = (uint8_t)(20 + i); memset(d.name, 'a' + i, BT_NAME - 1); d.name[BT_NAME - 1] = 0;
        CHECK(bt_known_put(&k, &d) == 1);
    }
    CHECK(k.n == BT_KNOWN_MAX && k.d[0].addr[0] == 25 && k.d[5].addr[0] == 20);    /* A and B, the oldest, went */
    uint32_t n = bt_known_save(&k, o);
    CHECK(n == BT_KNOWN_BYTES && bt_known_load(&m, o, n) == 0 && !memcmp(&m, &k, sizeof k));
    CHECK(bt_known_drop(&k, A.addr) == -1 && bt_known_drop(&k, k.d[2].addr) == 0 && k.n == 5 && k.d[2].addr[0] == 22);
    CHECK(bt_known_drop(&k, k.d[4].addr) == 0 && k.n == 4 && k.d[3].addr[0] == 21);
    /* damaged: cut anywhere, one byte too many, any byte changed: never a crash, never a half list */
    n = bt_known_save(&k, o);
    for (uint32_t c = 0; c < n; c++) {
        uint8_t *p = malloc(c + !c); memcpy(p, o, c);
        CHECK(bt_known_load(&m, p, c) == -1 && m.n == 0);
        free(p);
    }
    {
        uint8_t q[BT_KNOWN_BYTES + 1] = { 0 }; memcpy(q, o, n);
        CHECK(bt_known_load(&m, q, n + 1u) == -1 && m.n == 0);                     /* a byte behind the last device */
        for (unsigned len = BT_NAME - 1u; len < BT_NAME + 12u; len++) {            /* a name too long, all of it there */
            uint8_t z[2 + 7 + 64]; memset(z, 'n', sizeof z);
            z[0] = 1; z[1] = 1; z[8] = (uint8_t)len;
            CHECK(bt_known_load(&m, z, 9u + len) == (len == BT_NAME - 1u ? 0 : -1));
        }
        memcpy(q, "\1\2\1\2\3\4\5\6\0\1\2\3\4\5\6\0", 16);                /* one device twice */
        CHECK(bt_known_load(&m, q, 16) == -1 && m.n == 0);
    }
    for (int i = 0; i < 20000; i++) {
        uint8_t *p = malloc(n); memcpy(p, o, n);
        for (uint32_t j = rnd(3) + 1; j--;) p[rnd(n)] = (uint8_t)rnd(256);
        int r = bt_known_load(&m, p, n);
        CHECK(m.n <= BT_KNOWN_MAX && (r == 0 || m.n == 0));
        if (!r) { uint8_t q[BT_KNOWN_BYTES]; (void)bt_known_save(&m, q); for (int j = 0; j < m.n; j++) CHECK(!m.d[j].name[BT_NAME - 1]); }
        free(p);
    }
    free(o);
}

int main(int argc, char **argv)
{
    talk(1000);
    talk(0xFFFFF000u);                                         /* over the clock's end */
    late(1000, 0);
    late(0xFFFFF000u, 0);
    late(1000, 1);
    follow = msis = 0;
    m_on = 0;
    known();
    anything(argc > 1 ? (uint32_t)atoi(argv[1]) : 200000u);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
