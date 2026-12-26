/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The screens shown while no app runs (UI backlog S-9), on the host: every one in every built-in theme and in the
 * theme files named, on a row-major and a column-major canvas: both alike, every pixel written, everything inside the
 * panel's round corners, centred. OUT: a directory for PPM pictures, or -
 *   t OUT FILE.mthm... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/crc32.h"
#include "munix/ui_card.h"
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s (%s)\n", __LINE__, #x, what); exit(1); } } while (0)

static uint16_t a[W * H], b[W * H], cols[W * H];
static char what[64];
static int inset(int y)
{
    int d = y < H - 1 - y ? y : H - 1 - y, x = 0;
    if (d >= 62) return 0;
    while ((62 - x) * (62 - x) + (62 - d) * (62 - d) > 62 * 62) x++;
    return x;
}

static void one(const char *out, const char *name, const struct ui_theme *t, const struct ui_thm *thm,
                enum ui_card kind, int pct)
{
    struct ui_canvas ca, cb, cc;
    snprintf(what, sizeof what, "%s_%s%d", name, kind == UI_CARD_BOOT ? "boot" : kind == UI_CARD_OFF ? "off" : "charge", pct);
    memset(a, 0x11, sizeof a); memset(b, 0xEE, sizeof b);
    ui_canvas_rows(&ca, a, W, H, W);
    ui_canvas_rows(&cb, b, W, H, W);
    ui_canvas_columns_rtl(&cc, cols, W, H);
    ui_card(&ca, t, thm, kind, "MUNIX", pct);
    ui_card(&cb, t, thm, kind, "MUNIX", pct);
    ui_card(&cc, t, thm, kind, "MUNIX", pct);
    CHECK(!memcmp(a, b, sizeof a));              /* (what was there before does not show) */
    int x0 = W, x1 = -1, y0 = H, y1 = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            CHECK(a[y * W + x] == cols[(W - 1 - x) * H + y]);
            if (a[y * W + x] == a[0]) continue;
            CHECK(x >= inset(y) + 12 && x < W - inset(y) - 12);
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    if (kind == UI_CARD_CHARGE && pct < 0 && !(thm && ui_thm_has(thm, UI_THM_CHARGE_NUM))) {
        CHECK(x1 < 0);
    } else {
        CHECK(x1 >= 0 && abs(x0 + x1 - (W - 1)) <= 3);           /* centred, */
        if (pct >= 0 || kind != UI_CARD_CHARGE)
            CHECK(abs(y0 + y1 - (H - 1) + 8) <= 6);              /* and raised by 4 px */
    }
    if (out[0] == '-') return;
    char p[512];
    snprintf(p, sizeof p, "%s/%s.ppm", out, what);
    FILE *f = fopen(p, "wb");
    CHECK(f);
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t v = i % W < inset(i / W) || i % W >= W - inset(i / W) ? 0x5AEB : a[i];
        fputc((v >> 11) * 255 / 31, f);
        fputc((v >> 5 & 63) * 255 / 63, f);
        fputc((v & 31) * 255 / 31, f);
    }
    fclose(f);
}
static void all(const char *out, const char *name, const struct ui_theme *t, const struct ui_thm *thm)
{
    static uint16_t boot[W * H];
    static const int pcts[] = { -1, 0, 1, 9, 10, 62, 97, 98, 100, 250 };
    one(out, name, t, thm, UI_CARD_BOOT, 0);
    memcpy(boot, a, sizeof a);
    one(out, name, t, thm, UI_CARD_OFF, 0);
    CHECK(!memcmp(boot, a, sizeof a));           /* the same card when it goes */
    for (unsigned i = 0; i < sizeof pcts / sizeof *pcts; i++) one(pcts[i] == 62 ? out : "-", name, t, thm, UI_CARD_CHARGE, pcts[i]);
    /* the meter: lit blocks for the charge, 4 % each */
    static uint16_t full[W * H];
    ui_card(&(struct ui_canvas){ full, 1, W, W, H, 0, 0, W - 1, H - 1 }, t, thm, UI_CARD_CHARGE, "MUNIX", 100);
    int y = H - 1;
    while (full[y * W + W / 2 - 2] == full[0] && y) y--;
    uint16_t lit = full[y * W + W / 2 - 2];
    for (int pct = 0; pct <= 100; pct++) {
        struct ui_canvas c;
        ui_canvas_rows(&c, a, W, H, W);
        ui_card(&c, t, thm, UI_CARD_CHARGE, "MUNIX", pct);
        int n = 0;
        for (int x = 1; x < W; x++) n += a[y * W + x] == lit && a[y * W + x - 1] != lit;
        CHECK(n == (pct * 25 + 50) / 100);
    }
}
int main(int argc, char **argv)
{
    static uint32_t buf[UI_THM_MAX / 4];
    snprintf(what, sizeof what, "arguments");
    CHECK(argc >= 2);
    int n = 0;
    for (int i = 0; i < UI_THEMES; i++, n++) all(argv[1], ui_themes[i].name, &ui_themes[i], 0);
    for (int i = 2; i < argc; i++, n++) {
        struct ui_thm t;
        FILE *f = fopen(argv[i], "rb");
        CHECK(f);
        uint32_t len = (uint32_t)fread(buf, 1, sizeof buf, f);
        fclose(f);
        CHECK(!ui_thm_open(&t, buf, len, ui_tables_board.columns_rtl, munix_crc32) && !ui_thm_screens(&t, len, munix_crc32));
        all(argv[1], t.f->name, &ui_themes[ui_thm_base(&t, ui_themes, UI_THEMES)], &t);
    }
    fprintf(stderr, "ok %d themes\n", n);
    return 0;
}
