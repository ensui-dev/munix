/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * App list: the smallest home screen. The apps in the folder .munix/apps on the card and the internal volume, with the reason for
 * those that can't run; A opens one, and this app ends. When that one has ended, the system starts this one again: it finds
 * its place in the list and says how the other ended. UP, DOWN: choose. RIGHT: read the list again (it is
 * also read again when a card comes or goes). LEFT, held: this app fails on purpose, to see that it comes back.
 */
#include "munix/app.h"
#include "munix/svc_apps.h"
#include "munix/svc_browser.h"

#define BG   APP_RGB(16, 20, 32)
#define FG   APP_RGB(230, 230, 230)
#define DIM  APP_RGB(130, 135, 150)
#define SEL  APP_RGB(60, 90, 160)
#define WARN APP_RGB(255, 170, 60)
#define ROWS 10
#define ROW_Y 54
#define ROW_H 14
#define X0 30

static struct app_item it[APPS_MAX];
static int n, at, top, w, h;             /* apps, the one chosen, the first one shown */
static uint32_t left_out, unread;
static const char *const whys[] = { "", "CAN'T BE READ", "NOT AN APP", "FILE IS CUT", "NOT FOR THIS SYSTEM",
                                    "NEEDS A NEWER MUNIX", "TOO BIG", "NOT ALLOWED" };

struct line { char s[44]; int n; };
static void put(struct line *l, const char *s) { while (*s && l->n < 43) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void num(struct line *l, uint32_t v)
{
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    put(l, b + i);
}
static void say(int y, const char *s, uint16_t fg)
{
    app_gfx_fill(X0, y, w - 2 * X0, 9, BG);
    app_gfx_text(X0, y, s, fg, BG, 1);
}

static void row(int i)
{
    int y = ROW_Y + (i - top) * ROW_H;
    uint16_t bg = i == at && i < n ? SEL : BG;
    app_gfx_fill(X0, y - 3, w - 2 * X0, ROW_H, bg);
    if (i >= n) return;
    struct line l = { { 0 }, 0 };
    put(&l, it[i].name);
    while (l.n < 18) put(&l, " ");
    if (it[i].why < sizeof whys / sizeof *whys && it[i].why) put(&l, whys[it[i].why]);
    else {
        num(&l, it[i].version >> 16); put(&l, "."); num(&l, it[i].version >> 8 & 255u); put(&l, "."); num(&l, it[i].version & 255u);
        if (it[i].vol) put(&l, "  INTERNAL");
    }
    app_gfx_text(X0 + 4, y, l.s, !it[i].why || bg == SEL ? FG : DIM, bg, 1);
}
static void draw(void)
{
    if (at < top) top = at;
    while (at >= top + ROWS) top++;
    for (int i = top; i < top + ROWS; i++) row(i);
}

static void list(const struct app_item *was)
{
    int32_t r = apps_list(it, APPS_MAX, &left_out, &unread);
    struct line l = { { 0 }, 0 };
    n = r < 0 ? 0 : (int)r;
    if (r < 0) { put(&l, "NO LIST: "); num(&l, (uint32_t)-r); }
    else if (!n && !unread) put(&l, "NO APPS ON THE CARD");
    else { num(&l, (uint32_t)n); put(&l, n == 1 ? " APP" : " APPS"); }
    if (left_out) { put(&l, ", LEFT OUT "); num(&l, left_out); }
    if (unread) put(&l, unread & 1u ? ", CARD CAN'T BE READ" : ", INTERNAL CAN'T BE READ");
    say(38, l.s, unread || r < 0 ? WARN : DIM);
    if (was)
        for (int i = 0; i < n; i++)
            if (it[i].vol == was->vol && it[i].cluster == was->cluster) at = i;      /* that very file: names repeat */
    if (at >= n) at = n ? n - 1 : 0;
    draw();
}

static uint32_t volumes(void)
{
    sys_msg m;
    return brs_call(BRS_VOLS, 0, 0, 0, 0, &m) == APP_OK ? m.w[2] << 4 | (m.w[1] & 15u) : 0u;
}

int app_main(const struct app_start *st)
{
    (void)st;
    if (app_gfx_info(&w, &h) != APP_OK) return 2;
    app_gfx_fill(0, 0, w, h, BG);
    app_gfx_text(X0, 16, "APPS", FG, BG, 2);
    app_gfx_text(X0, h - 26, "A OPEN  RIGHT READ AGAIN  FN HOME", DIM, BG, 1);

    static struct app_item last;
    int32_t code = 0, end = apps_last(&last, &code);
    struct line l = { { 0 }, 0 };
    if (end > APPS_END_NONE) {
        put(&l, last.name);
        put(&l, end == APPS_END_LEFT ? " ENDED, CODE " : end == APPS_END_CLOSED ? " CLOSED" :
                end == APPS_END_CRASHED ? " CRASHED" : " DIDN'T START");
        if (end == APPS_END_LEFT) { if (code < 0) put(&l, "-"); num(&l, (uint32_t)(code < 0 ? -code : code)); }
    }
    say(h - 40, l.s, end >= APPS_END_CRASHED ? WARN : FG);
    uint32_t vols = volumes();
    list(end > APPS_END_NONE ? &last : 0);
    for (;;) {
        (void)app_input_wait(500);
        uint32_t v = volumes();
        if (v != vols) { vols = v; list(0); }
        struct app_event e;
        while (app_input_get(&e) == 1) {
            int step = e.type == APP_IN_PRESS || e.type == APP_IN_REPEAT;
            if (e.key == APP_KEY_LEFT && e.type == APP_IN_LONG) *(volatile uint32_t *)0x40000000u = 1;   /* not ours */
            if (step && n && e.key == APP_KEY_UP) { at = at ? at - 1 : n - 1; draw(); }
            if (step && n && e.key == APP_KEY_DOWN) { at = at + 1 < n ? at + 1 : 0; draw(); }
            if (e.type != APP_IN_PRESS) continue;
            if (e.key == APP_KEY_RIGHT) list(0);
            if (e.key == APP_KEY_A && n) {
                if (it[at].why) { say(h - 40, whys[it[at].why & 7u], WARN); continue; }
                int32_t r = apps_open(&it[at]);
                if (r == APP_OK) return 0;
                say(h - 40, r == SYS_ESTATE ? "THE CARD HAS CHANGED" : "CAN'T BE OPENED", WARN);
                list(0);
            }
        }
    }
}
