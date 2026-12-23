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
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
static uint16_t a[W * H], b[W * H];
static uint8_t inset[62];
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const struct ui_now now = {
    "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
    "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ \xc2\xb7 \xe2\x88\x92" "40 dB", { 5, 9, 3, 7 },
};
static const struct ui_item folder[] = {
    { UI_ICON_FOLDER, 1, "Field Recordings", 0 }, { UI_ICON_FOLDER, 1, "Live 2019", 0 },
    { UI_ICON_NOTE, 1, "01 Morning Light", "4:05" }, { UI_ICON_NOTE, 1, "02 Harbour at Dusk", "6:12" },
    { UI_ICON_NOTE, 1, "03 Paper Boats", "3:48" }, { UI_ICON_NOTE, 1, "04 Long Weekend", "5:31" },
    { UI_ICON_NOTE, 1, "05 The Quiet Field", "7:02" }, { UI_ICON_NOTE, 1, "06 Salt and Glass", "4:44" },
    { UI_ICON_NOTE, 1, "07 Night Ferry", "5:09" },
};
static const struct ui_item settings[] = {
    { UI_ICON_NONE, 1, "Theme", "Dark" }, { UI_ICON_NONE, 1, "Wheel", "Volume only" },
    { UI_ICON_NONE, 1, "Screen off", "30 s" }, { UI_ICON_NONE, 1, "Backlight", "60 %" },
    { UI_ICON_NONE, 1, "Row size", "Normal" }, { UI_ICON_NONE, 1, "EQ", "Off" },
    { UI_ICON_NONE, 1, "Keys", "Default" }, { UI_ICON_NONE, 1, "About", 0 },
};

static void draw(struct ui *u, int scr)
{
    switch (scr) {
    case 0: ui_scr_menu(u, 0, &now); break;
    case 1: ui_scr_list(u, "Ambient", folder, 9, 2, 0, 14, 1, &now); break;
    case 2: ui_scr_now(u, &now, 0); break;
    case 3: ui_scr_now(u, &now, 1); break;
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
    for (int th = 0; th < UI_THEMES; th++)
        for (int font = 0; font < 2; font++) {
            if (ui_themes[th].retro && font)
                continue;
            for (int scr = 0; scr < 5; scr++) {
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
                if (argc > 1)
                    ppm(argv[1], ui_themes[th].name, scr, font, a);
            }
        }
    char t[16];
    CHECK(strcmp(ui_fmt_time(t, 0), "0:00") == 0 && strcmp(ui_fmt_time(t, 245), "4:05") == 0 &&
          strcmp(ui_fmt_time(t, 3725), "1:02:05") == 0 && strcmp(ui_fmt_time(t, 36000), "10:00:00") == 0);
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
