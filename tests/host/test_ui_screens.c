/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ui/core components and ui/screens on the host (tools/tests/test_ui_screens_host.py): every screen in every theme,
 * drawn on a row-major and on a column-major (right to left) canvas with the AP30's panel shape (radius 60, margin 2);
 * both must give the same screen. With an output folder as argv[1], each screen is written as a PPM for review.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "munix/ui.h"
#include "munix/ui_screens.h"
#include "munix/ui_themefile.h"
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
static uint16_t a[W * H], b[W * H];
static uint8_t inset[62];
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const struct ui_now now = {
    "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
    "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ", { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 40u, 0, 0,
};
#define TH(f) ((f)->ascent + (f)->descent)

/* a synthetic cover: a gradient with a ring, through ui_cover_row as the JPEG decoder would feed it */
static int fake_cover(void *ctx, struct ui *u, int x, int y, int s)
{
    (void)ctx;
    struct ui_cover cv;
    int w = s - 8;                               /* narrower than the box: letterboxed */
    ui_cover_start(u, &cv, x, y, s, w, s);
    uint16_t row[200];
    for (int j = 0; j < s; j++) {
        for (int i = 0; i < w; i++) {
            int r = 5 + 26 * i / w, g = 18 + 40 * j / s, b = 31 - 20 * (i + j) / (2 * s);
            int dx = i - w / 2, dy = j - s / 2, d2 = dx * dx + dy * dy, rr = s / 4;
            if (d2 > (rr - 2) * (rr - 2) && d2 < rr * rr) { r = 31; g = 58; b = 25; }
            row[i] = (uint16_t)(r << 11 | g << 5 | b);
        }
        ui_cover_row(&cv, (uint32_t)j, row, (uint32_t)w);
    }
    return 0;
}

static struct ui_now now_c;

static const struct ui_item folder[] = {
    { UI_ICON_FOLDER, 1, "Field Recordings", 0, { 0, 0 } }, { UI_ICON_FOLDER, 1, "Live 2019", 0, { 0, 0 } },
    { UI_ICON_NOTE, 1, "01 Morning Light", "4:05", { 0, 0 } }, { UI_ICON_NOTE, 1, "02 Harbour at Dusk", "6:12", { 0, 0 } },
    { UI_ICON_NOTE, 1, "03 Paper Boats", "3:48", { 0, 0 } }, { UI_ICON_NOTE, 1, "04 Long Weekend", "5:31", { 0, 0 } },
    { UI_ICON_NOTE, 1, "05 The Quiet Field", "7:02", { 0, 0 } }, { UI_ICON_NOTE, 1, "06 Salt and Glass", "4:44", { 0, 0 } },
    { UI_ICON_NOTE, 1, "07 Night Ferry", "5:09", { 0, 0 } },
};
static const struct ui_item settings[] = {
    { UI_ICON_NONE, 1, "Theme", "Dark", { 0, 0 } }, { UI_ICON_NONE, 1, "Wheel", "Volume only", { 0, 0 } },
    { UI_ICON_NONE, 1, "Screen off", "30 s", { 0, 0 } }, { UI_ICON_NONE, 1, "Backlight", "60 %", { 0, 0 } },
    { UI_ICON_NONE, 1, "Row size", "Normal", { 0, 0 } }, { UI_ICON_NONE, 1, "EQ", "Off", { 0, 0 } },
    { UI_ICON_NONE, 1, "Keys", "Default", { 0, 0 } }, { UI_ICON_NONE, 1, "About", 0, { 0, 0 } },
};

static void draw(struct ui *u, int scr)
{
    switch (scr) {
    case 0: ui_scr_menu(u, 0, &now); break;
    case 1: ui_scr_list(u, "Ambient", folder, 9, 2, 0, 14, 1, &now); break;
    case 2: ui_scr_now(u, &now_c, 0); break;
    case 3: ui_scr_now(u, &now_c, 1); break;
    case 5: ui_scr_now(u, &now_c, 0); ui_volume_overlay(u, now_c.volume | UI_VOL_RANGE(60)); break;   /* L-9 */
    case 6: {                                    /* the player failed (L-12) */
        struct ui_now f = now_c;
        f.playing = -1;
        f.title = "Can't play";
        f.problem = "No storage could be read";
        f.fix = "Restart the player. If it stays, check its storage on a computer";
        ui_scr_now(u, &f, 0);
        break;
    }
    default: ui_scr_list(u, "Settings", settings, 8, 0, 0, 8, 1, &now); break;
    }
}

static void ppm(const char *dir, const char *name, int scr, int font, const uint16_t *px)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s_%d%s.ppm", dir, name, scr + 1, font ? "_pixel" : "");
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint16_t c = px[y * W + x];
            int d = y < H - 1 - y ? y : H - 1 - y;      /* the hidden corners as the review sheet's grey */
            if (d < 62 && (x < inset[d] || x > W - 1 - inset[d])) c = 0x5AEC;
            unsigned char rgb[3] = { (unsigned char)((c >> 11) * 255 / 31), (unsigned char)(((c >> 5) & 63) * 255 / 63),
                                     (unsigned char)((c & 31) * 255 / 31) };
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

int main(int argc, char **argv)
{
    for (int y = 0; y < 62; y++) {              /* the AP30's corner rule: (62 - x)^2 + (62 - y)^2 <= 62^2 */
        int x = 0;
        while ((62 - x) * (62 - x) + (62 - y) * (62 - y) > 62 * 62) x++;
        inset[y] = (uint8_t)x;
    }
    now_c = now;
    now_c.cover = fake_cover;
    for (int th = 0; th < UI_THEMES; th++)
        for (int font = 0; font < 2; font++) {
            if (ui_themes[th].retro && font)
                continue;
            for (int scr = 0; scr < 7; scr++) {
                struct ui_canvas ca, cb;
                struct ui ua, ub;
                ui_canvas_rows(&ca, a, W, H, W);
                ui_canvas_columns_rtl(&cb, b, W, H);
                ui_init(&ua, &ca, &ui_themes[th], font, inset, 62);
                ui_init(&ub, &cb, &ui_themes[th], font, inset, 62);
                memset(a, 0x55, sizeof a);
                memset(b, 0x55, sizeof b);
                draw(&ua, scr);
                draw(&ub, scr);
                int same = 1;
                for (int y = 0; y < H && same; y++)
                    for (int x = 0; x < W; x++)
                        if (a[y * W + x] != b[(W - 1 - x) * H + y]) { same = 0; break; }
                CHECK(same);
                /* the whole screen is drawn: no pixel keeps the canvas's initial value */
                int untouched = 0;
                for (int k = 0; k < W * H; k++) untouched += a[k] == 0x5555;
                CHECK(untouched == 0);
                /* a dithered cover holds only palette colours: the coloured retro theme's Now playing (cover left) */
                const struct ui_theme *tt = &ui_themes[th];
                if (scr == 2 && tt->dither == 1) {
                    int l, r, bad = 0;
                    ui_content(&ua, ui_m.status_h + ui_m.l, ui_m.status_h + ui_m.l + ui_m.cover_a, &l, &r);
                    int x0 = l + ui_m.xs + 4, y0 = ui_m.status_h + ui_m.l;  /* inside the letterbox */
                    for (int y = y0; y < y0 + ui_m.cover_a; y++)
                        for (int x = x0; x < x0 + ui_m.cover_a - 8; x++) {
                            uint16_t v = a[y * W + x];
                            int ok = 0;
                            for (int k = 0; k < 512; k++) if (tt->lut[k] == v) { ok = 1; break; }
                            bad += !ok;
                        }
                    CHECK(bad == 0);
                }
                /* a modern cover leaves its rounded corners to the frame: the corner pixel is the box's background */
                if (scr == 2 && !tt->retro) {
                    int l, r;
                    ui_content(&ua, ui_m.status_h + ui_m.l, ui_m.status_h + ui_m.l + ui_m.cover_a, &l, &r);
                    CHECK(a[(ui_m.status_h + ui_m.l) * W + l] == tt->bg);
                }
                if (argc > 1)
                    ppm(argv[1], ui_themes[th].name, scr, font, a);
            }
        }
    for (int th = 0; th < UI_THEMES; th++) {    /* F-5: the bars keep their height and their text in Large */
        static uint16_t nb[W * H];
        struct ui_canvas ca;
        struct ui u;
        ui_canvas_rows(&ca, a, W, H, W);
        ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
        ui_scr_list(&u, "Ambient", folder, 9, 2, 0, 14, 1, &now);
        memcpy(nb, a, sizeof a);
        u.ty = &ui_themes[th].type_large[u.ty == &ui_themes[th].type[1]];
        ui_scr_list(&u, "Ambient", folder, 9, 2, 0, 14, 2, &now);
        int same = 1;
        for (int y = 0; y < H; y++) {
            if (y >= ui_m.status_h && y < H - ui_m.now_h) continue;
            for (int x = 0; x < W && same; x++) same = a[y * W + x] == nb[y * W + x];
        }
        CHECK(same);
    }
    {   /* Now playing, cover left: the title is cut last (F-5). In Large it takes two lines and the year line gives
           way; in Normal one line holds it and every line shows. Measured only (the Large fonts' metrics) */
        struct ui_canvas ca;
        struct ui u;
        char t1[96], t2[96];
        int al, yr, l, r, top = ui_m.status_h + ui_m.l;
        ui_canvas_rows(&ca, a, W, H, W);
        ui_init(&u, &ca, &ui_themes[0], 0, inset, 62);
        ui_content(&u, top, top + ui_m.cover_a, &l, &r);
        int x = l + ui_m.cover_a + ui_m.xl, bottom = top + ui_m.cover_a - 10;
        CHECK(ui_scr_now_a_plan(&u, x, r, top - 2, bottom, "Morning Light", t1, t2, &al, &yr) == 1 && al && yr);
        u.ty = &ui_themes[0].type_large[0];
        CHECK(ui_scr_now_a_plan(&u, x, r, top - 2, bottom, "Morning Light", t1, t2, &al, &yr) == 2 && al && !yr &&
              strcmp(t1, "Morning") == 0 && strcmp(t2, "Light") == 0);
    }
    {   /* the theme's number (S-3) keeps its place with a title of two lines: the year line under it is short and ends
           beside the number, never on it; a line as wide as the column still takes the room */
        static struct ui_thm_file tf;
        struct ui_thm thm = { &tf, { 0 } };
        struct ui_canvas ca;
        struct ui u;
        struct ui_box one, two;
        char yt[32];
        int l, r, top = ui_m.status_h + ui_m.l, foot = top + ui_m.cover_a;
        tf.mark[UI_THM_QUIET].w = 36;            /* as large as the pack's */
        tf.mark[UI_THM_QUIET].h = 34;
        ui_canvas_rows(&ca, a, W, H, W);
        for (int th = 0; th < UI_THEMES; th++) {
            if (ui_themes[th].retro) continue;   /* (a theme file's base is a smooth one) */
            ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
            u.thm = &thm;
            ui_content(&u, top, top + ui_m.cover_a, &l, &r);
            int x = l + ui_m.cover_a + ui_m.xl, xn = x + 10 + ui_m.l;
            struct ui_now n = now_c;
            n.year = 2021; n.track = 188; n.tracks = 256;     /* the longest year line */
            ui_scr_now_yt(&n, yt);
            int xs = x + ui_text_width(u.ty->caption, yt);
            int wide = top - 2 + TH(u.ty->heading) + ui_m.m + 2 * (TH(u.ty->body) + ui_m.s);
            CHECK(ui_quiet_box(&u, xn, r, wide, wide + TH(u.ty->caption), xs, foot, &one));
            wide += TH(u.ty->heading);
            CHECK(ui_quiet_box(&u, xn, r, wide, wide + TH(u.ty->caption), xs, foot, &two));
            CHECK(!memcmp(&one, &two, sizeof one) && two.y0 >= wide + ui_m.s && two.x0 >= xs + ui_m.l);
            CHECK(!ui_quiet_box(&u, xn, r, wide, wide + TH(u.ty->caption), r, foot, &two));
        }
    }
    for (int th = 0; th < UI_THEMES; th++)       /* cover on top: the progress line's cleared band (its handle is taller
                                                    than the line) starts below the artist's descenders (M-025), and
                                                    the info line ends on the panel, in every text set */
        for (int k = 0; k < 4; k++) {
            struct ui_canvas ca;
            struct ui u;
            ui_canvas_rows(&ca, a, W, H, W);
            ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
            u.ty = k < 2 ? &ui_themes[th].type[k] : &ui_themes[th].type_large[k - 2];
            int text = ui_m.status_h + ui_m.l - ui_m.s + ui_m.cover_b + ui_m.l + TH(u.ty->heading) + ui_m.s +
                       TH(u.ty->body);
            struct ui_pgeom g;
            ui_progress_geom(&u, ui_scr_now_progress_y(&u, 1), &g);
            CHECK(g.y - ui_m.handle / 2 >= text);
            int end = g.ty + 2 * TH(u.ty->caption) + ui_m.m;
            CHECK(end <= H);
        }
    char t[16];
    CHECK(strcmp(ui_fmt_time(t, 0), "0:00") == 0 && strcmp(ui_fmt_time(t, 245), "4:05") == 0 &&
          strcmp(ui_fmt_time(t, 3725), "1:02:05") == 0 && strcmp(ui_fmt_time(t, 36000), "10:00:00") == 0);
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
