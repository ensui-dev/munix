/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Tag readers: munix/tags.h. */
#include "munix/tags.h"

struct src {
    tags_read_fn rd; void *ctx; uint32_t size, budget;
    struct tags_lib *lib;                       /* what only the library wants, or 0 */
    tags_genre_fn genre;                        /* with it */
    uint8_t *text;                              /* TAGS_WORK bytes: one text at a time */
    struct ogg { uint32_t serial, at, base, len, next; uint8_t on, last; } o;   /* on: offsets are a packet's (below) */
};
static int ogg_get(struct src *s, uint32_t off, void *dst, uint32_t n);

/* exactly n bytes at off, within the file and the budget; 0 = ok */
static int get(struct src *s, uint32_t off, void *dst, uint32_t n)
{
    if (s->o.on) return ogg_get(s, off, dst, n);
    if (off > s->size || n > s->size - off || n > s->budget)
        return -1;
    s->budget -= n;
    return s->rd(s->ctx, off, dst, n) == (int)n ? 0 : -1;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t syncsafe(const uint8_t *p) { return (uint32_t)(p[0] & 0x7F) << 21 | (uint32_t)(p[1] & 0x7F) << 14 | (uint32_t)(p[2] & 0x7F) << 7 | (p[3] & 0x7F); }
static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
/* the first n bytes of a equal those of b (the image links no memcmp) */
static int same(const void *a, const char *b, unsigned n)
{
    const uint8_t *p = (const uint8_t *)a;
    for (unsigned i = 0; i < n; i++) if (p[i] != (uint8_t)b[i]) return 0;
    return 1;
}

/* ---- text into a field: UTF-8, cut at a character boundary, NUL-terminated -------------------------------- */
struct out { char *d; uint32_t n, cap; uint8_t full, cut; };    /* cut: more than spaces was left out */
static void put_cp(struct out *o, uint32_t cp)
{
    uint8_t b[4];
    uint32_t k;
    if (cp == 0) return;
    if (cp < 0x80) { b[0] = (uint8_t)cp; k = 1; }
    else if (cp < 0x800) { b[0] = (uint8_t)(0xC0 | cp >> 6); b[1] = (uint8_t)(0x80 | (cp & 0x3F)); k = 2; }
    else if (cp < 0x10000) { b[0] = (uint8_t)(0xE0 | cp >> 12); b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (uint8_t)(0x80 | (cp & 0x3F)); k = 3; }
    else if (cp < 0x110000) { b[0] = (uint8_t)(0xF0 | cp >> 18); b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (uint8_t)(0x80 | (cp & 0x3F)); k = 4; }
    else return;
    if (o->full || o->n + k >= o->cap) {
        o->full = 1;
        if (cp != ' ') o->cut = 1;
        return;
    }
    for (uint32_t i = 0; i < k; i++) o->d[o->n++] = (char)b[i];
}

/* enc: 0 ISO-8859-1, 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8 (the ID3v2 text encodings); stops at the first NUL.
   dots: a cut text ends with U+2026, inside cap */
static void put_text(char *field, uint32_t cap, int dots, const uint8_t *p, uint32_t n, unsigned enc)
{
    struct out o = { field, 0, cap, 0, 0 };
    if (enc == 1 || enc == 2) {
        int be = enc == 2;
        uint32_t i = 0;
        if (enc == 1 && n >= 2) {
            if (p[0] == 0xFF && p[1] == 0xFE) { be = 0; i = 2; }
            else if (p[0] == 0xFE && p[1] == 0xFF) { be = 1; i = 2; }
        }
        for (; i + 1 < n && !o.cut; i += 2) {
            uint32_t u = be ? (uint32_t)p[i] << 8 | p[i + 1] : (uint32_t)p[i + 1] << 8 | p[i];
            if (!u) break;
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < n) {               /* a surrogate pair */
                uint32_t v = be ? (uint32_t)p[i + 2] << 8 | p[i + 3] : (uint32_t)p[i + 3] << 8 | p[i + 2];
                if (v >= 0xDC00 && v < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00); i += 2; }
                else u = 0xFFFD;
            } else if (u >= 0xD800 && u < 0xE000) {
                u = 0xFFFD;
            }
            put_cp(&o, u);
        }
    } else if (enc == 3) {                      /* UTF-8: whole, valid characters (RFC 3629); anything else is U+FFFD */
        uint32_t i = 0;
        while (i < n && p[i] && !o.cut) {
            uint32_t k = p[i] < 0x80 ? 1 : (p[i] & 0xE0) == 0xC0 ? 2 : (p[i] & 0xF0) == 0xE0 ? 3 : (p[i] & 0xF8) == 0xF0 ? 4 : 0;
            uint32_t ok = k && i + k <= n, cp = k == 1 ? p[i] : k == 2 ? p[i] & 0x1Fu : k == 3 ? p[i] & 0x0Fu : p[i] & 0x07u;
            for (uint32_t j = 1; ok && j < k; j++) {
                if ((p[i + j] & 0xC0) != 0x80) ok = 0;
                cp = cp << 6 | (p[i + j] & 0x3Fu);
            }
            static const uint32_t least[5] = { 0, 0, 0x80, 0x800, 0x10000 };   /* overlong forms are not characters */
            if (ok && (cp < least[k] || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))) ok = 0;
            put_cp(&o, ok ? cp : 0xFFFD);
            i += ok ? k : 1;
        }
    } else {                                    /* ISO-8859-1: each byte is its code point */
        for (uint32_t i = 0; i < n && p[i] && !o.cut; i++) put_cp(&o, p[i]);
    }
    dots = dots && o.cut;
    if (dots)
        while (o.n && o.n + 4u > cap) {
            do o.n--; while (o.n && ((uint8_t)field[o.n] & 0xC0) == 0x80);
        }
    while (o.n && field[o.n - 1] == ' ') o.n--;  /* trailing spaces (ID3v1 pads with them) */
    if (dots) { field[o.n++] = (char)0xE2; field[o.n++] = (char)0x80; field[o.n++] = (char)0xA6; }
    field[o.n] = 0;
}

enum { F_TITLE, F_ARTIST, F_ALBUM, F_ALBUM_ARTIST, F_GENRE, F_TRACK, F_YEAR, F_DISC,
       F_SORT, F_SORT_LAST = F_SORT + 3, F_NONE };       /* F_SORT + F_TITLE .. F_ALBUM_ARTIST */
static char *lib_field(struct tags_lib *l, unsigned f)
{
    return f == F_TITLE ? l->title : f == F_ARTIST ? l->artist : f == F_ALBUM ? l->album :
           f == F_ALBUM_ARTIST ? l->album_artist : l->genre;
}
static uint16_t number(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0, i = 0;
    while (i < n && p[i] == ' ') i++;
    for (; i < n && p[i] >= '0' && p[i] <= '9' && v < 10000u; i++) v = v * 10u + (p[i] - '0');
    return (uint16_t)v;
}

/* ---- ID3v2 ------------------------------------------------------------------------------------------- */
#define FRAME_MAX TAGS_WORK                         /* the text frames we keep are short; longer ones are cut */

static uint16_t number(const uint8_t *p, uint32_t n);
static void field(struct src *s, struct tags *t, unsigned f, const uint8_t *p, uint32_t n, unsigned enc)
{
    struct tags_lib *l = s->lib;
    if (f == F_NONE) return;
    if (f >= F_SORT) {
        if (l) put_text(l->sort[f - F_SORT], TAGS_SORT_TEXT, 0, p, n, enc);
        return;
    }
    if (f >= F_TRACK) {
        char tmp[16];
        put_text(tmp, sizeof tmp, 0, p, n, enc);
        uint16_t v = number((const uint8_t *)tmp, sizeof tmp);
        if (f == F_TRACK) t->track = v;
        else if (f == F_YEAR) t->year = v;
        else if (l) l->disc = v > 255u ? 0u : (uint8_t)v;
        return;
    }
    if (f <= F_ALBUM) put_text(f == F_TITLE ? t->title : f == F_ARTIST ? t->artist : t->album, TAGS_TEXT, 0, p, n, enc);
    if (l) put_text(lib_field(l, f), TAGS_LIB_TEXT, 1, p, n, enc);
}

/* the names a kind of tag gives the fields, in the order of F_*: "" = none */
#define which(id, names, n) which_(id, names "" , n + 0u * sizeof(char[sizeof(names) == F_NONE * (n) + 1u ? 1 : -1]))
static unsigned which_(const void *id, const char *names, unsigned n)
{
    for (unsigned f = 0; f < F_NONE; f++, names += n)
        if (same(id, names, n)) return f;
    return F_NONE;
}

static void id3_frame(struct src *s, struct tags *t, const char *id, uint8_t *d, uint32_t n)
{
    if (!n) return;
    unsigned enc = d[0] <= 3 ? d[0] : 0;
    const uint8_t *p = d + 1;
    uint32_t m = n - 1;
    unsigned f = id[3] ? which(id, "TIT2TPE1TALBTPE2TCONTRCKTDRCTPOSTSOTTSOPTSOATSO2", 4) :
                       which(id, "TT2TP1TALTP2TCOTRKTYETPATSTTSPTSATS2", 3);
    if (id[3] && same(id, "TYER", 4)) f = F_YEAR;
    field(s, t, f, p, m, enc);
    if (f == F_GENRE && s->lib) s->genre(s->lib->genre, -1);
}

/* a part no decoder reads: noted if it is large, inside the file and behind the one before. head: the bytes of its
   header, if no decoder needs them either (an ID3v2 frame's; a FLAC block's is read) */
static void skippable(struct src *s, struct tags *t, uint32_t off, uint32_t len, uint32_t head)
{
    if (len < TAGS_SKIP_MIN || off > s->size || len > s->size - off)
        return;
    struct tags_skip *l = t->nskip ? &t->skip[t->nskip - 1u] : 0;
    if (l && head && off - l->off == l->len + head) {   /* only its own frame header since the last one: one part */
        l->len += head + len;
        return;
    }
    if (t->nskip >= TAGS_SKIPS)
        return;
    if (t->nskip && off < t->skip[t->nskip - 1u].off + t->skip[t->nskip - 1u].len)
        return;
    t->skip[t->nskip].off = off;
    t->skip[t->nskip++].len = len;
}

/* a picture at [off, off + len) of a kind named by mime (or a v2.2 three-letter format): keep the front cover, else
   the first one */
static void picture(struct src *s, struct tags *t, uint32_t off, uint32_t len, const uint8_t *mime, uint32_t mn,
                    unsigned type)
{
    if (!len || off > s->size || len > s->size - off)
        return;
    if (t->pic_kind && (t->pic_type == 3 || type != 3))
        return;
    unsigned kind = TAGS_PIC_OTHER;
    if ((mn == 10 && same(mime, "image/jpeg", 10)) || (mn == 9 && same(mime, "image/jpg", 9)) ||
        (mn == 3 && same(mime, "JPG", 3)))
        kind = TAGS_PIC_JPEG;
    else if ((mn == 9 && same(mime, "image/png", 9)) || (mn == 3 && same(mime, "PNG", 3)))
        kind = TAGS_PIC_PNG;
    t->pic_kind = (uint8_t)kind;
    t->pic_type = (uint8_t)type;
    t->pic_off = off;
    t->pic_len = len;
}

/* APIC (v2.3 / 2.4) or PIC (v2.2) frame body at p, fl bytes: text encoding, MIME type (v2.2: 3-letter format),
   picture type, description, then the picture */
#define APIC_HEAD 256u
static void id3_picture(struct src *s, struct tags *t, unsigned ver, uint32_t p, uint32_t fl)
{
    uint8_t *h = s->text;
    _Static_assert(APIC_HEAD <= TAGS_WORK, "a picture's head");
    uint32_t n = fl < APIC_HEAD ? fl : APIC_HEAD;
    if (n < 4 || get(s, p, h, n))
        return;
    unsigned enc = h[0];
    uint32_t i, mn, mi = 1;
    if (ver == 2) {
        mn = 3;
        i = 4;
    } else {
        for (i = 1; i < n && h[i]; i++)
            ;
        if (i >= n) return;
        mn = i - 1;
        i++;
    }
    if (i >= n || enc > 3) return;
    unsigned type = h[i++];
    if (enc == 1 || enc == 2) {                 /* UTF-16 description: a two-byte terminator */
        while (i + 1 < n && (h[i] || h[i + 1])) i += 2;
        i += 2;
    } else {
        while (i < n && h[i]) i++;
        i++;
    }
    if (i > n || i >= fl) return;               /* description longer than the window: not worth more reads */
    picture(s, t, p + i, fl - i, h + mi, mn, type);
}

static uint32_t unsync(uint8_t *d, uint32_t n)      /* drop the 0x00 inserted after each 0xFF */
{
    uint32_t w = 0;
    for (uint32_t r = 0; r < n; r++) {
        d[w++] = d[r];
        if (d[r] == 0xFF && r + 1 < n && d[r + 1] == 0x00) r++;
    }
    return w;
}

/* where an ID3v2.4 frame would end: 2 = the tag ends there or a frame follows (a name that begins with a letter, a size
   that fits), 1 = padding, by its first byte (a zero inside the frame looks the same), 0 = neither */
static int frame_edge(struct src *s, uint32_t p, uint32_t end)
{
    uint8_t h[10];
    if (p >= end) return p == end ? 2 : 0;
    if (end - p < 10u) return 1;
    if (get(s, p, h, 10)) return 0;
    if (!h[0]) return 1;
    if (h[0] < 'A' || (syncsafe(h + 4) > end - p - 10u && be32(h + 4) > end - p - 10u)) return 0;
    for (unsigned i = 0; i < 4u; i++)
        if (!((h[i] >= 'A' && h[i] <= 'Z') || (h[i] >= '0' && h[i] <= '9'))) return 0;
    return 2;
}

/* The size of an ID3v2.4 frame whose data are at p. It is synchsafe, but old iTunes versions wrote a plain one, as in v2.3:
   the cover seemed too short. The plain one is the larger; it is taken if the tag goes on better there, or if both end in
   padding and the frame has data up to the plain one's end: there is none in padding */
static uint32_t v24_size(struct src *s, const uint8_t *n, uint32_t p, uint32_t end)
{
    uint8_t h[10];
    uint32_t fl = syncsafe(n), pl = be32(n);
    if (pl == fl || pl > end - p) return fl;
    int a = frame_edge(s, p + pl, end), b = ((n[0] | n[1] | n[2] | n[3]) & 0x80) || fl > end - p ? 0 : frame_edge(s, p + fl, end);
    if (a != 1 || b != 1) return a > b ? pl : fl;
    if (get(s, p + pl - 10u, h, 10)) return fl;
    for (unsigned i = 0; i < 10u; i++) if (h[i]) return pl;
    return fl;
}

/* an ID3v2 tag at off; returns the bytes it takes (header, body, footer) or 0 if none */
static uint32_t id3v2(struct src *s, uint32_t off, struct tags *t)
{
    uint8_t h[10];
    if (get(s, off, h, 10) || h[0] != 'I' || h[1] != 'D' || h[2] != '3' || h[3] < 2 || h[3] > 4 || h[3] == 0xFF ||
        (h[6] | h[7] | h[8] | h[9]) & 0x80)
        return 0;
    unsigned ver = h[3], flags = h[5];
    uint32_t len = syncsafe(h + 6), total = 10u + len + ((ver == 4 && (flags & 0x10)) ? 10u : 0u);
    uint32_t p = off + 10, end = off + 10 + len;
    if (end < off || end > s->size) end = s->size;
    if (ver >= 3 && (flags & 0x40)) {                  /* extended header: skip */
        uint8_t e[4];
        if (get(s, p, e, 4)) return total;
        uint32_t el = ver == 4 ? syncsafe(e) : be32(e) + 4u;
        if (el < 4 || el > end - p) return total;
        p += el;
    }
    int tag_unsync = (flags & 0x80) != 0;
    unsigned hn = ver == 2 ? 6 : 10;           /* frame header bytes */
    int text = !off || !t->title[0];           /* a second tag in a row: only if the first one had no title */
    t->found |= TAGS_ID3V2;
    for (unsigned frames = 0; frames < 128 && p + hn <= end; frames++) {
        uint8_t fh[10];
        if (get(s, p, fh, hn) || fh[0] == 0) break;             /* padding */
        uint32_t fl = ver == 2 ? (uint32_t)fh[3] << 16 | (uint32_t)fh[4] << 8 | fh[5] : ver == 4 ? 0 : be32(fh + 4);
        p += hn;
        if (ver == 4) fl = v24_size(s, fh + 4, p, end);
        if (fl > end - p) break;
        uint8_t fflags = ver == 2 ? 0 : fh[9];
        int compressed = ver == 3 ? (fflags & 0xC0) != 0 : ver == 4 ? (fflags & 0x0C) != 0 : 0;
        if (fh[0] == 'T' && fl && !compressed && text) {
            uint8_t *d = s->text;
            uint32_t n = fl < FRAME_MAX ? fl : FRAME_MAX;
            if (get(s, p, d, n)) break;
            if (tag_unsync || (ver == 4 && (fflags & 0x02))) n = unsync(d, n);
            uint32_t skip = 0;
            if (ver == 4 && (fflags & 0x01) && n >= 4) skip = 4;    /* data length indicator */
            char id[4] = { (char)fh[0], (char)fh[1], (char)fh[2], ver == 2 ? 0 : (char)fh[3] };
            id3_frame(s, t, id, d + skip, n - skip);
        }
        /* (the MP3 module looks through a tag for iTunes' gapless values: text or a comment, never another frame) */
        if (fh[0] != 'T' && !same(fh, "COM", 3)) skippable(s, t, p, fl, hn);
        int apic = ver == 2 ? same(fh, "PIC", 3) : same(fh, "APIC", 4);
        if (apic && !compressed && !tag_unsync && !(ver == 4 && (fflags & 0x02))) {
            uint32_t dli = ver == 4 && (fflags & 0x01) ? 4u : 0u;    /* data length indicator */
            if (fl > dli) id3_picture(s, t, ver, p + dli, fl - dli);
        }
        p += fl;                                /* everything else (comments, ...) skipped unread */
    }
    return total;
}

/* ---- ID3v1 --------------------------------------------------------------------------------------------- */
static void id3v1(struct src *s, struct tags *t)
{
    uint8_t *b = s->text;
    if (s->size < 128 || get(s, s->size - 128, b, 128) || b[0] != 'T' || b[1] != 'A' || b[2] != 'G')
        return;
    t->found |= TAGS_ID3V1;
    if (!t->title[0]) field(s, t, F_TITLE, b + 3, 30, 0);
    if (!t->artist[0]) field(s, t, F_ARTIST, b + 33, 30, 0);
    if (!t->album[0]) field(s, t, F_ALBUM, b + 63, 30, 0);
    if (!t->year) t->year = number(b + 93, 4);
    if (!t->track && b[125] == 0 && b[126]) t->track = b[126];  /* ID3v1.1 */
    if (s->lib && !s->lib->genre[0]) s->genre(s->lib->genre, b[127]);
}

/* ---- FLAC Vorbis comments ---------------------------------------------------------------------------------- */
static int key_is(const uint8_t *c, uint32_t n, const char *key)
{
    uint32_t k = 0;
    for (; key[k]; k++)
        if (k >= n || up(c[k]) != key[k]) return 0;
    return k < n && c[k] == '=';
}

static void vorbis(struct src *s, uint32_t p, uint32_t len, struct tags *t)
{
    uint32_t end = p + len;
    uint8_t b[4];
    if (end < p || get(s, p, b, 4)) return;
    uint32_t vl = le32(b);
    if (vl > len - 4) return;
    p += 4 + vl;
    if (p + 4 > end || get(s, p, b, 4)) return;
    uint32_t count = le32(b);
    p += 4;
    t->found |= TAGS_VORBIS;
    unsigned seen = 0;
    for (uint32_t i = 0; i < count && i < 256 && p + 4 <= end; i++) {
        if (get(s, p, b, 4)) return;
        uint32_t cl = le32(b);
        p += 4;
        if (cl > end - p) return;
        uint8_t *c = s->text;
        uint32_t n = cl < FRAME_MAX ? cl : FRAME_MAX;
        if (get(s, p, c, n)) return;
        p += cl;
        static const char *const keys[] = { "TITLE", "ARTIST", "ALBUM", "ALBUMARTIST", "GENRE", "TRACKNUMBER", "DATE",
                                            "DISCNUMBER", "TITLESORT", "ARTISTSORT", "ALBUMSORT", "ALBUMARTISTSORT", "ALBUM ARTIST" };
        for (unsigned k = 0; k <= F_NONE; k++) {
            if (!key_is(c, n, keys[k])) continue;
            uint32_t kl = 0;
            while (keys[k][kl]) kl++;
            unsigned f = k == F_NONE ? F_ALBUM_ARTIST : k;
            /* a field given several times (two artists): the first one, as with ID3v2 */
            if (seen & 1u << f) break;
            seen |= 1u << f;
            field(s, t, f, c + kl + 1, n - kl - 1, 3);
        }
    }
}

static void flac(struct src *s, uint32_t off, struct tags *t)
{
    uint32_t p = off + 4;
    for (unsigned blocks = 0; blocks < 64; blocks++) {
        uint8_t h[4];
        if (get(s, p, h, 4)) return;
        uint32_t len = (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
        p += 4;
        if (len > s->size - p) return;                          /* broken */
        unsigned type = h[0] & 0x7Fu;
        if (type == 1 || type == 2 || type == 6) skippable(s, t, p, len, 0);    /* PADDING, APPLICATION, PICTURE */
        if (type == 4) vorbis(s, p, len, t);
        if (type == 6 && len >= 32) {                           /* PICTURE (RFC 9639 8.8) */
            uint8_t b[8];
            if (get(s, p, b, 8)) return;
            uint32_t ptype = be32(b), mn = be32(b + 4);
            if (mn <= 64 && 8u + mn + 4u <= len) {
                uint8_t mime[64], dl[4];
                if (get(s, p + 8, mime, mn) || get(s, p + 8 + mn, dl, 4)) return;
                uint32_t q = 8u + mn + 4u, desc = be32(dl);
                if (desc <= len - q && len - q - desc >= 20u) {
                    q += desc + 16u;                            /* width, height, depth, colours */
                    uint8_t pl[4];
                    if (get(s, p + q, pl, 4)) return;
                    uint32_t plen = be32(pl);
                    q += 4;
                    if (plen <= len - q)
                        picture(s, t, p + q, plen, mime, mn, ptype > 255 ? 0u : ptype);
                }
            }
        }
        if (h[0] & 0x80) return;                                /* the last block */
        p += len;
    }
}

/* ---- WAV: RIFF LIST INFO, an "id3 " chunk -------------------------------------------------------------------- */
static void riff(struct src *s, struct tags *t)
{
    uint32_t p = 12;
    for (unsigned chunks = 0; chunks < 64 && p + 8 <= s->size; chunks++) {
        uint8_t h[12];
        if (get(s, p, h, 8)) return;
        uint32_t len = le32(h + 4);
        uint32_t body = p + 8;
        if (len > s->size - body) len = s->size - body;
        if (same(h, "LIST", 4) && len >= 4 && !get(s, body, h + 8, 4) && same(h + 8, "INFO", 4)) {
            uint32_t q = body + 4, end = body + len;
            t->found |= TAGS_RIFF;
            for (unsigned k = 0; k < 64 && q + 8 <= end; k++) {
                uint8_t sh[8];
                if (get(s, q, sh, 8)) return;
                uint32_t sl = le32(sh + 4);
                q += 8;
                if (sl > end - q) return;
                uint8_t *v = s->text;
                uint32_t n = sl < FRAME_MAX ? sl : FRAME_MAX;
                if (get(s, q, v, n)) return;
                field(s, t, same(sh, "IPRT", 4) ? F_TRACK : which(sh, "INAMIARTIPRD----IGNRITRKICRD--------------------", 4), v, n, 0);
                q += sl + (sl & 1u);
            }
        } else if ((same(h, "id3 ", 4) || same(h, "ID3 ", 4)) && len >= 10) {
            (void)id3v2(s, body, t);
        }
        uint32_t next = body + len + (len & 1u);
        if (next <= p) return;
        p = next;
    }
}

/* ---- Opus: the comment header, the stream's second packet, alone on its pages (RFC 7845 5.2; pages: RFC 3533 6) ---- */
/* the next page of the stream: its data's place and length, and whether the packet ends in it */
static int ogg_page(struct src *s)
{
    struct ogg *o = &s->o;
    uint8_t h[27], seg[32];
    o->on = 0;                                  /* (get reads the file here) */
    int e = -1;
    for (unsigned k = 0; k < 64u; k++) {        /* pages of other streams between ours are passed over */
        if (get(s, o->next, h, 27) || !same(h, "OggS", 4) || h[4]) break;
        uint32_t all = 0, len = 0, ends = 0;
        for (unsigned i = 0; i < h[26]; i++) {   /* (in pieces: little stack) */
            unsigned j = i % sizeof seg, left = h[26] - i;
            if (!j && get(s, o->next + 27u + i, seg, left < sizeof seg ? left : sizeof seg)) goto out;
            all += seg[j];
            if (!ends) { len += seg[j]; ends = seg[j] < 255u; }
        }
        o->at = o->next + 27u + h[26];
        if (all > s->size - o->at) break;
        o->next = o->at + all;
        if (le32(h + 14) != o->serial) continue;
        o->base += o->len;
        o->len = len;
        o->last = (uint8_t)ends;
        e = 0;
        break;
    }
out:
    o->on = 1;
    return e;
}

/* n bytes at off of the packet; the offsets only ever go up */
static int ogg_get(struct src *s, uint32_t off, void *dst, uint32_t n)
{
    struct ogg *o = &s->o;
    uint8_t *d = dst;
    while (n) {
        if (off < o->base) return -1;
        if (off - o->base >= o->len) {
            if (o->last || ogg_page(s)) return -1;
            continue;
        }
        uint32_t k = o->len - (off - o->base);
        if (k > n) k = n;
        o->on = 0;
        int e = get(s, o->at + (off - o->base), d, k);
        o->on = 1;
        if (e) return -1;
        d += k;
        off += k;
        n -= k;
    }
    return 0;
}

static void opus(struct src *s, struct tags *t)
{
    uint8_t h[28], m[8];
    if (get(s, 0, h, 28) || h[26] != 1 || get(s, 28, m, 8) || !same(m, "OpusHead", 8)) return;
    s->o = (struct ogg){ .serial = le32(h + 14), .next = 28u + h[27], .on = 1 };
    if (!get(s, 0, m, 8) && same(m, "OpusTags", 8)) vorbis(s, 8, 0x7FFFFFF0u, t);
    s->o.on = 0;
}

/* ---- DSF: an ID3v2 tag at the place its header names ----------------------------------------------------------- */
static void dsf(struct src *s, struct tags *t)
{
    uint8_t h[28];
    if (get(s, 0, h, 28) || le32(h + 24)) return;
    uint32_t at = le32(h + 20);
    if (at >= 28u) (void)id3v2(s, at, t);
}

/* ---- MPEG-4 files (.m4a): boxes in boxes (ISO/IEC 14496-12 4.2); the tags are the items of moov / udta / meta / ilst ---- */
struct box { uint32_t at, end; uint8_t id[4]; };     /* its contents */
static int box(struct src *s, uint32_t p, uint32_t end, struct box *b)
{
    uint8_t h[8];
    uint32_t head = 8;
    if (p > end || end - p < 8u || get(s, p, h, 8)) return 0;
    uint32_t n = be32(h);
    for (unsigned i = 0; i < 4u; i++) b->id[i] = h[4 + i];
    if (n == 1u) {                              /* a size of 64 bits */
        if (end - p < 16u || get(s, p + 8u, h, 8) || be32(h)) return 0;
        n = be32(h + 4);
        head = 16;
    } else if (!n) n = end - p;                 /* to the end */
    if (n < head || n > end - p) return 0;
    b->at = p + head;
    b->end = p + n;
    return 1;
}
static int box_in(struct src *s, uint32_t p, uint32_t end, const char *id, struct box *b)
{
    for (unsigned k = 0; k < 64u && box(s, p, end, b); k++, p = b->end)
        if (same(b->id, id, 4)) return 1;
    return 0;
}

static void mp4(struct src *s, struct tags *t)
{
    struct box b, d;
    uint8_t h[8];
    if (!box_in(s, 0, s->size, "moov", &b) || !box_in(s, b.at, b.end, "udta", &b) || !box_in(s, b.at, b.end, "meta", &b)) return;
    /* (meta begins with a version, but not in QuickTime's own files) */
    if (b.end - b.at < 8u || get(s, b.at, h, 8)) return;
    if (!box_in(s, b.at + (same(h + 4, "hdlr", 4) ? 0u : 4u), b.end, "ilst", &b)) return;
    t->found |= TAGS_MP4;
    uint32_t p = b.at, end = b.end;
    unsigned seen = 0;
    for (unsigned k = 0; k < 128u && box(s, p, end, &b); k++, p = b.end) {
        unsigned f = which(b.id, "\251nam\251ART\251albaART\251gentrkn\251daydisksonmsoarsoalsoaa", 4);
        int genre = same(b.id, "gnre", 4), cover = same(b.id, "covr", 4);
        if ((f == F_NONE && !genre && !cover) || !box_in(s, b.at, b.end, "data", &d) || d.end - d.at < 8u ||
            get(s, d.at, h, 4)) continue;
        uint32_t kind = be32(h) & 0xFFFFFFu, n = d.end - d.at - 8u;     /* (then the language, 4 bytes) */
        d.at += 8u;
        if (cover) {
            picture(s, t, d.at, n, (const uint8_t *)(kind == 13u ? "JPG" : kind == 14u ? "PNG" : "---"), 3, 3);
            continue;
        }
        if (genre) f = F_GENRE;                 /* ID3v1's number + 1 */
        if (seen & 1u << f) continue;
        if (genre || f == F_TRACK || f == F_DISC) {
            uint32_t o = genre ? 0u : 2u;
            if (n < o + 2u || get(s, d.at + o, h, 2)) continue;
            uint32_t v = (uint32_t)h[0] << 8 | h[1];
            if (f == F_TRACK) t->track = (uint16_t)v;
            else if (s->lib && genre) { if (v) s->genre(s->lib->genre, (int)v - 1); }
            else if (s->lib) s->lib->disc = v > 255u ? 0u : (uint8_t)v;
        } else {
            if (n > FRAME_MAX) n = FRAME_MAX;
            if ((kind != 1u && kind != 2u) || get(s, d.at, s->text, n)) continue;
            field(s, t, f, s->text, n, kind == 1u ? 3 : 2);
        }
        seen |= 1u << f;
    }
}

int tags_read(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t)
{
    uint8_t work[TAGS_WORK];
    return tags_read_more(rd, ctx, size, t, 0, 0, work);
}

int tags_read_more(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t, struct tags_lib *l, tags_genre_fn genre,
                   uint8_t work[TAGS_WORK])
{
    struct src s = { .rd = rd, .ctx = ctx, .size = size, .budget = TAGS_BUDGET, .lib = l, .genre = genre, .text = work };
    if (l) {
        for (unsigned f = 0; f <= F_GENRE; f++) lib_field(l, f)[0] = 0;
        for (unsigned f = 0; f < 4u; f++) l->sort[f][0] = 0;
        l->disc = 0;
    }
    t->title[0] = t->artist[0] = t->album[0] = 0;
    t->track = t->year = 0;
    t->found = 0;
    t->pic_kind = t->pic_type = 0;
    t->pic_off = t->pic_len = 0;
    t->nskip = 0;
    uint8_t m[12], head[12];
    int have_head = !get(&s, 0, head, 12);      /* read once: the RIFF check below must not cost a second read */
    uint32_t off = 0;
    for (unsigned k = 0; k < 4u; k++) {         /* some files have two tags in a row (M-054) */
        uint32_t n = id3v2(&s, off, t);
        if (!n) break;
        off = n > size - off ? size : off + n;
    }
    if (!get(&s, off, m, 4) && same(m, "fLaC", 4))
        flac(&s, off, t);
    else if (have_head && same(head, "RIFF", 4) && same(head + 8, "WAVE", 4))
        riff(&s, t);
    else if (have_head && same(head, "OggS", 4))
        opus(&s, t);
    else if (have_head && same(head, "DSD ", 4))
        dsf(&s, t);
    else if (have_head && same(head + 4, "ftyp", 4))
        mp4(&s, t);
    /* ID3v1 only fills what is still empty: with the three shown fields found, it is not worth a card read at the
       end of every file during a scan (the year and track it might add are rarely missing from ID3v2) */
    if (!t->title[0] || !t->artist[0] || !t->album[0])
        id3v1(&s, t);
    return t->found;
}

/* ---- the sound's format, from the header ---------------------------------------------------------------------- */
/* the length of the ID3v2 tag at off, 0 = none */
static uint32_t id3v2_len(struct src *s, uint32_t off)
{
    uint8_t h[10];
    if (get(s, off, h, 10) || !same(h, "ID3", 3) || ((h[6] | h[7] | h[8] | h[9]) & 0x80)) return 0;
    uint32_t n = 10u + syncsafe(h + 6) + (h[5] & 0x10 ? 10u : 0u);
    return n > s->size - off ? s->size - off : n;
}

/* a Layer III header: its frame's bytes (0 = none), the rate, kbit/s, MPEG-1 or not, mono or not */
struct mp3h { uint32_t len, rate, kbps; uint8_t v1, mono; };
static int mp3_header(const uint8_t *p, struct mp3h *h)
{
    static const uint16_t kb[2][15] = { { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
                                        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } };
    static const uint16_t fs[3] = { 44100, 48000, 32000 };
    unsigned ver = (p[1] >> 3) & 3u, br = p[2] >> 4, sr = (p[2] >> 2) & 3u;
    if (p[0] != 0xFF || (p[1] & 0xE6) != 0xE2 || ver == 1u || !br || br == 15u || sr == 3u) return 0;
    h->v1 = ver == 3u;
    h->mono = p[3] >> 6 == 3;
    h->rate = (uint32_t)fs[sr] >> (ver == 3u ? 0 : ver == 2u ? 1 : 2);
    h->kbps = kb[h->v1][br];
    h->len = (h->v1 ? 144000u : 72000u) * h->kbps / h->rate + ((p[2] >> 1) & 1u);
    return 1;
}

static void mp3_format(struct src *s, uint32_t off, struct tags_format *f)
{
    uint8_t b[256];
    struct mp3h h, g;
    for (uint32_t end = off + 4096u; off < end; off += sizeof b - 3u) {   /* (padding may stand in front) */
        uint32_t n = s->size - off < sizeof b ? s->size - off : (uint32_t)sizeof b;
        if (n < 4u || get(s, off, b, n)) return;
        for (uint32_t i = 0; i + 4u <= n; i++) {
            uint8_t w[12];
            if (!mp3_header(b + i, &h)) continue;
            uint32_t at = off + i;
            if (get(s, at + h.len, w, 4) || !mp3_header(w, &g) || g.rate != h.rate || g.v1 != h.v1) continue;
            uint32_t spf = h.v1 ? 1152u : 576u;
            f->rate = h.rate;
            f->ch = h.mono ? 1 : 2;
            f->bits = 16;
            f->frames = (uint32_t)((uint64_t)(s->size - at) * h.rate / (h.kbps * 125u));
            uint32_t x = at + 4u + (h.v1 ? (h.mono ? 17u : 32u) : (h.mono ? 9u : 17u));   /* after the side information */
            if (!get(s, x, w, 12) && (same(w, "Xing", 4) || same(w, "Info", 4)) && (w[7] & 1) &&
                be32(w + 8) && be32(w + 8) < 0xFFFFFFFFu / spf)
                f->frames = be32(w + 8) * spf;
            return;
        }
    }
}

static void wav_format(struct src *s, struct tags_format *f)
{
    uint32_t p = 12, align = 0;
    for (unsigned k = 0; k < 64 && s->size - p >= 8u; k++) {
        uint8_t h[8], w[16];
        if (get(s, p, h, 8)) return;
        uint32_t len = le32(h + 4), body = p + 8u;
        if (len > s->size - body) len = s->size - body;
        if (same(h, "fmt ", 4) && len >= 16u) {
            if (get(s, body, w, 16)) return;
            f->ch = w[2];
            f->rate = le32(w + 4);
            align = w[12] | (uint32_t)w[13] << 8;
            f->bits = w[14];
        } else if (same(h, "data", 4)) {
            if (align) f->frames = len / align;
            return;
        }
        if (len + (len & 1u) > s->size - body) return;
        p = body + len + (len & 1u);
    }
}

int tags_format(tags_read_fn rd, void *ctx, uint32_t size, struct tags_format *f)
{
    struct src s = { .rd = rd, .ctx = ctx, .size = size, .budget = TAGS_BUDGET };
    *f = (struct tags_format){ .rate = 0 };
    uint32_t off = 0, n;
    for (unsigned k = 0; k < 4u && (n = id3v2_len(&s, off)) != 0; k++) off += n;
    uint8_t h[64];
    if (get(&s, off, h, 12)) return 0;
    if (same(h, "fLaC", 4)) {                    /* STREAMINFO is the first block */
        if (get(&s, off + 8u, h, 18)) return 0;
        f->rate = (uint32_t)h[10] << 12 | (uint32_t)h[11] << 4 | h[12] >> 4;
        f->ch = (uint8_t)(((h[12] >> 1) & 7) + 1);
        f->bits = (uint8_t)((((h[12] & 1) << 4) | h[13] >> 4) + 1);
        f->frames = h[13] & 15 ? 0u : be32(h + 14);
    } else if (same(h, "RIFF", 4) && same(h + 8, "WAVE", 4)) {
        wav_format(&s, f);
    } else if (same(h, "DSD ", 4)) {
        if (get(&s, off, h, 64) == 0 && same(h + 28, "fmt ", 4)) {
            uint32_t fs = le32(h + 56), m = fs == 2822400u || fs == 3072000u ? 1u : fs == 5644800u || fs == 6144000u ? 2u : 0u;
            uint8_t c[8];
            if (m && !get(&s, off + 64u, c, 8)) {   /* samples per channel, of one bit */
                f->rate = fs / (32u * m);
                f->ch = h[52];
                f->bits = 1;
                uint32_t sh = m == 2u ? 6u : 5u, hi = le32(c + 4);
                f->frames = hi >> sh ? 0u : hi << (32u - sh) | le32(c) >> sh;
            }
        }
    } else if (same(h, "OggS", 4)) {
        if (!get(&s, off + 28u, h, 12) && same(h, "OpusHead", 8)) {
            f->rate = 48000;
            f->ch = h[9];
            f->bits = 16;
        }
    } else {
        mp3_format(&s, off, f);
    }
    if (!f->rate) *f = (struct tags_format){ .rate = 0 };
    return f->rate != 0;
}

/* ---- lengths that aren't in a header's reach -------------------------------------------------------------------- */
/* Opus: the last page says how many samples there are up to its end (RFC 7845 4), at 48 kHz, those skipped at the start
   included. A page has 65,307 bytes at most. Taken to begin at 0, as files do that aren't cut from a broadcast */
static uint32_t opus_seconds(struct src *s, uint8_t *w)
{
    enum { WIN = 128 };                         /* w: a window, 3 bytes of the one behind it, and from 256 on a page's sizes */
    uint8_t h[27];
    if (get(s, 0, w, 40) || w[26] != 1 || !same(w + 28, "OpusHead", 8)) return 0;
    uint32_t serial = le32(w + 14), skip = w[38] | (uint32_t)w[39] << 8;
    uint32_t low = s->size > 65307u ? s->size - 65307u : 0u, p = s->size;
    w[0] = w[1] = w[2] = 0;
    while (p > low) {
        uint32_t at = (p - 1u) & ~(uint32_t)(WIN - 1), n = p - at;      /* (aligned: no sector is needed twice) */
        for (unsigned i = 3; i--; ) w[n + i] = w[i];
        if (get(s, at, w, n)) return 0;
        p = at;
        for (uint32_t i = n; i--; ) {
            if (w[i] != 'O' || !same(w + i, "OggS", 4) || get(s, at + i, h, 27) || h[4] || le32(h + 14) != serial) continue;
            uint32_t all = 27u + h[26], lo = le32(h + 6), hi = le32(h + 10);
            if (get(s, at + i + 27u, w + 256, h[26])) continue;
            for (unsigned k = 0; k < h[26]; k++) all += w[256 + k];
            if (all > s->size - at - i || (lo & hi) == 0xFFFFFFFFu) continue;    /* (no packet ends in it) */
            if (hi > 127u || (!hi && lo < skip)) return 0;
            hi -= lo < skip;
            uint32_t sec = (hi << 25 | (lo - skip) >> 7) / 375u;
            return sec > s->size / 64u ? 0u : sec;       /* (64 bytes a second: not from 0) */
        }
    }
    return 0;
}

uint32_t tags_seconds(tags_read_fn rd, void *ctx, uint32_t size, uint8_t work[TAGS_WORK])
{
    struct src s = { .rd = rd, .ctx = ctx, .size = size, .budget = 2u * TAGS_BUDGET, .text = work };
    struct box b;
    if (get(&s, 0, work, 8)) return 0;
    if (same(work, "OggS", 4)) return opus_seconds(&s, work);
    if (!same(work + 4, "ftyp", 4) || !box_in(&s, 0, size, "moov", &b) || !box_in(&s, b.at, b.end, "mvhd", &b) ||
        b.end - b.at < 20u || get(&s, b.at, work, 20)) return 0;
    uint32_t rate = be32(work + 12), n = be32(work + 16);
    if (work[0] == 1) {                         /* times of 64 bits */
        if (b.end - b.at < 32u || get(&s, b.at + 20u, work, 12) || be32(work + 4)) return 0;
        rate = be32(work);
        n = be32(work + 8);
    }
    return rate && n != 0xFFFFFFFFu ? n / rate : 0u;
}
