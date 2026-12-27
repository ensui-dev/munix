/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * JPEG decoder (include/munix/jpeg.h). Written from ITU-T T.81: the marker syntax (B), the Huffman tables (C, F.2.2.3),
 * sequential decoding (F.2.2), restart intervals (F.2.1.3, B.2.5), the inverse DCT (A.3.3); colour by JFIF 1.02
 * (YCbCr -> RGB) and the Adobe APP14 transform flag for RGB-coded pictures.
 *
 * Per MCU row: every block is entropy-decoded, dequantised and inverse-transformed at N x N (N = 8 / scale, using the
 * N x N lowest coefficients) into one row of component planes; then each needed line is converted to RGB565 (chroma
 * by nearest sample) and handed out, picked to the output size by nearest line and pixel.
 */
#include <stdint.h>
#include "munix/jpeg.h"
#include "jpeg_tab.h"

static const uint8_t zz[64] = {                 /* zig-zag position -> natural index (T.81 figure A.6) */
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
    28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61,
    54, 47, 55, 62, 63,
};

#if defined(__GNUC__) && !defined(__clang__)
#define HOT __attribute__((optimize("O2")))
#else
#define HOT
#endif
#define M_SOI 0xD8
#define M_EOI 0xD9
#define M_SOS 0xDA
#define M_DQT 0xDB
#define M_DRI 0xDD
#define M_DHT 0xC4
#define M_APP14 0xEE

/* ---- input ------------------------------------------------------------------------------------------------- */
static int byte_in(struct jpeg_dec *d)
{
    if (d->in_pos >= d->in_len) {
        d->in_len = d->read(d->rctx, d->in, sizeof d->in);
        if (d->in_len > sizeof d->in)
            d->in_len = 0;
        d->in_pos = 0;
        if (!d->in_len)
            return -1;
    }
    return d->in[d->in_pos++];
}

static int u16_in(struct jpeg_dec *d)
{
    int a = byte_in(d), b = byte_in(d);
    return a < 0 || b < 0 ? -1 : a << 8 | b;
}

static int skip_in(struct jpeg_dec *d, int n)
{
    while (n-- > 0)
        if (byte_in(d) < 0)
            return JPEG_EIO;
    return JPEG_OK;
}

/* the next marker code (skipping fill bytes and anything that is not a marker), -1 at the end */
static int next_marker(struct jpeg_dec *d)
{
    int b;
    do {
        while ((b = byte_in(d)) >= 0 && b != 0xFF)
            ;
        while (b == 0xFF)
            b = byte_in(d);
    } while (b == 0);
    return b;
}

/* ---- headers ----------------------------------------------------------------------------------------------- */
/* the DC form of build_huff: byte lookahead, at most JPEG_DC_VALS values */
static int build_huff_dc(struct jpeg_huff_dc *t, const uint8_t bits[17], const uint8_t *vals, int n)
{
    if (n > JPEG_DC_VALS)
        return JPEG_EFORMAT;                    /* more DC symbols than there are size categories */
    for (int i = 0; i < 256; i++) t->fast[i] = 0;
    for (int i = 0; i < n; i++) t->vals[i] = vals[i];
    int32_t code = 0;
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        t->delta[l] = k - code;
        if (bits[l]) {
            if (code + bits[l] > (1 << l))
                return JPEG_EFORMAT;
            for (int i = 0; i < bits[l]; i++, code++, k++)
                if (l <= 8 && t->vals[k] <= 15u) {
                    int first = code << (8 - l), cnt = 1 << (8 - l);
                    for (int j = 0; j < cnt; j++)
                        t->fast[first + j] = (uint8_t)(t->vals[k] | l << 4);
                }
            t->maxcode[l] = code - 1;
        } else {
            t->maxcode[l] = -1;
        }
        code <<= 1;
    }
    t->maxcode[17] = 0x7FFFFFFF;
    t->present = 1;
    return JPEG_OK;
}

/* the slot for table id `id` of class c (0 DC, 1 AC), given to it now if it has none (the struct's comment) */
static int table_slot(struct jpeg_dec *d, int c, int id)
{
    int s = d->slot_of[c][id];
    if (s < 0) {
        for (int k = 0; k < JPEG_SLOTS && s < 0; k++)
            if (d->slot_id[c][k] == 0xFFu) s = k;
        if (s < 0) {                            /* none free: the oldest definition's, whose id is left without */
            s = 0;
            for (int k = 1; k < JPEG_SLOTS; k++)
                if (d->slot_age[c][k] < d->slot_age[c][s]) s = k;
            d->slot_of[c][d->slot_id[c][s]] = -1;
        }
        d->slot_of[c][id] = (int8_t)s;
        d->slot_id[c][s] = (uint8_t)id;
    }
    d->slot_age[c][s] = ++d->defs;
    return s;
}

static int build_huff(struct jpeg_huff *t, const uint8_t bits[17], const uint8_t *vals, int n)
{
    for (int i = 0; i < 256; i++) t->fast[i] = 0;
    for (int i = 0; i < n; i++) t->vals[i] = vals[i];
    int32_t code = 0;
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        t->delta[l] = k - code;
        if (bits[l]) {
            if (code + bits[l] > (1 << l))
                return JPEG_EFORMAT;            /* more codes than this length can hold */
            for (int i = 0; i < bits[l]; i++, code++, k++)
                if (l <= 8) {
                    int first = code << (8 - l), cnt = 1 << (8 - l);
                    for (int j = 0; j < cnt; j++)
                        t->fast[first + j] = (uint16_t)(t->vals[k] | l << 8);
                }
            t->maxcode[l] = code - 1;
        } else {
            t->maxcode[l] = -1;
        }
        code <<= 1;
    }
    t->maxcode[17] = 0x7FFFFFFF;
    t->present = 1;
    return JPEG_OK;
}

static int headers(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx)
{
    d->read = rd;
    d->rctx = rctx;
    d->in_len = d->in_pos = 0;
    d->bits = 0;
    d->nbits = 0;
    d->marker = 0;
    d->zero_fed = 0;
    d->restart = 0;
    d->adobe_rgb = 0;
    d->ncomp = 0;
    d->progressive = 0;
    for (int i = 0; i < 4; i++) d->qok[i] = 0, d->slot_of[0][i] = d->slot_of[1][i] = -1;
    for (int i = 0; i < JPEG_SLOTS; i++) {
        d->dc[i].present = d->ac[i].present = 0;
        d->slot_id[0][i] = d->slot_id[1][i] = 0xFFu;
        d->slot_age[0][i] = d->slot_age[1][i] = 0;
    }
    d->defs = 0;
    int adobe_transform = -1;
    if (byte_in(d) != 0xFF || byte_in(d) != M_SOI)
        return JPEG_EFORMAT;
    for (int guard = 0; guard < 1024; guard++) {
        int m = next_marker(d);
        if (m < 0)
            return JPEG_EIO;
        if (m == M_SOI || (m >= 0xD0 && m <= 0xD7) || m == 0x01)
            continue;                           /* stand-alone markers */
        if (m == M_EOI)
            return JPEG_EFORMAT;                /* no scan */
        int len = u16_in(d);
        if (len < 2)
            return len < 0 ? JPEG_EIO : JPEG_EFORMAT;
        len -= 2;
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            if (len < 6 || d->ncomp)
                return JPEG_EFORMAT;
            int p = byte_in(d), hh = u16_in(d), ww = u16_in(d), nf = byte_in(d);
            if (p < 0 || hh < 0 || ww < 0 || nf < 0)
                return JPEG_EIO;
            d->h = (uint16_t)hh;
            d->w = (uint16_t)ww;
            if (m == 0xC2)
                d->progressive = 1;
            if (len != 6 + 3 * nf || nf < 1)
                return JPEG_EFORMAT;
            if (p != 8 || (nf != 1 && nf != 3) || !hh || !ww || m == 0xC2) {
                d->ncomp = (uint8_t)nf;
                return JPEG_EUNSUPPORTED;
            }
            d->ncomp = (uint8_t)nf;
            d->hmax = d->vmax = 1;
            for (int i = 0; i < nf; i++) {
                int id = byte_in(d), hv = byte_in(d), tq = byte_in(d);
                if (id < 0 || hv < 0 || tq < 0)
                    return JPEG_EIO;
                int hf = hv >> 4, vf = hv & 15;
                if (hf < 1 || hf > 4 || vf < 1 || vf > 4 || tq > 3)
                    return JPEG_EFORMAT;
                d->c[i].id = (uint8_t)id;
                d->c[i].h = (uint8_t)hf;
                d->c[i].v = (uint8_t)vf;
                d->c[i].tq = (uint8_t)tq;
                if (hf > d->hmax) d->hmax = (uint8_t)hf;
                if (vf > d->vmax) d->vmax = (uint8_t)vf;
            }
            if (nf == 1) {                      /* one component: non-interleaved, one block per MCU */
                d->c[0].h = d->c[0].v = 1;
                d->hmax = d->vmax = 1;
            }
            for (int i = 0; i < nf; i++)        /* every factor must divide the largest (no fractional ratios) */
                if (d->hmax % d->c[i].h || d->vmax % d->c[i].v)
                    return JPEG_EUNSUPPORTED;
            continue;
        }
        if ((m >= 0xC3 && m <= 0xCF && m != M_DHT && m != 0xC8 && m != 0xCC)) {
            d->ncomp = 1;
            return JPEG_EUNSUPPORTED;           /* lossless, hierarchical or arithmetic coding */
        }
        if (m == M_DHT) {
            while (len > 0) {
                uint8_t bits[17], vals[256];
                int tc = byte_in(d);
                if (tc < 0 || len < 17)
                    return tc < 0 ? JPEG_EIO : JPEG_EFORMAT;
                int n = 0;
                for (int l = 1; l <= 16; l++) {
                    int b = byte_in(d);
                    if (b < 0) return JPEG_EIO;
                    bits[l] = (uint8_t)b;
                    n += b;
                }
                len -= 17;
                if (n > 256 || n > len || (tc >> 4) > 1 || (tc & 15) > 3)
                    return JPEG_EFORMAT;
                for (int i = 0; i < n; i++) {
                    int b = byte_in(d);
                    if (b < 0) return JPEG_EIO;
                    vals[i] = (uint8_t)b;
                }
                len -= n;
                int cl = tc >> 4, s = table_slot(d, cl, tc & 15);
                if (cl) {
                    d->ac[s].present = 0;
                    if (build_huff(&d->ac[s], bits, vals, n)) return JPEG_EFORMAT;
                } else {
                    d->dc[s].present = 0;
                    if (build_huff_dc(&d->dc[s], bits, vals, n)) return JPEG_EFORMAT;
                }
            }
            continue;
        }
        if (m == M_DQT) {
            while (len > 0) {
                int pq = byte_in(d);
                if (pq < 0) return JPEG_EIO;
                int prec = pq >> 4, tq = pq & 15, need = prec ? 128 : 64;
                if (prec > 1 || tq > 3 || len < 1 + need)
                    return JPEG_EFORMAT;
                for (int k = 0; k < 64; k++) {
                    int v = prec ? u16_in(d) : byte_in(d);
                    if (v < 0) return JPEG_EIO;
                    d->q[tq][k] = (uint16_t)(v ? v : 1);
                }
                d->qok[tq] = 1;
                len -= 1 + need;
            }
            continue;
        }
        if (m == M_DRI) {
            if (len != 2)
                return JPEG_EFORMAT;
            int r = u16_in(d);
            if (r < 0) return JPEG_EIO;
            d->restart = (uint16_t)r;
            continue;
        }
        if (m == M_APP14 && len >= 12) {
            uint8_t a[12];
            for (int i = 0; i < 12; i++) {
                int b = byte_in(d);
                if (b < 0) return JPEG_EIO;
                a[i] = (uint8_t)b;
            }
            if (a[0] == 'A' && a[1] == 'd' && a[2] == 'o' && a[3] == 'b' && a[4] == 'e')
                adobe_transform = a[11];
            if (skip_in(d, len - 12)) return JPEG_EIO;
            continue;
        }
        if (m == M_SOS) {
            if (!d->ncomp)
                return JPEG_EFORMAT;
            int ns = byte_in(d);
            if (ns < 0) return JPEG_EIO;
            if (len != 4 + 2 * ns)
                return JPEG_EFORMAT;
            if (ns != d->ncomp)
                return JPEG_EUNSUPPORTED;       /* the components in separate scans */
            for (int i = 0; i < ns; i++) {
                int cs = byte_in(d), t = byte_in(d);
                if (cs < 0 || t < 0) return JPEG_EIO;
                int k = -1;
                for (int j = 0; j < d->ncomp; j++)
                    if (d->c[j].id == cs) k = j;
                if (k != i)
                    return JPEG_EFORMAT;        /* scan order must follow the frame's */
                int td = t >> 4, ta = t & 15;           /* the ids; the component keeps their slots */
                if (td > 3 || ta > 3 || d->slot_of[0][td] < 0 || d->slot_of[1][ta] < 0)
                    return JPEG_EFORMAT;                /* no such table (or its slot taken by a later id) */
                d->c[k].td = (uint8_t)d->slot_of[0][td];
                d->c[k].ta = (uint8_t)d->slot_of[1][ta];
                if (!d->dc[d->c[k].td].present || !d->ac[d->c[k].ta].present || !d->qok[d->c[k].tq])
                    return JPEG_EFORMAT;
                d->c[k].pred = 0;
            }
            int ss = byte_in(d), se = byte_in(d), a = byte_in(d);
            if (ss < 0 || se < 0 || a < 0) return JPEG_EIO;
            if (ss != 0 || se != 63 || a != 0)
                return JPEG_EFORMAT;
            d->adobe_rgb = d->ncomp == 3 && adobe_transform == 0;
            return JPEG_OK;
        }
        if (skip_in(d, len))                    /* APPn, COM, anything else with a length */
            return JPEG_EIO;
    }
    return JPEG_EFORMAT;
}

/* ---- output geometry --------------------------------------------------------------------------------------- */
static void fit(const struct jpeg_dec *d, uint16_t max_w, uint16_t max_h, struct jpeg_info *o)
{
    uint32_t w = d->w, h = d->h, fw = w, fh = h;
    if (!max_w) max_w = 1;
    if (!max_h) max_h = 1;
    if (w > max_w || h > max_h) {
        /* every factor is 16-bit, so each product (with the rounding half) fits 32 bits exactly: 65535^2 + 32767 <
           2^32; the hardware divide then, and no 64-bit division helper (an app links none) */
        if (w * (uint32_t)max_h >= h * (uint32_t)max_w) {
            fw = max_w;
            fh = (h * (uint32_t)max_w + w / 2u) / w;
        } else {
            fh = max_h;
            fw = (w * (uint32_t)max_h + h / 2u) / h;
        }
        if (!fw) fw = 1;
        if (!fh) fh = 1;
    }
    unsigned s = 8;
    while (s > 1 && ((w + s - 1) / s < fw || (h + s - 1) / s < fh))
        s >>= 1;
    o->width = (uint16_t)w;
    o->height = (uint16_t)h;
    o->out_w = (uint16_t)fw;
    o->out_h = (uint16_t)fh;
    o->comps = d->ncomp;
    o->scale = (uint8_t)s;
    o->progressive = d->progressive;
}

uint32_t jpeg_work_size(const struct jpeg_dec *d, const struct jpeg_info *in)
{
    uint32_t n = 8u / in->scale;
    uint32_t mcux = (d->w + 8u * d->hmax - 1u) / (8u * d->hmax);
    uint64_t sz = 0;
    for (unsigned i = 0; i < d->ncomp; i++)
        sz += ((uint64_t)mcux * d->c[i].h * n * d->c[i].v * n + 3u) & ~(uint64_t)3;
    sz += 2u * (uint64_t)in->out_w + 8u;        /* the output row (only picked pixels are converted) */
    return sz > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)sz;
}

int jpeg_info(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, struct jpeg_info *out)
{
    int e = headers(d, rd, rctx);
    d->rc = e ? (int8_t)e : JPEG_EFORMAT;       /* nothing for jpeg_slice() until jpeg_begin() */
    if (d->ncomp && d->w && d->h)
        fit(d, max_w, max_h, out);
    else
        *out = (struct jpeg_info){ 0 };
    return e;
}

/* ---- entropy decoding -------------------------------------------------------------------------------------- */
/* the bit buffer topped up to more than 24 bits, a byte at a time: stuffed bytes, markers and the buffer's and the
   input's end are here; bits_need() below takes the common case */
static __attribute__((noinline)) void fill(struct jpeg_dec *d)
{
    while (d->nbits <= 24) {
        int b = 0;
        if (!d->marker) {
            b = byte_in(d);
            if (b < 0) {
                d->marker = -1;                 /* the input ended: zeros from here */
                b = 0;
            } else if (b == 0xFF) {
                int c = byte_in(d);
                while (c == 0xFF) c = byte_in(d);
                if (c == 0) {
                    b = 0xFF;                   /* a stuffed byte */
                } else {
                    d->marker = c < 0 ? -1 : c;
                    b = 0;
                }
            }
        } else if (d->zero_fed < 0xFFFFFFFFu) {
            d->zero_fed++;
        }
        d->bits |= (uint32_t)b << (24 - d->nbits);
        d->nbits += 8;
    }
}

/* The bit reader while a block is decoded: in registers, not in struct jpeg_dec (which has it between blocks and in
   fill()). bits: the next bit at bit 31; under the n valid ones there may be a part of the next byte, which is ORed
   in again when that byte is taken. */
struct bitr {
    uint32_t bits;
    int n;
    const uint8_t *p, *end;       /* the next byte; a whole word may be read while p < end */
};
static inline __attribute__((always_inline)) struct bitr bits_load(const struct jpeg_dec *d)
{
    const uint8_t *p = d->in + d->in_pos;
    return (struct bitr){ d->bits, d->nbits, p,
                          !d->marker && d->in_len - d->in_pos >= 4u ? d->in + d->in_len - 3u : p };
}
static inline __attribute__((always_inline)) void bits_store(struct jpeg_dec *d, struct bitr b)
{
    d->bits = b.n ? b.bits & (0xFFFFFFFFu << (32 - b.n)) : 0;
    d->nbits = b.n;
    d->in_pos = (uint32_t)(b.p - d->in);
}
/* at least `need` (<= 25) valid bits: the bytes that fit from the next word when none of its four is 0xFF, else fill() */
static inline __attribute__((always_inline)) struct bitr bits_need(struct jpeg_dec *d, struct bitr b, int need)
{
    if (b.n >= need)
        return b;
    if (b.p < b.end) {
        uint32_t w;
        __builtin_memcpy(&w, b.p, 4);
        if (!((~w - 0x01010101u) & w & 0x80808080u)) {     /* no zero byte in ~w */
            b.bits |= __builtin_bswap32(w) >> b.n;
            b.p += (32 - b.n) >> 3;
            b.n += (32 - b.n) & ~7;
            return b;
        }
    }
    bits_store(d, b);
    fill(d);
    return bits_load(d);
}
static inline __attribute__((always_inline)) struct bitr bits_skip(struct bitr b, int n)
{
    b.bits <<= n;
    b.n -= n;
    return b;
}

/* a code longer than the lookahead (or, in a DC table, one whose value it can't hold), at least 16 bits loaded: its
   value | length << 8, -1: no such code */
static inline __attribute__((always_inline)) int code_long(uint32_t bits, const int32_t *maxcode, const int32_t *delta,
                                                            const uint8_t *vals, int nvals, int l)
{
    for (; l <= 16; l++) {
        int32_t code = (int32_t)(bits >> (32 - l));
        if (code <= maxcode[l]) {
            int32_t i = code + delta[l];
            return i < 0 || i >= nvals ? -1 : vals[i] | l << 8;
        }
    }
    return -1;
}

/* the s (1 .. 15) bits after a code as a signed value (T.81 F.2.2.1, EXTEND) */
static inline __attribute__((always_inline)) int32_t extend(uint32_t bits, int s)
{
    uint32_t v = bits >> (32 - s);
    return bits >> 31 ? (int32_t)v : (int32_t)v - (int32_t)((1u << s) - 1u);
}

static int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

/* one 8x8 block into blk[] (natural order, dequantised), which must hold zeros on entry (the caller clears the rows
   it used: no 64-word clear per block); *rows gets a bit per coefficient row (vertical frequency) holding a nonzero
   coefficient, so the inverse DCT skips the empty ones. Only the lowest n x n coefficients are kept (the ones an
   N-point inverse DCT reads, N = n): the others' bits are skipped with their code, never made a value. */
static inline __attribute__((always_inline)) int block_n(struct jpeg_dec *d, int ci, int32_t blk[64], unsigned *rows,
                                                          unsigned n)
{
    const uint16_t *q = d->q[d->c[ci].tq];
    *rows = 0xFFu;                              /* on an error: the caller clears everything */
    struct bitr b = bits_need(d, bits_load(d), 16);
    const struct jpeg_huff_dc *dc = &d->dc[d->c[ci].td];
    int t = dc->fast[b.bits >> 24];
    if (t)
        t = (t & 15) | (t >> 4) << 8;
    else if ((t = code_long(b.bits, dc->maxcode, dc->delta, dc->vals, JPEG_DC_VALS, 1)) < 0)
        return JPEG_EFORMAT;                    /* (from 1: a short code whose value is past 15 is not in fast[]) */
    b = bits_skip(b, t >> 8);
    t &= 0xFF;
    if (t > 11)
        return JPEG_EFORMAT;
    int32_t pred = d->c[ci].pred;
    if (t) {
        b = bits_need(d, b, t);
        pred = clamp16(pred + extend(b.bits, t));
        b = bits_skip(b, t);
    }
    d->c[ci].pred = pred;
    blk[0] = clamp16(pred * q[0]);
    unsigned rm = blk[0] ? 1u : 0u;
    const struct jpeg_huff *ac = &d->ac[d->c[ci].ta];
    for (int k = 1; k < 64; k++) {
        b = bits_need(d, b, 16);
        int rs = ac->fast[b.bits >> 24];
        if (!rs && (rs = code_long(b.bits, ac->maxcode, ac->delta, ac->vals, 256, 9)) < 0)
            return JPEG_EFORMAT;
        int l = rs >> 8, s = rs & 15;
        k += rs >> 4 & 15;
        if (!s) {
            b = bits_skip(b, l);
            if ((rs & 0xF0) != 0xF0)
                break;                          /* end of block */
            continue;
        }
        if (k > 63)
            return JPEG_EFORMAT;
        unsigned z = n == 1u ? 0 : zz[k];
        if (n == 1u || (n < 8u && ((z & 7u) >= n || (z >> 3) >= n))) {   /* outside what the inverse DCT reads */
            if (b.n < l + s) {
                b = bits_need(d, bits_skip(b, l), s);
                l = 0;
            }
            b = bits_skip(b, l + s);
            continue;
        }
        b = bits_need(d, bits_skip(b, l), s);
        int32_t v = clamp16(extend(b.bits, s) * (int32_t)q[k]);
        b = bits_skip(b, s);
        blk[z] = v;
        if (v) rm |= 1u << (z >> 3);
    }
    bits_store(d, b);
    *rows = rm;
    if (d->zero_fed > 4096u)
        return d->marker < 0 ? JPEG_EIO : JPEG_EFORMAT;   /* far past the data's end or a stray marker: stop */
    return JPEG_OK;
}
/* three copies: the full size (n = 8: the region test folds away), 1/8 (n = 1: every coefficient but the DC one is
   skipped, the usual case of a large cover) and the other reduced ones */
static HOT int block8(struct jpeg_dec *d, int ci, int32_t blk[64], unsigned *rows) { return block_n(d, ci, blk, rows, 8u); }
static HOT int block1(struct jpeg_dec *d, int ci, int32_t blk[64], unsigned *rows) { return block_n(d, ci, blk, rows, 1u); }
static HOT int block_small(struct jpeg_dec *d, int ci, int32_t blk[64], unsigned *rows, unsigned n)
{
    return block_n(d, ci, blk, rows, n);
}
static inline int block(struct jpeg_dec *d, int ci, int32_t blk[64], unsigned *rows, unsigned n)
{
    return n == 8u ? block8(d, ci, blk, rows) : n == 1u ? block1(d, ci, blk, rows) : block_small(d, ci, blk, rows, n);
}

/* N x N inverse DCT of the lowest N x N coefficients into out (stride), level shift and clamp. Rows of coefficients
   that are all zero (rows: a bit per row) are skipped in both passes; a block with nothing but its DC term (most
   blocks of smooth pictures) is one value. */
/* the 8-point 1-D inverse transform of in[0], in[s], ... in[7s] (scaled by 2^JPEG_TQ, no rounding): T8[7-x][u] =
   (-1)^u T8[x][u] (exactly, in the table too), so outputs x and 7 - x share the even-u and odd-u sums, and within
   the even sums the same again between x and 3 - x. 24 multiplies instead of 64; integer sums, so the result is
   the same as the direct sum to the bit. */
#define T8(x, u) ((int32_t)jpeg_t8[x][u])
#define T4(x, u) ((int32_t)jpeg_t4[x][u])
/* the same for 4 points (T4[3-x][u] = (-1)^u T4[x][u], exactly in the table too): 8 multiplies instead of 16 */
static inline void idct4(const int32_t *in, unsigned s, int32_t o[4])
{
    int32_t f0 = in[0], f1 = in[s], f2 = in[2 * s], f3 = in[3 * s];
    int32_t e0 = T4(0, 0) * f0 + T4(0, 2) * f2, e1 = T4(1, 0) * f0 + T4(1, 2) * f2;
    int32_t d0 = T4(0, 1) * f1 + T4(0, 3) * f3, d1 = T4(1, 1) * f1 + T4(1, 3) * f3;
    o[0] = e0 + d0; o[3] = e0 - d0;
    o[1] = e1 + d1; o[2] = e1 - d1;
}
static inline void idct8(const int32_t *in, unsigned s, int32_t o[8])
{
    int32_t f0 = in[0], f1 = in[s], f2 = in[2 * s], f3 = in[3 * s], f4 = in[4 * s], f5 = in[5 * s], f6 = in[6 * s],
            f7 = in[7 * s];
    int32_t ee0 = T8(0, 0) * f0 + T8(0, 4) * f4, ee1 = T8(1, 0) * f0 + T8(1, 4) * f4;
    int32_t eo0 = T8(0, 2) * f2 + T8(0, 6) * f6, eo1 = T8(1, 2) * f2 + T8(1, 6) * f6;
    int32_t e0 = ee0 + eo0, e3 = ee0 - eo0, e1 = ee1 + eo1, e2 = ee1 - eo1;
    for (unsigned x = 0; x < 4; x++) {
        int32_t od = T8(x, 1) * f1 + T8(x, 3) * f3 + T8(x, 5) * f5 + T8(x, 7) * f7;
        int32_t ev = x == 0 ? e0 : x == 1 ? e1 : x == 2 ? e2 : e3;
        o[x] = ev + od;
        o[7 - x] = ev - od;
    }
}

/* a block with nothing but its DC term: every output = T[.][0]^2 * F(0,0), the 1-D tables' first column being the same
   constant C(0)/2 at every size */
static inline uint8_t dc_level(int32_t f)
{
    int32_t t0 = jpeg_t8[0][0];
    int32_t p = ((((t0 * f + (1 << (JPEG_TQ - 1))) >> JPEG_TQ) * t0 + (1 << (JPEG_TQ - 1))) >> JPEG_TQ) + 128;
    return (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
}

static HOT void idct(const int32_t blk[64], unsigned rows, unsigned n, uint8_t *out, uint32_t stride)
{
    rows &= (1u << n) - 1u;
    int dc_only = rows <= 1u;
    for (unsigned u = 1; dc_only && u < n; u++)
        if (blk[u]) dc_only = 0;
    if (dc_only) {
        uint8_t v = dc_level(blk[0]);
        for (unsigned y = 0; y < n; y++)
            for (unsigned x = 0; x < n; x++) out[y * stride + x] = v;
        return;
    }
    int32_t tmp[8][8];
#ifndef JPEG_DIRECT_IDCT                        /* the host test builds the direct sums too and compares */
    if (n == 8) {
        for (unsigned v = 0; v < 8; v++) {
            if (!(rows >> v & 1u))
                continue;
            int32_t o[8];
            idct8(blk + v * 8, 1, o);
            for (unsigned x = 0; x < 8; x++) tmp[v][x] = (o[x] + (1 << (JPEG_TQ - 1))) >> JPEG_TQ;
        }
        for (unsigned v = 0; v < 8; v++)
            if (!(rows >> v & 1u))
                for (unsigned x = 0; x < 8; x++) tmp[v][x] = 0;
        for (unsigned x = 0; x < 8; x++) {
            int32_t o[8];
            idct8(&tmp[0][x], 8, o);
            for (unsigned y = 0; y < 8; y++) {
                int32_t p = ((o[y] + (1 << (JPEG_TQ - 1))) >> JPEG_TQ) + 128;
                out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
            }
        }
        return;
    }
    if (n == 4) {                               /* (scale 1/2: the common cover size) */
        for (unsigned v = 0; v < 4; v++) {
            int32_t o[4];
            if (!(rows >> v & 1u)) { tmp[v][0] = tmp[v][1] = tmp[v][2] = tmp[v][3] = 0; continue; }
            idct4(blk + v * 8, 1, o);
            for (unsigned x = 0; x < 4; x++) tmp[v][x] = (o[x] + (1 << (JPEG_TQ - 1))) >> JPEG_TQ;
        }
        for (unsigned x = 0; x < 4; x++) {
            int32_t o[4];
            idct4(&tmp[0][x], 8, o);
            for (unsigned y = 0; y < 4; y++) {
                int32_t p = ((o[y] + (1 << (JPEG_TQ - 1))) >> JPEG_TQ) + 128;
                out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
            }
        }
        return;
    }
    if (n == 2) {                               /* (scale 1/4): T2[1][u] = (-1)^u T2[0][u] */
        const int32_t a = jpeg_t2[0][0], b = jpeg_t2[0][1], h = 1 << (JPEG_TQ - 1);
        int32_t r0a = 0, r0b = 0, r1a = 0, r1b = 0;
        if (rows & 1u) { int32_t e = a * blk[0], d = b * blk[1]; r0a = (e + d + h) >> JPEG_TQ; r0b = (e - d + h) >> JPEG_TQ; }
        if (rows & 2u) { int32_t e = a * blk[8], d = b * blk[9]; r1a = (e + d + h) >> JPEG_TQ; r1b = (e - d + h) >> JPEG_TQ; }
        int32_t c[2][2] = { { r0a, r0b }, { r1a, r1b } };
        for (unsigned x = 0; x < 2; x++) {
            int32_t e = a * c[0][x], d = b * c[1][x];
            int32_t p0 = ((e + d + h) >> JPEG_TQ) + 128, p1 = ((e - d + h) >> JPEG_TQ) + 128;
            out[x] = (uint8_t)(p0 < 0 ? 0 : p0 > 255 ? 255 : p0);
            out[stride + x] = (uint8_t)(p1 < 0 ? 0 : p1 > 255 ? 255 : p1);
        }
        return;
    }
#endif
    const int16_t *t = n == 8 ? &jpeg_t8[0][0] : n == 4 ? &jpeg_t4[0][0] : n == 2 ? &jpeg_t2[0][0] : &jpeg_t1[0][0];
    for (unsigned v = 0; v < n; v++) {
        if (!(rows >> v & 1u))
            continue;
        for (unsigned x = 0; x < n; x++) {
            int32_t acc = 1 << (JPEG_TQ - 1);
            for (unsigned u = 0; u < n; u++)
                acc += t[x * n + u] * blk[v * 8 + u];
            tmp[v][x] = acc >> JPEG_TQ;
        }
    }
    for (unsigned y = 0; y < n; y++)
        for (unsigned x = 0; x < n; x++) {
            int32_t acc = 1 << (JPEG_TQ - 1);
            for (unsigned v = 0; v < n; v++)
                if (rows >> v & 1u)
                    acc += t[y * n + v] * tmp[v][x];
            int32_t p = (acc >> JPEG_TQ) + 128;
            out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
        }
}

/* the full 8 x 8 inverse DCT of one block, every row present (calibration: T22 part 8.5 times the decoder's own
   code on a fixed block); unused by the decoder, dropped from images that do not call it */
void jpeg_test_idct(const int32_t blk[64], uint8_t out[64]) { idct(blk, 0xFFu, 8u, out, 8u); }

static int restart_marker(struct jpeg_dec *d)
{
    d->bits = 0;
    d->nbits = 0;
    d->zero_fed = 0;
    int m = d->marker;
    if (!m)
        m = next_marker(d);
    d->marker = 0;
    if (m < 0xD0 || m > 0xD7)
        return JPEG_EFORMAT;
    for (unsigned i = 0; i < d->ncomp; i++) d->c[i].pred = 0;
    return JPEG_OK;
}

static uint16_t rgb565(int y, int cb, int cr, int rgb)
{
    int r, g, b;
    if (rgb) {
        r = y; g = cb; b = cr;
    } else {
        cb -= 128;
        cr -= 128;
        r = y + ((91881 * cr + 32768) >> 16);
        g = y - ((22554 * cb + 46802 * cr - 32768) >> 16);
        b = y + ((116130 * cb + 32768) >> 16);
    }
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return (uint16_t)((r & 0xF8) << 8 | (g & 0xFC) << 3 | b >> 3);
}

int jpeg_begin(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, void *work,
               uint32_t work_size, struct jpeg_info *out)
{
    int e = jpeg_info(d, rd, rctx, max_w, max_h, &d->info);
    if (out)
        *out = d->info;
    if (e)
        return e;
    if (jpeg_work_size(d, &d->info) > work_size || ((uintptr_t)work & 3u))
        return d->rc = JPEG_ENOMEM;
    d->work = work;
    d->mx = d->my = d->oy = 0;
    d->todo = d->restart;
    d->rc = JPEG_MORE;
    return JPEG_OK;
}

static int slice(struct jpeg_dec *d, jpeg_row_fn row, void *wctx)
{
    const unsigned s = d->info.scale, n = 8u / s;
    const uint32_t mcux = (d->w + 8u * d->hmax - 1u) / (8u * d->hmax);
    const uint32_t mcuy = (d->h + 8u * d->vmax - 1u) / (8u * d->vmax);
    const uint32_t ws = (d->w + s - 1u) / s, hs = (d->h + s - 1u) / s, fw = d->info.out_w, fh = d->info.out_h;
    uint8_t *plane[3];
    uint32_t pw[3];
    uint8_t *p = d->work;
    uint32_t per_mcu = 0;
    for (unsigned i = 0; i < d->ncomp; i++) {
        plane[i] = p;
        pw[i] = mcux * d->c[i].h * n;
        p += (pw[i] * d->c[i].v * n + 3u) & ~3u;
        per_mcu += (uint32_t)d->c[i].h * d->c[i].v;
    }
    uint16_t *oline = (uint16_t *)(void *)p;
    int e;
    int32_t blk[64];
    for (unsigned i = 0; i < 64; i++) blk[i] = 0;
    uint32_t mx = d->mx, todo = d->todo;
    for (uint32_t blocks = 0; mx < mcux && blocks < JPEG_SLICE_BLOCKS; mx++, blocks += per_mcu) {
        if (d->restart) {
            if (!todo) {
                if ((e = restart_marker(d)) != 0)
                    return e;
                todo = d->restart;
            }
            todo--;
        }
        for (unsigned i = 0; i < d->ncomp; i++)
            for (unsigned by = 0; by < d->c[i].v; by++)
                for (unsigned bx = 0; bx < d->c[i].h; bx++) {
                    unsigned rows;
                    if ((e = block(d, (int)i, blk, &rows, n)) != 0)
                        return e;
                    if (n == 1u) {              /* one sample a block */
                        plane[i][by * pw[i] + mx * d->c[i].h + bx] = dc_level(blk[0]);
                        blk[0] = 0;
                        continue;
                    }
                    idct(blk, rows, n, plane[i] + by * n * pw[i] + (mx * d->c[i].h + bx) * n, pw[i]);
                    for (unsigned v = 0; v < n; v++)
                        if (rows >> v & 1u) {       /* back to zeros for the next block (its n x n only) */
                            int32_t *r = blk + v * 8u;
                            if (n == 8u) { r[0] = 0; r[1] = 0; r[2] = 0; r[3] = 0; r[4] = 0; r[5] = 0; r[6] = 0; r[7] = 0; }
                            else for (unsigned u = 0; u < n; u++) r[u] = 0;
                        }
                }
    }
    d->todo = (uint16_t)todo;
    if (mx < mcux) {
        d->mx = (uint16_t)mx;
        return JPEG_MORE;
    }
    d->mx = 0;
    /* this MCU row's lines: the ones the output needs, converted and handed out */
    const uint32_t lines = d->vmax * n, my = d->my;
    uint32_t oy = d->oy;
    for (uint32_t ly = 0; ly < lines && oy < fh; ly++) {
        uint32_t y = my * lines + ly;
        if (y >= hs)
            break;
        if (((2u * oy + 1u) * hs) / (2u * fh) != y)
            continue;
        const uint8_t *py = plane[0] + (ly * d->c[0].v / d->vmax) * pw[0];
        /* only the pixels the output picks are converted: column sx = ((2x + 1) ws) / (2 fw), stepped without a
           division (ws < 2 fw: at most two steps a pixel); each plane's column is sx * h / hmax, a shift when
           hmax / h is a power of two (the usual 1 and 2) */
        uint32_t sx = ws / (2u * fw), rem = ws % (2u * fw);
        const uint32_t step = 2u * ws, den = 2u * fw;
        if (d->ncomp == 3) {
            const uint8_t *pb = plane[1] + (ly * d->c[1].v / d->vmax) * pw[1];
            const uint8_t *pr = plane[2] + (ly * d->c[2].v / d->vmax) * pw[2];
            int sh[3] = { -1, -1, -1 };
            for (unsigned i = 0; i < 3; i++)
                for (int k = 0; k < 4; k++)
                    if ((uint32_t)d->c[i].h << k == d->hmax) { sh[i] = k; break; }
            if (sh[0] >= 0 && sh[1] >= 0 && sh[2] >= 0) {
                for (uint32_t x = 0; x < fw; x++) {
                    oline[x] = rgb565(py[sx >> sh[0]], pb[sx >> sh[1]], pr[sx >> sh[2]], d->adobe_rgb);
                    rem += step;
                    while (rem >= den) { rem -= den; sx++; }
                }
            } else {
                for (uint32_t x = 0; x < fw; x++) {
                    oline[x] = rgb565(py[sx * d->c[0].h / d->hmax], pb[sx * d->c[1].h / d->hmax],
                                      pr[sx * d->c[2].h / d->hmax], d->adobe_rgb);
                    rem += step;
                    while (rem >= den) { rem -= den; sx++; }
                }
            }
        } else {
            for (uint32_t x = 0; x < fw; x++) {
                oline[x] = rgb565(py[sx], 128, 128, 0);
                rem += step;
                while (rem >= den) { rem -= den; sx++; }
            }
        }
        if (row(wctx, oy, oline, fw))
            return JPEG_ESTOP;
        oy++;                               /* fh <= hs: a line feeds at most one output row */
    }
    d->oy = (uint16_t)oy;
    d->my = (uint16_t)(my + 1u);
    if (d->my < mcuy)
        return JPEG_MORE;
    return oy == fh ? JPEG_OK : JPEG_EFORMAT;
}

int jpeg_slice(struct jpeg_dec *d, jpeg_row_fn row, void *wctx)
{
    if (d->rc == JPEG_MORE)
        d->rc = (int8_t)slice(d, row, wctx);
    return d->rc;
}

int jpeg_decode(struct jpeg_dec *d, jpeg_read_fn rd, void *rctx, uint16_t max_w, uint16_t max_h, void *work,
                uint32_t work_size, jpeg_row_fn row, void *wctx, struct jpeg_info *out)
{
    int e = jpeg_begin(d, rd, rctx, max_w, max_h, work, work_size, out);
    if (e)
        return e;
    while ((e = jpeg_slice(d, row, wctx)) == JPEG_MORE) {}
    return e;
}
