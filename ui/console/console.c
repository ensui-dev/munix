/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include <stdint.h>
#include "munix/panel.h"
#include "munix/console.h"

static const uint8_t *font(char ch)
{
    unsigned c = (unsigned char)ch;
    return console_font5x7[(c >= 0x20u && c <= 0x7Eu ? c : '?') - 0x20u];
}

/* One panel window for the whole string, filled row by row across the glyphs: the window costs two FIFO drains
 * (a command / pixel mode switch each way), so one per string instead of one per character (design review D4:
 * per-character windows were most of a test page's drawing time). Characters that do not fit whole are left out,
 * as before. */
int con_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int sc)
{
    int w = 6 * sc, h = 8 * sc, n = 0;
    while (s[n])
        n++;
    int first = 0, last;
    while (first < n && x + first * w < 0)
        first++;
    last = first;
    while (last < n && x + (last + 1) * w <= PANEL_W)
        last++;
    if (y < 0 || y + h > PANEL_H || last <= first)
        return x + n * w;
    panel_window(x + first * w, y, x + last * w - 1, y + h - 1);
    for (int row = 0; row < 8; row++)            /* glyph rows, each repeated sc times; no per-pixel division */
        for (int sy = 0; sy < sc; sy++)
            for (int k = first; k < last; k++) {
                uint32_t bits = row < 7 ? font(s[k])[row] : 0u;
                for (int col = 0; col < 6; col++) {
                    uint16_t v = col < 5 && ((bits >> (4 - col)) & 1u) ? fg : bg;
                    for (int sx = 0; sx < sc; sx++)
                        panel_put(v);
                }
            }
    return x + n * w;
}

static char *fmt(char *buf, uint32_t v, unsigned base, int width)
{
    char tmp[12];
    int n = 0;
    do {
        unsigned d = v % base;
        tmp[n++] = (char)(d < 10u ? '0' + d : 'A' + d - 10u);
        v /= base;
    } while (v && n < 11);
    while (n < width && n < 11)
        tmp[n++] = '0';
    for (int i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
    return buf;
}

char *con_dec(char *buf, uint32_t v, int width) { return fmt(buf, v, 10u, width); }
char *con_hex(char *buf, uint32_t v, int width) { return fmt(buf, v, 16u, width); }
