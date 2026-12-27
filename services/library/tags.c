/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Tag readers: munix/tags.h. */
#include "munix/tags.h"

struct src { tags_read_fn rd; void *ctx; uint32_t size, budget; };

/* exactly n bytes at off, within the file and the budget; 0 = ok */
static int get(struct src *s, uint32_t off, void *dst, uint32_t n)
{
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
struct out { char *d; uint32_t n; };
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
    if (o->n + k >= TAGS_TEXT) { o->n = TAGS_TEXT; return; }     /* full: nothing more fits */
    for (uint32_t i = 0; i < k; i++) o->d[o->n++] = (char)b[i];
    o->d[o->n] = 0;
}

/* enc: 0 ISO-8859-1, 1 UTF-16 with BOM, 2 UTF-16BE, 3 UTF-8 (the ID3v2 text encodings); stops at the first NUL */
static void set_text(char *field, const uint8_t *p, uint32_t n, unsigned enc)
{
    struct out o = { field, 0 };
    field[0] = 0;
    if (enc == 1 || enc == 2) {
        int be = enc == 2;
        uint32_t i = 0;
        if (enc == 1 && n >= 2) {
            if (p[0] == 0xFF && p[1] == 0xFE) { be = 0; i = 2; }
            else if (p[0] == 0xFE && p[1] == 0xFF) { be = 1; i = 2; }
        }
        for (; i + 1 < n && o.n < TAGS_TEXT; i += 2) {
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
    } else if (enc == 3) {                      /* UTF-8: whole, valid characters (RFC 3629) copied; anything else is U+FFFD */
        uint32_t i = 0;
        while (i < n && p[i] && o.n < TAGS_TEXT) {
            uint32_t k = p[i] < 0x80 ? 1 : (p[i] & 0xE0) == 0xC0 ? 2 : (p[i] & 0xF0) == 0xE0 ? 3 : (p[i] & 0xF8) == 0xF0 ? 4 : 0;
            if (!k || i + k > n) { put_cp(&o, 0xFFFD); i++; continue; }
            uint32_t ok = 1, cp = k == 1 ? p[i] : k == 2 ? p[i] & 0x1Fu : k == 3 ? p[i] & 0x0Fu : p[i] & 0x07u;
            for (uint32_t j = 1; j < k; j++) {
                if ((p[i + j] & 0xC0) != 0x80) ok = 0;
                cp = cp << 6 | (p[i + j] & 0x3Fu);
            }
            static const uint32_t least[5] = { 0, 0, 0x80, 0x800, 0x10000 };   /* overlong forms are not characters */
            if (ok && (cp < least[k] || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))) ok = 0;
            if (!ok) { put_cp(&o, 0xFFFD); i++; continue; }
            if (o.n + k >= TAGS_TEXT) break;
            for (uint32_t j = 0; j < k; j++) field[o.n++] = (char)p[i + j];
            field[o.n] = 0;
            i += k;
        }
    } else {                                    /* ISO-8859-1: each byte is its code point */
        for (uint32_t i = 0; i < n && p[i] && o.n < TAGS_TEXT; i++) put_cp(&o, p[i]);
    }
    if (o.n >= TAGS_TEXT) field[TAGS_TEXT - 1] = 0;
    /* trailing spaces (ID3v1 pads with them) */
    for (int k = (int)(o.n < TAGS_TEXT ? o.n : TAGS_TEXT - 1) - 1; k >= 0 && field[k] == ' '; k--) field[k] = 0;
}

static uint16_t number(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0, i = 0;
    while (i < n && p[i] == ' ') i++;
    for (; i < n && p[i] >= '0' && p[i] <= '9' && v < 10000u; i++) v = v * 10u + (p[i] - '0');
    return (uint16_t)v;
}

/* ---- ID3v2 ------------------------------------------------------------------------------------------- */
#define FRAME_MAX 512u                          /* the text frames we keep are short; longer ones are cut */

static void id3_frame(struct tags *t, const char *id, uint8_t *d, uint32_t n)
{
    if (!n) return;
    unsigned enc = d[0] <= 3 ? d[0] : 0;
    const uint8_t *p = d + 1;
    uint32_t m = n - 1;
    char tmp[TAGS_TEXT];
    if (same(id, "TIT2", 4) || same(id, "TT2", 3)) set_text(t->title, p, m, enc);
    else if (same(id, "TPE1", 4) || same(id, "TP1", 3)) set_text(t->artist, p, m, enc);
    else if (same(id, "TALB", 4) || same(id, "TAL", 3)) set_text(t->album, p, m, enc);
    else if (same(id, "TRCK", 4) || same(id, "TRK", 3)) {
        set_text(tmp, p, m, enc);
        t->track = number((const uint8_t *)tmp, TAGS_TEXT);
    } else if (same(id, "TYER", 4) || same(id, "TDRC", 4) || same(id, "TYE", 3)) {
        set_text(tmp, p, m, enc);
        t->year = number((const uint8_t *)tmp, TAGS_TEXT);
    }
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
    uint8_t h[APIC_HEAD];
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

/* where an ID3v2.4 frame would end: 2 = the tag ends there or a frame follows, 1 = padding, by its first byte (a zero
   inside the frame looks the same), 0 = neither */
static int frame_edge(struct src *s, uint32_t p, uint32_t end)
{
    uint8_t h[4];
    if (p >= end) return p == end ? 2 : 0;
    if (end - p < 10u) return 1;
    if (get(s, p, h, 4)) return 0;
    if (!h[0]) return 1;
    for (unsigned i = 0; i < 4u; i++)
        if (!((h[i] >= 'A' && h[i] <= 'Z') || (h[i] >= '0' && h[i] <= '9'))) return 0;
    return 2;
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
        uint32_t fl = ver == 2 ? (uint32_t)fh[3] << 16 | (uint32_t)fh[4] << 8 | fh[5] : ver == 4 ? syncsafe(fh + 4) : be32(fh + 4);
        p += hn;
        /* v2.4 sizes are synchsafe, but old iTunes versions wrote plain ones, as in v2.3: the cover seemed too short */
        if (ver == 4 && be32(fh + 4) != fl && be32(fh + 4) <= end - p &&
            frame_edge(s, p + be32(fh + 4), end) >
                (((fh[4] | fh[5] | fh[6] | fh[7]) & 0x80) || fl > end - p ? 0 : frame_edge(s, p + fl, end)))
            fl = be32(fh + 4);
        if (fl > end - p) break;
        uint8_t fflags = ver == 2 ? 0 : fh[9];
        int compressed = ver == 3 ? (fflags & 0xC0) != 0 : ver == 4 ? (fflags & 0x0C) != 0 : 0;
        if (fh[0] == 'T' && fl && !compressed && text) {
            uint8_t d[FRAME_MAX];
            uint32_t n = fl < FRAME_MAX ? fl : FRAME_MAX;
            if (get(s, p, d, n)) break;
            if (tag_unsync || (ver == 4 && (fflags & 0x02))) n = unsync(d, n);
            uint32_t skip = 0;
            if (ver == 4 && (fflags & 0x01) && n >= 4) skip = 4;    /* data length indicator */
            char id[4] = { (char)fh[0], (char)fh[1], (char)fh[2], ver == 2 ? 0 : (char)fh[3] };
            id3_frame(t, id, d + skip, n - skip);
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
    uint8_t b[128];
    if (s->size < 128 || get(s, s->size - 128, b, 128) || b[0] != 'T' || b[1] != 'A' || b[2] != 'G')
        return;
    t->found |= TAGS_ID3V1;
    if (!t->title[0]) set_text(t->title, b + 3, 30, 0);
    if (!t->artist[0]) set_text(t->artist, b + 33, 30, 0);
    if (!t->album[0]) set_text(t->album, b + 63, 30, 0);
    if (!t->year) t->year = number(b + 93, 4);
    if (!t->track && b[125] == 0 && b[126]) t->track = b[126];  /* ID3v1.1 */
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
    for (uint32_t i = 0; i < count && i < 256 && p + 4 <= end; i++) {
        if (get(s, p, b, 4)) return;
        uint32_t cl = le32(b);
        p += 4;
        if (cl > end - p) return;
        uint8_t c[FRAME_MAX];
        uint32_t n = cl < FRAME_MAX ? cl : FRAME_MAX;
        if (get(s, p, c, n)) return;
        p += cl;
        static const char *const keys[] = { "TITLE", "ARTIST", "ALBUM", "TRACKNUMBER", "DATE" };
        for (unsigned k = 0; k < 5; k++) {
            if (!key_is(c, n, keys[k])) continue;
            uint32_t kl = 0;
            while (keys[k][kl]) kl++;
            const uint8_t *v = c + kl + 1;
            uint32_t vn = n - kl - 1;
            if (k == 0) set_text(t->title, v, vn, 3);
            else if (k == 1) set_text(t->artist, v, vn, 3);
            else if (k == 2) set_text(t->album, v, vn, 3);
            else if (k == 3) t->track = number(v, vn);
            else t->year = number(v, vn);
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
                uint8_t v[FRAME_MAX];
                uint32_t n = sl < FRAME_MAX ? sl : FRAME_MAX;
                if (get(s, q, v, n)) return;
                if (same(sh, "INAM", 4)) set_text(t->title, v, n, 0);
                else if (same(sh, "IART", 4)) set_text(t->artist, v, n, 0);
                else if (same(sh, "IPRD", 4)) set_text(t->album, v, n, 0);
                else if (same(sh, "ITRK", 4) || same(sh, "IPRT", 4)) t->track = number(v, n);
                else if (same(sh, "ICRD", 4)) t->year = number(v, n);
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

int tags_read(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t)
{
    struct src s = { rd, ctx, size, TAGS_BUDGET };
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
    /* ID3v1 only fills what is still empty: with the three shown fields found, it is not worth a card read at the
       end of every file during a scan (the year and track it might add are rarely missing from ID3v2) */
    if (!t->title[0] || !t->artist[0] || !t->album[0])
        id3v1(&s, t);
    return t->found;
}
