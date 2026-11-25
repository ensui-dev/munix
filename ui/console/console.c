/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include <stdint.h>
#include "munix/panel.h"
#include "munix/console.h"

static void glyph(int x, int y, char ch, uint16_t fg, uint16_t bg, int s)
{
    unsigned c = (unsigned char)ch;
    const uint8_t *g = console_font5x7[(c >= 0x20u && c <= 0x7Eu ? c : '?') - 0x20u];
    int w = 6 * s, h = 8 * s;
    if (x < 0 || y < 0 || x + w > PANEL_W || y + h > PANEL_H)
        return;
    panel_window(x, y, x + w - 1, y + h - 1);
    for (int py = 0; py < h; py++) {
        int row = py / s;
        uint8_t bits = row < 7 ? g[row] : 0u;
        for (int px = 0; px < w; px++) {
            int col = px / s;
            panel_put(col < 5 && ((bits >> (4 - col)) & 1u) ? fg : bg);
        }
    }
}

int con_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    for (; *s; s++, x += 6 * scale)
        glyph(x, y, *s, fg, bg, scale);
    return x;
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
