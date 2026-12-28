/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The order of names: munix/collate.h. */
#include "munix/collate.h"

/* U+00C0 to U+017F as base letters; a capital: that letter doubled or joined (below); '*': a sign */
static const char base[] =
    "aaaaaaAceeeeiiiidnooooo*ouuuuytSaaaaaaAceeeeiiiidnooooo*ouuuuyty"                     /* 00C0-00FF */
    "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiIIjjkkklllllll"                     /* 0100-013F */
    "lllnnnnnnnnnooooooOOrrrrrrsssssssstttttt" "uuuuuuuuuuuu" "wwyyyzzzzzzs";              /* 0140-017F */

/* where a character sorts: its class (0 signs, 1 Latin, 2 kana, 3 the rest) in bits 24 up, its place there below */
#define CLASS(c, v) ((uint32_t)(c) << 24 | (uint32_t)(v))

struct walk { const uint8_t *p; uint32_t more; };   /* more: the second letter of a joined one (ae, oe, ij, ss) */

/* one character of p (well-formed or not: a stray byte counts as itself) */
static uint32_t next_cp(const uint8_t **pp)
{
    const uint8_t *p = *pp;
    uint32_t c = p[0], k = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : c < 0xF8 ? 3 : 0;
    uint32_t v = k == 1 ? c & 0x1F : k == 2 ? c & 0x0F : k == 3 ? c & 0x07 : c;
    for (uint32_t i = 1; i <= k; i++) {
        if ((p[i] & 0xC0) != 0x80) { *pp = p + 1; return c; }
        v = v << 6 | (p[i] & 0x3Fu);
    }
    *pp = p + 1 + k;
    return v;
}

/* the next character's place; 0 at the end (below every character) */
static uint32_t weight(struct walk *w)
{
    if (w->more) { uint32_t m = w->more; w->more = 0; return m; }
    if (!*w->p) return 0;
    uint32_t c = next_cp(&w->p);
    if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;        /* full-width letters and signs */
    if (c >= 0xC0 && c < 0x180) {
        char b = base[c - 0xC0];
        if (b == 'A' || b == 'O' || b == 'I' || b == 'S')
            w->more = CLASS(1, b == 'S' ? 's' : b == 'I' ? 'j' : 'e');
        c = b == '*' ? c : (uint32_t)(b | 0x20);
    }
    if (c >= 'A' && c <= 'Z') c |= 0x20;
    if (c >= 'a' && c <= 'z') return CLASS(1, c);
    if (c < 0x100 || (c >= 0x2000 && c < 0x2C00) || (c >= 0x3000 && c < 0x3041)) return CLASS(0, c + 1u);
    if (c >= 0x30A1 && c < 0x3100) c -= 0x60;           /* katakana as hiragana */
    if (c >= 0x3041 && c < 0x30A1) return CLASS(2, c);
    return CLASS(3, c);
}

static struct walk start(const char *s)
{
    struct walk w = { (const uint8_t *)s, 0 };
    while (*w.p == ' ') w.p++;
    return w;
}

int col_cmp(const char *a, const char *b)
{
    struct walk x = start(a), y = start(b);
    for (;;) {
        uint32_t u = weight(&x), v = weight(&y);
        if (u != v) return u < v ? -1 : 1;
        if (!u) break;
    }
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    while (*p && *p == *q) { p++; q++; }
    return (int)*p - (int)*q;
}

static unsigned kana_row(uint32_t c)
{
    static const uint8_t rows[9] = { 0x4B, 0x55, 0x5F, 0x6A, 0x6F, 0x7E, 0x83, 0x89, 0x8E };   /* ka sa ta na ha ma ya ra wa */
    unsigned r = 27;
    for (unsigned i = 0; i < 9 && c >= 0x3000u + rows[i]; i++) r++;
    return r;
}

unsigned col_letter(const char *name)
{
    struct walk w = start(name);
    uint32_t u = weight(&w), c = u & 0xFFFFFFu;
    if (u >> 24 == 3) return 37;
    if (u >> 24 == 1) return c - 'a' + 1u;
    return u >> 24 ? kana_row(c) : 0;
}

unsigned col_key_letter(const uint8_t key[COL_KEY])      /* (col_key's first bytes, below) */
{
    uint32_t b = key[0];
    return b < 0x64u ? 0 : b < 0x80u ? b - 0x63u : b < 0xE0u ? kana_row(b - 0x80u + 0x3041u) : 37u;
}

void col_key(const char *name, uint8_t key[COL_KEY]) { col_key_from(name, 0, key, COL_KEY); }

void col_key_from(const char *name, uint32_t from, uint8_t *key, uint32_t len)
{
    struct walk w = start(name);
    uint32_t n = 0;                              /* (counts from the name's first byte) */
    len += from;
    for (uint32_t u; n < len && (u = weight(&w)) != 0;) {
        uint32_t c = u & 0xFFFFFFu, k = 1;
        uint8_t b[3];
        /* one byte for what is common; the first bytes keep the classes' order */
        if (u >> 24 == 0) {
            c--;
            if (c >= 0x20 && c < 0x80) b[0] = (uint8_t)(c - 0x1Eu);                                /* 02-61 */
            else if (c < 0x100) { b[0] = c < 0x20 ? 0x01 : 0x62; b[1] = (uint8_t)c; k = 2; }
            else { b[0] = 0x63; b[1] = (uint8_t)(c >> 8); b[2] = (uint8_t)c; k = 3; }
        } else if (u >> 24 == 1) b[0] = (uint8_t)(0x64u + c - 'a');                                /* 64-7D */
        else if (u >> 24 == 2) b[0] = (uint8_t)(0x80u + c - 0x3041u);                              /* 80-DF */
        else { b[0] = (uint8_t)(0xE0u + (c >> 16)); b[1] = (uint8_t)(c >> 8); b[2] = (uint8_t)c; k = 3; }
        for (uint32_t i = 0; i < k && n < len; i++, n++) if (n >= from) key[n - from] = b[i];
    }
    for (n = n < from ? from : n; n < len; n++) key[n - from] = 0;
}
