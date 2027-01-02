/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The order of names: munix/collate.h. */
#include "munix/collate.h"

/* U+00C0 to U+017F as base letters; a capital: that letter doubled or joined (below); '*': a sign */
static const char base[] =
    "aaaaaaAceeeeiiiidnooooo*ouuuuytSaaaaaaAceeeeiiiidnooooo*ouuuuyty"                     /* 00C0-00FF */
    "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiIIjjkkklllllll"                     /* 0100-013F */
    "lllnnnnnnnnnooooooOOrrrrrrsssssssstttttt" "uuuuuuuuuuuu" "wwyyyzzzzzzs";              /* 0140-017F */

/* U+3041 to U+3096. Bits 3-4: 0 small, 1 plain, 2 voiced, 3 half-voiced (the plain one is the next, itself, the one before, two
   before; of 3094-3096 elsewhere); bits 0-2: the vowel it ends with, which a long mark behind it stands for: a i u e o, 5 none */
static const uint8_t kana[86] = {
     0,  8,  1,  9,  2, 10,  3, 11,  4, 12,  8, 16,  9, 17, 10, 18, 11, 19, 12, 20,  8, 16,  9, 17,
    10, 18, 11, 19, 12, 20,  8, 16,  9, 17,  2, 10, 18, 11, 19, 12, 20,  8,  9, 10, 11, 12,  8, 16,
    24,  9, 17, 25, 10, 18, 26, 11, 19, 27, 12, 20, 28,  8,  9, 10, 11, 12,  0,  8,  2, 10,  4, 12,
     8,  9, 10, 11, 12,  0,  8,  9, 11, 12, 13, 18,  0,  3 };
/* U+FF66 to U+FF9D, half-width katakana: U+3000 + this, as hiragana */
static const uint8_t half[56] = {
    0x92, 0x41, 0x43, 0x45, 0x47, 0x49, 0x83, 0x85, 0x87, 0x63, 0x9C, 0x42, 0x44, 0x46, 0x48, 0x4A, 0x4B, 0x4D, 0x4F, 0x51, 0x53,
    0x55, 0x57, 0x59, 0x5B, 0x5D, 0x5F, 0x61, 0x64, 0x66, 0x68, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x72, 0x75, 0x78, 0x7B, 0x7E,
    0x7F, 0x80, 0x81, 0x82, 0x84, 0x86, 0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x8D, 0x8F, 0x93 };
#define LONG_MARK 0x309Cu                   /* U+30FC, moved as katakana are */

/* where a character sorts: its class (0 signs, 1 Latin, 2 kana, 3 the rest) in bits 24 up, its place there below */
#define CLASS(c, v) ((uint32_t)(c) << 24 | (uint32_t)(v))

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

/* a kana without its marks; *m: as in the table, a long mark 0. before: the kana in front, or 0 */
static uint32_t plain(uint32_t c, uint32_t before, uint32_t *m)
{
    *m = 1;
    if (c == LONG_MARK) {
        uint32_t v = before - 0x3041 < sizeof kana ? kana[before - 0x3041] & 7u : 5u;
        *m = 0;
        return v < 5u ? 0x3042 + 2u * v : c;
    }
    if (c - 0x3041 >= sizeof kana) return c;
    *m = kana[c - 0x3041] >> 3;
    if (c >= 0x3094) return c == 0x3094 ? 0x3046 : c == 0x3095 ? 0x304B : 0x3051;
    return *m ? c + 1u - *m : c + 1u;
}

uint32_t col_next(struct col_walk *w)
{
    uint32_t before = w->kana, c;
    w->mark = w->kana = 0;
    if (w->more) { uint32_t m = w->more; w->more = 0; return m; }
    do {                                        /* (a kana's mark as a character of its own: with the kana) */
        if (!*w->p) return 0;
        c = next_cp(&w->p);
        if (c == 0x3099 || c == 0xFF9E) w->mark |= 2u << 2;
        else if (c == 0x309A || c == 0xFF9F) w->mark |= 3u << 2;
        else break;
    } while (1);
    if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;        /* full-width letters and signs */
    if (c >= 0xC0 && c < 0x180) {
        char b = base[c - 0xC0];
        if (b == 'A' || b == 'O' || b == 'I' || b == 'S')
            w->more = CLASS(1, b == 'S' ? 's' : b == 'I' ? 'j' : 'e');
        c = b == '*' ? c : (uint32_t)(b | 0x20);
    }
    if (c >= 'A' && c <= 'Z') c |= 0x20;
    if (c >= 'a' && c <= 'z') return CLASS(1, c);
    if (c == 0x3005) return CLASS(3, c);                /* the kanji in front once more */
    if (c < 0x100 || (c >= 0x2000 && c < 0x2C00) || (c >= 0x3000 && c < 0x3041)) return CLASS(0, c + 1u);
    if (c >= 0x30A1 && c < 0x3100) c -= 0x60;           /* katakana as hiragana */
    if (c >= 0xFF66 && c <= 0xFF9D) c = 0x3000u + half[c - 0xFF66];
    if (c >= 0x3041 && c < 0x30A1) {
        uint32_t m;
        c = plain(c, before, &m);
        w->mark |= m;
        w->kana = c;
        return CLASS(2, c);
    }
    return CLASS(3, c);
}

static struct col_walk start(const char *s)
{
    struct col_walk w = { (const uint8_t *)s, 0, 0, 0 };
    while (*w.p == ' ') w.p++;
    return w;
}

int col_cmp(const char *a, const char *b)
{
    struct col_walk x = start(a), y = start(b);
    int early = 0;                              /* the first difference in the kana's marks */
    for (;;) {
        uint32_t u = col_next(&x), v = col_next(&y);
        if (u != v) return u < v ? -1 : 1;
        if (!early) early = (int)x.mark - (int)y.mark;
        if (!u) break;
    }
    if (early) return early;
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    while (*p && *p == *q) { p++; q++; }
    return (int)*p - (int)*q;
}

static int kanji(uint32_t u)                     /* (a character from col_next) */
{
    uint32_t c = u & 0xFFFFFFu;
    return u >> 24 == 3 && (c == 0x3005 || (c >= 0x3400 && c < 0x4DC0) || (c >= 0x4E00 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) ||
                            (c >= 0x20000 && c < 0x40000));
}

int col_reading(const char *name, const char *sort)
{
    struct col_walk w = start(sort);
    uint32_t u = col_next(&w), first = 0, any = 0;
    if (u >> 24 != 2) return 0;
    for (w = start(name); (u = col_next(&w)) != 0; any |= (uint32_t)kanji(u)) {
        if (first || (u >> 24 == 0 && !(u > '0' && u <= '9' + 1))) continue;     /* (col_next's signs are one up) */
        first = 1;
        if (u >> 24 != 2 && !kanji(u)) return 0;
    }
    return any != 0;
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
    struct col_walk w = start(name);
    uint32_t u = col_next(&w), c = u & 0xFFFFFFu;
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
    struct col_walk w = start(name);
    uint32_t n = 0;                              /* (counts from the name's first byte) */
    len += from;
    for (uint32_t u; n < len && (u = col_next(&w)) != 0;) {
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
