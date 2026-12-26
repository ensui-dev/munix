/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Theme files on the host (UI backlog S-1), against tools/themefile.py's output (tools/tests/test_ui_themefile_host.py):
 *   t theme FILE COLUMNS          the theme from the file equals the generated theme "parts" in every field
 *   t draw FILE COLUMNS           every mark drawn from the file's bytes, as rows of hex pixels
 *   t fuzz FILE COLUMNS           every byte changed, every length cut, and 50,000 random edits with the CRCs made
 *                                 right again: refused, or drawn without reading outside the file (ASan) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/crc32.h"
#include "munix/ui_themefile.h"
#include "munix/ui_theme_gen.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint16_t px[296 * 240];
static unsigned rnd_s = 1;
static unsigned rnd(void) { rnd_s = rnd_s * 1103515245u + 12345u; return rnd_s >> 8; }

static void draw_all(const struct ui_thm *t, int from, int to)
{
    struct ui_canvas c;
    if (t->f->columns) ui_canvas_columns_rtl(&c, px, 296, 240);
    else ui_canvas_rows(&c, px, 296, 240, 296);
    for (int m = from; m < to; m++)
        if (ui_thm_has(t, m)) ui_glyph_bg(&c, 10, 10, &t->marks, (unsigned)m, 0xFFFF, 0);
}

static void recrc(uint8_t *b, uint32_t n)        /* (only when the lengths still allow it) */
{
    struct ui_thm_file *f = (struct ui_thm_file *)b;
    if (f->app_len < sizeof *f || f->app_len > n || f->len > n || f->len < f->app_len) return;
    f->crc_app = munix_crc32(munix_crc32(0, b, 48), b + 56, f->app_len - 56);
    f->crc_screens = munix_crc32(0, b + f->app_len, f->len - f->app_len);
}

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    FILE *fh = fopen(argv[2], "rb");
    CHECK(fh);
    static uint8_t in[UI_THM_MAX + 1];
    uint32_t n = (uint32_t)fread(in, 1, sizeof in, fh);
    fclose(fh);
    int columns = atoi(argv[3]);
    uint8_t *b = malloc(n);                      /* the exact size, so ASan sees one byte past it */
    memcpy(b, in, n);
    struct ui_thm t;
    CHECK(ui_thm_open(&t, b, n, columns, munix_crc32) == 0);
    CHECK(ui_thm_screens(&t, n, munix_crc32) == 0);
    CHECK(ui_thm_open(&t, b, n, !columns, munix_crc32) == -1);       /* another board's order */
    CHECK(ui_thm_open(&t, b, n, columns, munix_crc32) == 0);

    if (!strcmp(argv[1], "theme")) {
        struct ui_theme a, w = ui_themes[UI_THEME_PARTS];
        CHECK(ui_thm_theme(&t, ui_themes, UI_THEMES, &a) == 0);
        CHECK(!strcmp(a.name, "dark"));          /* the base's */
        a.name = w.name = 0;
#define SAME(f) CHECK(!memcmp(&a.f, &w.f, sizeof a.f))
        SAME(retro); SAME(now_elapsed); SAME(font_style); SAME(bg); SAME(surface); SAME(window); SAME(select);
        SAME(text); SAME(text_dim); SAME(accent); SAME(on_accent); SAME(divider); SAME(border_out); SAME(border_in);
        SAME(shadow); SAME(cursor); SAME(icon_col); SAME(seg); SAME(word); SAME(eq); SAME(nseg); SAME(nword);
        SAME(bars_on); SAME(sel_on); SAME(band_cut); SAME(seg_progress); SAME(nb2_on); SAME(on_surface);
        SAME(on_select); SAME(nowbar2); SAME(on_nowbar); SAME(panel); SAME(dither); SAME(p4); SAME(lut); SAME(type);
        SAME(type_large);
        SAME(icons); SAME(icons_big);
        CHECK(ui_thm_theme(&t, ui_themes, 0, &a) == -1);             /* no such base */
        strcpy((char *)b + 24, "retro");         /* a base that is not a smooth theme */
        CHECK(ui_thm_theme(&t, ui_themes, UI_THEMES, &a) == -1);
    } else if (!strcmp(argv[1], "draw")) {
        /* the app part alone, in a buffer that ends with it: what the running UI holds */
        uint32_t al = t.f->app_len;
        uint8_t *p = malloc(al);
        struct ui_thm ta;
        memcpy(p, b, al);
        CHECK(ui_thm_open(&ta, p, al, columns, munix_crc32) == 0);
        CHECK(al == n || ui_thm_screens(&ta, al, munix_crc32) == -1);
        for (int m = 0; m < UI_THM_MARKS; m++) {
            memset(px, 0, sizeof px);
            if (m < UI_THM_APP_MARKS) draw_all(&ta, m, m + 1);
            else draw_all(&t, m, m + 1);
            for (int y = 0; y < 60; y++, putchar('\n'))
                for (int x = 0; x < 140; x++)
                    printf("%04x", columns ? px[(295 - x) * 240 + y] : px[y * 296 + x]);
        }
        free(p);
    } else {
        unsigned refused = 0, drawn = 0;
        for (uint32_t i = 0; i < n; i++) {       /* any one byte: a CRC or a check refuses it */
            b[i] ^= 0x41;
            CHECK(ui_thm_open(&t, b, n, columns, munix_crc32) || ui_thm_screens(&t, n, munix_crc32));
            b[i] ^= 0x41;
        }
        for (uint32_t k = 0; k < n; k++) {       /* cut short */
            uint8_t *p = malloc(k ? k : 1);
            memcpy(p, b, k);
            CHECK(ui_thm_open(&t, p, k, columns, munix_crc32) || ui_thm_screens(&t, k, munix_crc32));
            free(p);
        }
        /* a line that leaves its mark's box is refused, although the draw loop would clip it */
        b[sizeof(struct ui_thm_file) + ((struct ui_thm_file *)b)->mark[UI_THM_LIST].off] = 200;
        recrc(b, n);
        CHECK(ui_thm_open(&t, b, n, columns, munix_crc32) == -1);
        for (unsigned r = 0; r < 50000u; r++) { /* edits whose CRCs are right: only the checks are left */
            memcpy(b, in, n);
            for (unsigned e = 1 + rnd() % 4; e; e--) {
                uint32_t at = rnd() % 3 ? 40 + rnd() % 104 : rnd() % n;
                b[at] = (uint8_t)(rnd() % 4 ? rnd() : 255);
            }
            recrc(b, n);
            if (ui_thm_open(&t, b, n, columns, munix_crc32)) { refused++; continue; }
            draw_all(&t, 0, UI_THM_APP_MARKS);
            if (ui_thm_screens(&t, n, munix_crc32)) { refused++; continue; }
            draw_all(&t, UI_THM_APP_MARKS, UI_THM_MARKS);
            drawn++;
        }
        CHECK(refused > 1000 && drawn > 1000);   /* both ways were taken */
    }
    free(b);
    fprintf(stderr, "ok %s\n", argv[1]);
    return 0;
}
