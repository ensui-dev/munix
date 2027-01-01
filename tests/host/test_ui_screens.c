/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ui/core components and the player's ui/screens on the host (tools/tests/test_ui_screens_host.py): every screen in every theme,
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
    "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ", { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };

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
    case 5: ui_scr_now(u, &now_c, 0); ui_volume_overlay(u, now_c.volume | UI_VOL_LIMIT(81)); break;   /* L-9 */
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
    {   /* the theme's number (S-3, M-043): there with every title in every text setting, always in the same place, and
           no text touches it. Every smooth base (a theme file's base is one), both fonts, both text sizes, titles of one
           and two lines, without a space, empty and not Latin, each line there or not and as long as it gets, and the
           sizes a theme pack's numbers have */
        static const char *const ti[] = { "Rain", "Morning Light", "Morning Light Again", "The Long Way Home Tonight",
            "A Very Long Title That Never Ends On Any Small Screen", "Unbreakablewordthatislong", "",
            "\xe5\xa4\x9c\xe6\x98\x8e\xe3\x81\x91\xe3\x81\xae\xe6\xad\x8c \xe3\x81\x9d\xe3\x81\xae\xe4\xba\x8c" };
        static const char *const al[] = { "", "Sky", "Harbour Songs", "The Complete Studio Recordings, Volume Two" };
        static const uint16_t yt[][3] = { { 0, 0, 0 }, { 2021, 0, 0 }, { 0, 3, 12 }, { 2021, 1, 12 }, { 2021, 188, 256 } };
        static const uint8_t size[][2] = { { 28, 34 }, { 34, 34 }, { 35, 34 }, { 43, 22 }, { 67, 34 } };
        static struct ui_thm_file tf;
        struct ui_thm thm = { &tf, { 0 } };
        struct ui_canvas ca;
        struct ui u;
        int cases = 0, cut = 0, none = 0;
        ui_canvas_rows(&ca, a, W, H, W);
        for (int th = 0; th < UI_THEMES; th++)
            for (unsigned c = 0; c < 4u * 5u * 8u * 4u * 5u * 2u; c++) {
                unsigned k = c, set = k % 4u, sz = (k /= 4u) % 5u, t = (k /= 5u) % 8u, b = (k /= 8u) % 4u, y = (k /= 4u) % 5u;
                if (ui_themes[th].retro) break;
                struct ui_now n = now_c;
                n.title = ti[t]; n.album = al[b]; n.year = yt[y][0]; n.track = yt[y][1]; n.tracks = yt[y][2];
                n.artist = k / 5u ? "The Orchestra of the Old Town Hall" : "The Lanterns";
                ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
                u.ty = set < 2 ? &ui_themes[th].type[set] : &ui_themes[th].type_large[set - 2u];
                tf.mark[UI_THM_QUIET].w = size[sz][0];
                tf.mark[UI_THM_QUIET].h = size[sz][1];
                u.thm = &thm;
                int l, r, top = ui_m.status_h + ui_m.l;
                ui_content(&u, top, top + ui_m.cover_a, &l, &r);
                int x = l + ui_m.cover_a + ui_m.xl;
                struct ui_now_text nt;
                struct ui_box q;
                ui_scr_now_a(&u, &n, x, r, top, &nt);
                CHECK(ui_quiet_box(&u, r, top + ui_m.cover_a, &q) && nt.quiet && !memcmp(&q, &nt.q, sizeof q));
                cases++;
                none += !nt.quiet;
                CHECK((nt.y[UI_NT_ALBUM] >= 0) <= (al[b][0] != 0) && nt.y[UI_NT_TITLE] >= 0 && nt.y[UI_NT_ARTIST] >= 0);
                for (int i = 0; i < UI_NT_LINES; i++) {
                    const char *s = i == UI_NT_TITLE ? (nt.y[UI_NT_TITLE2] >= 0 ? nt.t1 : n.title) : i == UI_NT_TITLE2 ? nt.t2
                                  : i == UI_NT_ARTIST ? n.artist : i == UI_NT_ALBUM ? n.album : nt.yt;
                    const struct ui_font *f = i <= UI_NT_TITLE2 ? u.ty->heading : i == UI_NT_YEAR ? u.ty->caption : u.ty->body;
                    char out[96];
                    if (nt.y[i] < 0) continue;
                    (void)ui_scr_fit_line(&u, x, nt.r[i], s, f, 0, out);
                    int e = x + ui_text_width(f, out), under = nt.y[i] + TH(f) + ui_m.xs > q.y0;
                    CHECK(e <= r && (!under || e + ui_m.l <= q.x0) && nt.y[i] + TH(f) <= top + ui_m.cover_a);
                    CHECK(i > UI_NT_ARTIST || size[sz][0] > 43 || nt.r[i] == r);   /* the title and the artist are never cut */
                    CHECK(i != UI_NT_YEAR || size[sz][0] > 43 || !strcmp(out, s));   /* nor a figure of the year line */
                    cut += under && strcmp(out, s) != 0;
                }
                u.thm = 0;                       /* a theme without a number: every line has the whole column */
                ui_scr_now_a(&u, &n, x, r, top, &nt);
                for (int i = 0; i < UI_NT_LINES; i++) CHECK(!nt.quiet && nt.r[i] == r);
            }
        printf("number: %d cases, %d without it, %d lines cut beside it\n", cases, none, cut);
    }
    for (int th = 0; th < UI_THEMES; th++)       /* the status bar's longest names, whole beside 100 % and -38.5 dB: the
                                                    same pixels as a bar told that nothing is loaded, and no ellipsis */
        for (int k = 0; k < 2; k++) {
            static const char *const names[] = { "Settings", "EQ bands", "Folders", "A card's longer name" };
            for (unsigned i = 0; i < 4; i++) {
                struct ui_canvas ca, cb;
                struct ui u, v;
                ui_canvas_rows(&ca, a, W, H, W);
                ui_canvas_rows(&cb, b, W, H, W);
                ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
                ui_init(&v, &cb, &ui_themes[th], 0, inset, 62);
                u.bar = v.bar = &ui_themes[th].type[k];
                u.batt_pct = v.batt_pct = 1;
                char nm[24];
                snprintf(nm, sizeof nm, "%s", names[i]);
                for (char *q = nm; ui_themes[th].retro && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                int l, r, w = ui_text_width(u.bar->caption, nm);
                int sl, sr;
                ui_content(&u, ui_m.s, ui_m.status_h - ui_m.s, &l, &r);
                ui_span(&u, ui_m.s, ui_m.status_h - ui_m.s, &sl, &sr);
                if (l < sl + ui_m.s) l = sl + ui_m.s;
                if (r > sr - ui_m.s) r = sr - ui_m.s;
                unsigned vol = UI_VOL_ON | 41u | UI_VOL_DB(77);
                int px = r - ui_m.icon - 8 - ui_m.s - ui_text_width(u.bar->caption, "100%") - ui_m.m -
                         ui_text_width(u.bar->caption, "-38.5") - ui_m.s - ui_m.icon;
                CHECK(i == 3 || w <= px - ui_m.s - l);   /* (the last is cut, without the icon) */
                ui_status_bar(&u, names[i], 1, 100, vol);
                ui_status_bar(&v, names[i], -1, 100, vol);
                int icon = w <= px - 2 * ui_m.l - ui_m.icon - l;   /* room for the icon too: it stays */
                CHECK((memcmp(a, b, sizeof a[0] * W * (unsigned)ui_m.status_h) != 0) == icon);
            }
        }
    for (int th = 0; th < UI_THEMES; th++)       /* L-7: the letter overlay is on the panel's visible part, clear of the
                                                    scrollbar, changes nothing outside its box, and every letter fits;
                                                    a yielding value never costs the label a pixel and stays or goes the
                                                    same whether its row is selected or not */
        for (int k = 0; k < 4; k++) {
            struct ui_canvas ca, cb;
            struct ui u, v;
            ui_canvas_rows(&ca, a, W, H, W);
            ui_canvas_rows(&cb, b, W, H, W);
            ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
            ui_init(&v, &cb, &ui_themes[th], 0, inset, 62);
            u.ty = v.ty = k < 2 ? &ui_themes[th].type[k] : &ui_themes[th].type_large[k - 2];
            struct ui_box p = ui_letter_overlay_box(&u);
            int l, r;
            ui_span(&u, p.y0, p.y1, &l, &r);
            CHECK(p.x0 >= l && p.x1 < r - ui_m.scrollbar_w && p.y0 >= ui_m.status_h && p.y1 < H - ui_m.now_h);
            for (unsigned ch = 'A' - 1u; ch <= 'Z'; ch++) {
                char t[2] = { (char)(ch < 'A' ? '#' : ch), 0 };
                CHECK(ui_text_width(u.ty->hero, t) <= p.x1 - p.x0 + 1 - 2 * ui_m.s);
                memset(a, 0x5A, sizeof a);
                ui_letter_overlay(&u, (unsigned char)t[0]);
                int out = 0, ink = 0;
                for (int y = 0; y < H; y++)
                    for (int x = 0; x < W; x++) {
                        int in = x >= p.x0 && x <= p.x1 && y >= p.y0 && y <= p.y1;
                        out += !in && a[y * W + x] != 0x5A5Au;
                        ink += in && a[y * W + x] == u.t->text;
                    }
                CHECK(!out && ink > 8);
            }
            {                                    /* its lines only in a font file that can't be read (F-7): the heading's
                                                    linked size, not a replacement box */
                static struct ui_glyph gl[224];
                struct ui_font hero = *u.ty->hero;
                struct ui_type ty = *u.ty;
                memcpy(gl, hero.glyph, ('Z' - 0x20 + 1u) * sizeof gl[0]);
                for (unsigned ch = 'A'; ch <= 'Z'; ch++) gl[ch - 0x20u].off = UI_GLYPH_STORED;
                hero.glyph = gl;
                ty.hero = &hero;
                ty.heading = ty.title;
                u.ty = &ty;
                int all = 0;
                for (unsigned ch = 'A'; ch <= 'Z'; ch++) {
                    char t[2] = { (char)ch, 0 };
                    int got = 0, want = 0;
                    memset(a, 0x5A, sizeof a);
                    memset(b, 0x5A, sizeof b);
                    ui_letter_overlay(&u, ch);
                    (void)ui_text(&cb, 100, 100, t, ty.title, u.t->text);
                    for (int y = 0; y < H; y++)      /* (the panel's frame may have the text's colour) */
                        for (int x = 0; x < W; x++) {
                            got += x > p.x0 + 5 && x < p.x1 - 5 && y > p.y0 + 5 && y < p.y1 - 5 && a[y * W + x] == u.t->text;
                            want += b[y * W + x] == u.t->text;
                        }
                    CHECK(got == want);
                    all += want;
                }
                CHECK(all > 100);                /* (a smooth L has no pixel of the full colour) */
                u.ty = v.ty;
            }
            static const char *const labels[] = { "Dusk", "Morning Light", "Morning Light on the Far Side of the Bay" };
            for (int i = 0; i < 3; i++)
                for (int sel = -1; sel <= 0; sel++) {
                    struct ui_item with = { UI_ICON_NOTE, UI_ITEM_ON | UI_ITEM_YIELD, labels[i], "Kestrel & Vane", { 0, 0 } };
                    struct ui_item none = with;
                    none.value = 0;
                    ui_scr_list(&u, "Songs", &with, 1, sel, 0, 1, 1, &now_c);
                    ui_scr_list(&v, "Songs", &none, 1, sel, 0, 1, 1, &now_c);
                    int first = W;               /* the leftmost column the value changes */
                    for (int y = 0; y < H; y++)
                        for (int x = 0; x < W; x++)
                            if (a[y * W + x] != b[y * W + x] && x < first) first = x;
                    static int shown[2];
                    shown[sel + 1] = first < W;
                    if (sel == 0) CHECK(shown[0] == shown[1]);
                    CHECK(i != 0 || first < W);
                    CHECK(i != 2 || first == W); /* the label alone fills the row: no scrap beside it */
                }
        }
    for (int th = 0; th < UI_THEMES; th++)       /* the plug-in countdown fits its panel in every text set */
        for (int k = 0; k < 4; k++) {
            struct ui_canvas ca;
            struct ui u;
            ui_canvas_rows(&ca, a, W, H, W);
            ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
            u.ty = k < 2 ? &ui_themes[th].type[k] : &ui_themes[th].type_large[k - 2];
            struct ui_box p = ui_volume_overlay_box(&u, UI_VOL_RESUME(5, 6));
            int in = p.x1 - p.x0 + 1 - 2 * ui_m.l, retro = ui_themes[th].retro;
            CHECK(ui_text_width(u.ty->title, retro ? "RESUMING PLAYBACK IN 5 s" : "Resuming playback in 5 s") <= in);
            CHECK(ui_text_width(u.ty->caption, retro ? "USB MUTES SOUND BRIEFLY" : "USB mutes sound briefly") <= in);
            CHECK(ui_text_width(u.bar->caption, retro ? "FUNCTIONSTAY PAUSED" : "FunctionStay paused") + 3 * ui_m.s <= in);
            CHECK(p.y0 > ui_m.status_h && p.y1 < H - ui_m.now_h);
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
    for (int th = 0; th < UI_THEMES; th++) {     /* nothing loaded: Now playing's progress band is empty and keeps its
                                                    height; a length not known yet: the elapsed time alone */
        struct ui_canvas ca;
        struct ui u;
        ui_canvas_rows(&ca, a, W, H, W);
        ui_init(&u, &ca, &ui_themes[th], 0, inset, 62);
        ui_fill(&ca, 0, 0, W - 1, H - 1, u.t->bg);
        int y = ui_scr_now_progress_y(&u, 0), e = ui_progress(&u, y, 1, 83, 245), ink = 0;
        for (int i = 0; i < W * H; i++) ink += a[i] != u.t->bg;
        CHECK(ink > 0 && ui_progress(&u, y, -1, 0, 0) == e);
        ink = 0;
        for (int i = 0; i < W * H; i++) ink += a[i] != u.t->bg;
        CHECK(ink == 0);
        char el[16], rem[20], bar[32];
        ui_progress_times(&u, 0, 0, el, rem);
        CHECK(!strcmp(el, "0:00") && !rem[0]);
        ui_now_bar_time(&u, 0, 0, bar);
        CHECK(!strcmp(bar, "0:00"));
        ui_progress_times(&u, 245, 245, el, rem);     /* (the end of a track of a known length keeps it) */
        CHECK(!strcmp(el, "4:05") && strstr(rem, "0:00"));
    }
    char t[16];
    CHECK(strcmp(ui_fmt_time(t, 0), "0:00") == 0 && strcmp(ui_fmt_time(t, 245), "4:05") == 0 &&
          strcmp(ui_fmt_time(t, 3725), "1:02:05") == 0 && strcmp(ui_fmt_time(t, 36000), "10:00:00") == 0);
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
