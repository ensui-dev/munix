/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Playlist files: see munix/m3u.h. */
#include "munix/m3u.h"
#include "munix/libid.h"

/* the next byte, or a negative number: -1 the end, -2 an error */
static int byte(struct m3u *m)
{
    if (m->pos == m->have) {
        uint32_t n = m->size - m->at;
        if (!n) return -1;
        if (n > sizeof m->buf) n = sizeof m->buf;
        if (m->rd(m->ctx, m->at, m->buf, n)) return -2;
        m->at += n;
        m->have = n;
        m->pos = 0;
    }
    return m->buf[m->pos++];
}

int m3u_next(struct m3u *m)
{
    int start = !m->at;
    if (start) m->have = m->pos = 0;
    for (;;) {
        uint32_t n = 0;
        int c;
        while ((c = byte(m)) >= 0 && c != '\n' && c != '\r') {
            if (n < M3U_LINE) m->line[n] = (char)(c ? c : 1);    /* (no name has either) */
            if (n <= M3U_LINE) n++;
            if (start && n == 2u && (uint8_t)m->line[0] + (uint8_t)m->line[1] == 0xFF + 0xFE && (uint8_t)m->line[0] >= 0xFE) {
                m->at = m->size;                                 /* UTF-16 */
                m->pos = m->have;
                return M3U_END;
            }
            if (start && n == 3u && (uint8_t)m->line[0] == 0xEF && (uint8_t)m->line[1] == 0xBB && (uint8_t)m->line[2] == 0xBF) n = 0;
        }
        if (c == -2) return M3U_EIO;
        start = 0;
        if (n >= M3U_LINE) { if (m->line[0] != '#') return M3U_LONG; n = 0; }
        while (n && (m->line[n - 1u] == ' ' || m->line[n - 1u] == '\t')) n--;
        m->line[n] = 0;
        if (n && m->line[0] != '#') return M3U_ENTRY;
        if (c == -1) return M3U_END;
    }
}

static int hex(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
/* the byte at *p, which moves on; 0 at the end */
static unsigned get(const char **p, int plain)
{
    const char *s = *p;
    if (!*s) return 0;
    if (!plain && *s == '%') {
        int h = hex(s[1]), l = h < 0 ? -1 : hex(s[2]);
        if (l >= 0 && (h | l)) { *p = s + 3; return (unsigned)(h << 4 | l); }
    }
    *p = s + 1;
    return (uint8_t)*s;
}
static int utf8(const char *p, int plain)
{
    unsigned c;
    while ((c = get(&p, plain)) != 0) {
        unsigned more = c < 0x80u ? 0 : c >= 0xC2u && c < 0xE0u ? 1u : (c & 0xF0u) == 0xE0u ? 2u : c >= 0xF0u && c < 0xF5u ? 3u : 9u;
        if (more == 9u) return 0;
        while (more--) if ((get(&p, plain) & 0xC0u) != 0x80u) return 0;
    }
    return 1;
}

/* a name's hash as pg_name_hash makes it, a byte at a time */
static uint32_t add(uint32_t h, unsigned c) { return (h ^ (c >= 'a' && c <= 'z' ? c - 32u : c)) * 16777619u; }
static uint32_t add_1252(uint32_t h, unsigned c)
{
    static const uint16_t high[32] = {
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };
    unsigned u = c >= 0x80u && c < 0xA0u ? high[c - 0x80u] : c;
    if (u < 0x80u) return add(h, u);
    if (u < 0x800u) return add(add(h, 0xC0u | u >> 6), 0x80u | (u & 63u));
    return add(add(add(h, 0xE0u | u >> 12), 0x80u | (u >> 6 & 63u)), 0x80u | (u & 63u));
}

/* behind the way to a card on Android, "/storage/1A2B-3C4D/Music/..." or "/mnt/media_rw/...": 0 = another path */
static const char *android(const char *p)
{
    static const char *const at[] = { "/storage/", "/mnt/media_rw/" };
    for (unsigned i = 0; i < sizeof at / sizeof *at; i++) {
        const char *a = p, *b = at[i];
        while (*b && *a == *b) { a++; b++; }
        if (*b) continue;
        for (unsigned k = 0; k < 9u; k++, a++) if (k == 4u ? *a != '-' : hex((uint8_t)*a) < 0) return 0;      /* (its serial number) */
        return *a == '/' ? a : 0;
    }
    return 0;
}

static int letter(int c) { c |= 32; return c >= 'a' && c <= 'z'; }

int m3u_song(struct m3u *m, int plain, struct m3u_song *s)
{
    const char *p = m->line, *q = p;
    uint32_t d = m->depth, folder = 0;
    while (letter(*q)) q++;
    if (q - p > 1 && q[0] == ':' && q[1] == '/' && q[2] == '/') {
        if (q - p != 4 || (p[0] | 32) != 'f' || (p[1] | 32) != 'i' || (p[2] | 32) != 'l' || (p[3] | 32) != 'e') return 0;
        for (p = q + 3; *p && *p != '/'; p++) { }                /* (a computer's name) */
        if ((q = android(p)) != 0) p = q;
        if (*p) p++;
        d = 0;
        plain = 0;
    } else if (!plain) {
        for (q = p; *q && (*q != '%' || hex(q[1]) < 0 || hex(q[2]) < 0); q++) { }
        if (!*q) return 0;
    }
    if (letter(p[0]) && p[1] == ':') { p += 2; d = 0; }
    if ((q = android(p)) != 0) p = q;
    if (*p == '/' || *p == '\\') d = 0;
    for (uint32_t i = 0; i <= d; i++) m->id[i] = m->base[i];
    int wide = !utf8(p, plain);
    for (;;) {
        uint32_t h = 2166136261u, n = 0, dots = 0;
        unsigned c;
        while ((c = get(&p, plain)) != 0 && c != '/' && c != '\\') {
            h = wide ? add_1252(h, c) : add(h, c);
            n++;
            dots += c == '.';
        }
        if (!h) h = 1u;
        int step = n && !(dots == n && n <= 2u);
        if (!c) {
            if (!step) return 0;
            *s = (struct m3u_song){ m->id[d], h, folder };
            return 1;
        }
        if (step) {
            if (d == M3U_DEPTH) return 0;
            m->id[d + 1u] = lib_folder_id(m->id[d], h);
            d++;
            folder = h;
        } else if (n == 2u) {
            if (d) d--;
            folder = 0;
        }
    }
}
