/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * MP3 (MPEG-1 / MPEG-2 / MPEG-2.5 Audio Layer III) decoder module for core B (decision D-015: our own decoder).
 *
 * Written from the Layer III decoding process of ISO/IEC 11172-3 and 13818-3: frame header, side information, the
 * bit reservoir, scalefactors (MPEG-1 with scfsi, MPEG-2 LSF), Huffman decoding, requantisation, reordering,
 * mid/side and intensity stereo, alias reduction, IMDCT with overlap-add, frequency inversion, polyphase synthesis.
 * The standard's data tables are in mp3_tables.h (taken from the standard), the computed ones in mp3_computed.h
 * (tools/gen_mp3_tables.py). No code from any other decoder.
 *
 * Integer only (Cortex-M3, no FPU): spectral values Q26, transform kernels Q30 / Q31, 64-bit accumulation in the
 * transforms for now (the hot paths will move to 32-bit kernels and the SoC's IMDCT / SYNTH accelerators later).
 *
 * Gapless: a Xing / Info frame is not audio; its LAME extension gives the encoder delay and padding, and the decoder
 * trims delay + 529 samples (its own filterbank delay) at the start and the padding at the end.
 *
 * Output: int32 per sample, MSB-aligned, `channels` per frame, interleaved.
 */
#include <stdint.h>
#include "munix/coreb_module.h"
#include "mp3_computed.h"
#include "mp3_tables.h"

#if defined(__GNUC__) && !defined(__clang__)
#define HOT __attribute__((optimize("O2")))
#else
#define HOT
#endif

#define INBUF 4096u
#define RES_MAX 2048u                           /* bit reservoir: 511 back + one frame's main data, with margin */
#define DECODER_DELAY 529u

static const struct coreb_svc *svc;

/* ---- input: byte buffer, frames found at byte positions -------------------------------------------- */
static uint8_t ib[INBUF + 8];
static uint32_t ib_len, ib_pos, ib_abs;
static int ib_end;

static void refill(void)
{
    if (ib_pos > ib_len)
        ib_pos = ib_len;                        /* never past what was read */
    uint32_t rest = ib_len - ib_pos;
    for (uint32_t i = 0; i < rest; i++)
        ib[i] = ib[ib_pos + i];
    ib_abs += ib_pos;
    ib_len = rest;
    ib_pos = 0;
    if (!ib_end) {
        uint32_t got = svc->read(ib + ib_len, INBUF - ib_len);
        if (got < INBUF - ib_len)
            ib_end = 1;
        ib_len += got;
    }
    for (uint32_t i = 0; i < 8u; i++)
        ib[ib_len + i] = 0;
}

static int need(uint32_t n)
{
    if (ib_pos <= ib_len && ib_len - ib_pos >= n)
        return 1;
    refill();
    return ib_pos <= ib_len && ib_len - ib_pos >= n;
}

/* ---- bit reader over a byte array (side info, main data) --------------------------------------------- */
/* positions in bits. The reader loads a whole word at the byte position (unaligned loads are fine on the Cortex-M3)
   and never checks `end`: every buffer it reads has BR_PAD zero bytes after `end`, and the callers stop a part once
   its position passes the end (the Huffman loops check per pair / quadruple, the scalefactors read at most 14
   bytes from a position at or before the end). So bits past `end` read as 0 and no read leaves the buffer. */
#define BR_PAD 32u
struct br { const uint8_t *p; uint32_t pos, end; };

static inline __attribute__((always_inline)) uint32_t br_peek(const struct br *b, unsigned n)   /* n <= 24 */
{
    uint32_t v;
    __builtin_memcpy(&v, b->p + (b->pos >> 3), 4);
    v = __builtin_bswap32(v);
    return (v << (b->pos & 7u)) >> (32u - n);
}

static inline __attribute__((always_inline)) uint32_t br_get(struct br *b, unsigned n)
{
    if (!n)
        return 0;
    uint32_t v = br_peek(b, n);
    b->pos += n;
    return v;
}

/* ---- stream state ----------------------------------------------------------------------------------- */
static uint32_t rate, sr_index;                 /* sr_index: 0..8 = 44.1 48 32 | 22.05 24 16 | 11.025 12 8 */
static uint8_t nch, mpeg1, lsf;                 /* lsf: MPEG-2 or 2.5 */
static uint32_t spf;                            /* samples per frame: 1152 or 576 */
static uint32_t total_out;                      /* frames to output in all (0 = unknown) */
static uint32_t out_count;                      /* frames handed out so far */
static uint32_t skip_front;                     /* frames still to drop (gapless trim, seek) */
static uint32_t first_frame;                    /* stream byte offset of the first audio frame */
static uint32_t stream_frames;                  /* audio frames in the stream (Xing), 0 = unknown */
static uint8_t toc[100];
static int have_toc;
static uint32_t enc_delay, enc_padding;
static uint8_t lame_ok;                         /* the LAME tag gave delay and padding (it wins over iTunSMPB) */
static int vbr;                                 /* a "Xing" tag (VBR); "Info" or none = CBR */
static uint32_t cbr_len;                        /* first audio frame's length, for streams without a tag */
static uint32_t cbr_kbps;                       /* its bitrate: CBR frame n starts at n * (144 or 72) * rate / fs */

/* reservoir */
static uint8_t res[RES_MAX + BR_PAD];
static uint32_t res_len;

/* per-frame working memory */
struct granule {
    uint16_t part23, big_values, global_gain, sf_compress;
    uint8_t win_switch, block_type, mixed, table[3], subblock_gain[3], region0, region1, preflag, sf_scale, count1;
};
static struct granule gi[2][2];
static uint8_t scfsi[2][4];
static uint32_t main_data_begin;
static uint8_t sf_l[2][22];                     /* long-block scalefactors per channel */
static uint8_t sf_s[2][13][3];                  /* short-block scalefactors */
static int32_t xr[2][576];                      /* spectrum, Q26 */
static int32_t ov[2][32][18];                   /* IMDCT overlap */
/* synthesis V ring per channel, stored by output index (see synth()): vlo[j] = V[j] (j < 16), vhi[j] = V[32 + j]
   (j <= 16), one entry per 64-value block, each written at its block b and at b + 16 */
static int32_t vlo[2][16][32], vhi[2][17][32];
static uint32_t vblk[2];
static int32_t pcm[2][1152];                    /* this frame's samples, Q26 */
static uint32_t pcm_len, pcm_pos;
static unsigned mode, mode_ext;
static uint32_t errors;
static uint8_t ill_l[22], ill_s[13];            /* MPEG-2 intensity: the "illegal" position of each right band */

static inline unsigned mixed_long(void) { return mpeg1 ? 8u : 6u; }   /* long bands in a mixed block */

/* ---- frame header ----------------------------------------------------------------------------------- */
static const uint16_t BITRATE[2][15] = {
    { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },    /* MPEG-1 Layer III */
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },        /* MPEG-2 / 2.5 Layer III */
};
static const uint32_t RATES[9] = { 44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000 };

struct hdr { uint32_t len, rate, sri, kbps; uint8_t mpeg1, lsf, nch, crc, mode, mode_ext; };

/* parse 4 header bytes; 0 = not a Layer III header we can decode */
static int parse_hdr(const uint8_t *p, struct hdr *h)
{
    if (p[0] != 0xFFu || (p[1] & 0xE0u) != 0xE0u)
        return 0;
    unsigned ver = (p[1] >> 3) & 3u, layer = (p[1] >> 1) & 3u;
    unsigned bri = p[2] >> 4, sri = (p[2] >> 2) & 3u, pad = (p[2] >> 1) & 1u;
    if (ver == 1u || layer != 1u || bri == 0u || bri == 15u || sri == 3u)
        return 0;                               /* reserved, not Layer III, free format, bad index */
    h->mpeg1 = ver == 3u;
    h->lsf = !h->mpeg1;
    h->sri = (h->mpeg1 ? 0u : ver == 2u ? 3u : 6u) + sri;
    h->rate = RATES[h->sri];
    h->kbps = BITRATE[h->lsf][bri];
    uint32_t br = h->kbps * 1000u;
    h->len = (h->mpeg1 ? 144u : 72u) * br / h->rate + pad;
    h->crc = !(p[1] & 1u);
    h->mode = p[3] >> 6;
    h->mode_ext = (p[3] >> 4) & 3u;
    h->nch = h->mode == 3u ? 1u : 2u;
    return 1;
}

/* a tag where a frame could start: its bytes, 0 = none (ID3v2, APEv2 with its header or only a footer, ID3v1) */
static uint32_t tag_here(void)
{
    if (!need(3))
        return 0;
    const uint8_t *p = ib + ib_pos;
    if (p[0] == 'T' && p[1] == 'A' && p[2] == 'G')
        return 128u;
    if (p[0] == 'I' && p[1] == 'D' && p[2] == '3' && need(10)) {
        p = ib + ib_pos;
        if (!((p[6] | p[7] | p[8] | p[9]) & 0x80u))
            return ((uint32_t)p[6] << 21 | (uint32_t)p[7] << 14 | (uint32_t)p[8] << 7 | p[9]) +
                   ((p[5] & 0x10u) ? 20u : 10u);
    }
    if (p[0] == 'A' && p[1] == 'P' && p[2] == 'E' && need(32)) {
        static const char ape[] = "APETAGEX";
        p = ib + ib_pos;
        for (unsigned i = 0; i < 8u; i++)
            if (p[i] != (uint8_t)ape[i]) return 0;
        uint32_t sz = (uint32_t)p[15] << 24 | (uint32_t)p[14] << 16 | (uint32_t)p[13] << 8 | p[12];
        return (p[23] & 0x20u) && sz < 0x10000000u ? sz + 32u : 32u;    /* this is the header: items and footer follow */
    }
    return 0;
}

/* the next frame header at a byte position; it must agree with the stream's format and, when the bytes are there,
   be followed by another header (a false sync inside audio data rarely passes both) */
static int find_frame(struct hdr *h)
{
    /* right behind a frame: tags end the stream, unread, when they reach the file's end: a cover in one took longer to
       search for frames than the PCM ring lasts (M-054). One in the middle (files put together) is passed over */
    for (uint32_t t; (t = tag_here()) != 0;) {
        uint32_t at = ib_abs + ib_pos, size = svc->size ? svc->size() : 0u;
        if (size && (at >= size || t + 128u >= size - at))      /* (an ID3v1 may follow) */
            return 0;
        while (t) {
            if (!need(1)) return 0;
            uint32_t k = ib_len - ib_pos < t ? ib_len - ib_pos : t;
            ib_pos += k;
            t -= k;
        }
    }
    for (;;) {
        if (!need(4))
            return 0;
        const uint8_t *p = ib + ib_pos;
        if (parse_hdr(p, h) && (!rate || (h->rate == rate && h->nch == nch))) {
            if (need(h->len + 4u)) {
                struct hdr n;
                p = ib + ib_pos;
                if (ib_len - ib_pos < h->len + 4u || parse_hdr(p + h->len, &n) || ib_end)
                    return 1;
                p += h->len;                    /* the last frame, a tag behind it */
                if ((p[0] == 'A' && p[1] == 'P' && p[2] == 'E' && p[3] == 'T') || (p[0] == 'T' && p[1] == 'A' && p[2] == 'G') ||
                    (p[0] == 'I' && p[1] == 'D' && p[2] == '3'))
                    return 1;
            } else {
                return 1;                       /* the last frame of the stream */
            }
        }
        ib_pos++;
    }
}

/* ---- side information ------------------------------------------------------------------------------- */
static void side_info(struct br *b)
{
    main_data_begin = br_get(b, mpeg1 ? 9u : 8u);
    br_get(b, mpeg1 ? (nch == 1u ? 5u : 3u) : (nch == 1u ? 1u : 2u));     /* private bits */
    if (mpeg1)
        for (unsigned c = 0; c < nch; c++)
            for (unsigned g = 0; g < 4u; g++)
                scfsi[c][g] = (uint8_t)br_get(b, 1);
    for (unsigned g = 0; g < (mpeg1 ? 2u : 1u); g++)
        for (unsigned c = 0; c < nch; c++) {
            struct granule *x = &gi[g][c];
            x->part23 = (uint16_t)br_get(b, 12);
            x->big_values = (uint16_t)br_get(b, 9);
            x->global_gain = (uint16_t)br_get(b, 8);
            x->sf_compress = (uint16_t)br_get(b, mpeg1 ? 4u : 9u);
            x->win_switch = (uint8_t)br_get(b, 1);
            if (x->win_switch) {
                x->block_type = (uint8_t)br_get(b, 2);
                x->mixed = (uint8_t)br_get(b, 1);
                x->table[0] = (uint8_t)br_get(b, 5);
                x->table[1] = (uint8_t)br_get(b, 5);
                x->table[2] = 0;
                for (unsigned w = 0; w < 3u; w++)
                    x->subblock_gain[w] = (uint8_t)br_get(b, 3);
                /* implicit region boundaries (11172-3 2.4.2.7) */
                x->region0 = x->block_type == 2u && !x->mixed ? 8u : 7u;
                x->region1 = 20u - x->region0;
            } else {
                x->block_type = x->mixed = 0;
                for (unsigned t = 0; t < 3u; t++)
                    x->table[t] = (uint8_t)br_get(b, 5);
                x->subblock_gain[0] = x->subblock_gain[1] = x->subblock_gain[2] = 0;
                x->region0 = (uint8_t)br_get(b, 4);
                x->region1 = (uint8_t)br_get(b, 3);
            }
            x->preflag = mpeg1 ? (uint8_t)br_get(b, 1) : 0u;
            x->sf_scale = (uint8_t)br_get(b, 1);
            x->count1 = (uint8_t)br_get(b, 1);
        }
}

/* ---- scalefactors ----------------------------------------------------------------------------------- */
static void scalefactors_mpeg1(struct br *b, unsigned g, unsigned c)
{
    const struct granule *x = &gi[g][c];
    unsigned s1 = SLEN[x->sf_compress][0], s2 = SLEN[x->sf_compress][1];
    if (x->win_switch && x->block_type == 2u) {
        unsigned sfb = 0;
        if (x->mixed) {
            for (; sfb < 8u; sfb++)
                sf_l[c][sfb] = (uint8_t)br_get(b, s1);
            for (unsigned s = 3; s < 6u; s++)
                for (unsigned w = 0; w < 3u; w++)
                    sf_s[c][s][w] = (uint8_t)br_get(b, s1);
        } else {
            for (unsigned s = 0; s < 6u; s++)
                for (unsigned w = 0; w < 3u; w++)
                    sf_s[c][s][w] = (uint8_t)br_get(b, s1);
        }
        for (unsigned s = 6; s < 12u; s++)
            for (unsigned w = 0; w < 3u; w++)
                sf_s[c][s][w] = (uint8_t)br_get(b, s2);
        sf_s[c][12][0] = sf_s[c][12][1] = sf_s[c][12][2] = 0;
        return;
    }
    static const uint8_t group[5] = { 0, 6, 11, 16, 21 };
    for (unsigned k = 0; k < 4u; k++) {
        unsigned n = k < 2u ? s1 : s2;
        if (g == 1u && scfsi[c][k])
            continue;                           /* kept from granule 0 */
        for (unsigned sfb = group[k]; sfb < group[k + 1u]; sfb++)
            sf_l[c][sfb] = (uint8_t)br_get(b, n);
    }
    sf_l[c][21] = 0;
}

/* MPEG-2 LSF scalefactors (13818-3 2.4.3.2): scalefac_compress chooses the lengths and the partition */
static void scalefactors_lsf(struct br *b, unsigned c)
{
    const struct granule *x = &gi[0][c];
    unsigned sc = x->sf_compress, slen[4], tab;
    int is_right = c == 1u && (mode_ext & 1u);
    if (!is_right) {
        if (sc < 400u) {
            slen[0] = (sc >> 4) / 5u; slen[1] = (sc >> 4) % 5u; slen[2] = (sc & 15u) >> 2; slen[3] = sc & 3u;
            tab = 0;
            gi[0][c].preflag = 0;
        } else if (sc < 500u) {
            sc -= 400u;
            slen[0] = (sc >> 2) / 5u; slen[1] = (sc >> 2) % 5u; slen[2] = sc & 3u; slen[3] = 0;
            tab = 1;
            gi[0][c].preflag = 0;
        } else {
            sc -= 500u;
            slen[0] = sc / 3u; slen[1] = sc % 3u; slen[2] = slen[3] = 0;
            tab = 2;
            gi[0][c].preflag = 1;
        }
    } else {
        sc >>= 1;                               /* intensity_scale in the low bit */
        if (sc < 180u) {
            slen[0] = sc / 36u; slen[1] = (sc % 36u) / 6u; slen[2] = (sc % 36u) % 6u; slen[3] = 0;
            tab = 3;
        } else if (sc < 244u) {
            sc -= 180u;
            slen[0] = (sc & 63u) >> 4; slen[1] = (sc & 15u) >> 2; slen[2] = sc & 3u; slen[3] = 0;
            tab = 4;
        } else {
            sc -= 244u;
            slen[0] = sc / 3u; slen[1] = sc % 3u; slen[2] = slen[3] = 0;
            tab = 5;
        }
        gi[0][c].preflag = 0;
    }
    unsigned blk = x->win_switch && x->block_type == 2u ? (x->mixed ? 2u : 1u) : 0u;
    uint8_t sf[40], ill[40];
    unsigned n = 0;
    for (unsigned part = 0; part < 4u; part++)
        for (unsigned k = 0; k < NSFB_LSF[tab][blk][part] && n < 39u; k++) {
            ill[n] = (uint8_t)((1u << slen[part]) - 1u);   /* the largest value: "illegal" for intensity */
            sf[n++] = (uint8_t)br_get(b, slen[part]);
        }
    if (is_right) {                             /* 13818-3 2.4.3.2: per band, from its partition's length */
        if (blk == 0u) {
            for (unsigned s = 0; s < 22u; s++) ill_l[s] = s < n ? ill[s] : (n ? ill[n - 1u] : 0u);
        } else {
            unsigned k = 0, s0 = 0;
            if (blk == 2u) { for (unsigned s = 0; s < 6u; s++) ill_l[s] = ill[k++]; s0 = 3; }
            for (unsigned s = s0; s < 13u; s++) { ill_s[s] = k < n ? ill[k] : (n ? ill[n - 1u] : 0u); k += 3u; }
        }
    }
    if (blk == 0u) {
        for (unsigned s = 0; s < 21u && s < n; s++) sf_l[c][s] = sf[s];
        for (unsigned s = n; s < 22u; s++) sf_l[c][s] = 0;
    } else {
        unsigned k = 0, s0 = 0;
        if (blk == 2u) {
            for (unsigned s = 0; s < 6u; s++) sf_l[c][s] = sf[k++];
            s0 = 3;
        }
        for (unsigned s = s0; s < 13u; s++)
            for (unsigned w = 0; w < 3u; w++)
                sf_s[c][s][w] = k < n ? sf[k++] : 0u;
    }
}

/* ---- Huffman ------------------------------------------------------------------------------------------ */
/* multi-level lookup (mp3_tables.h): leaf = 0x8000 | len << 8 | x << 4 | y; pointer = width << 12 | offset */
static inline uint32_t huff_decode(struct br *b, const struct huff *h)
{
    const uint16_t *t = h->tab;
    unsigned bits = h->root_bits;
    uint16_t e = t[br_peek(b, bits)];
    while (!(e & 0x8000u)) {
        b->pos += bits;
        bits = (e >> 12) & 7u;
        e = t[(e & 0x0FFFu) + br_peek(b, bits)];
    }
    b->pos += (e >> 8) & 0x1Fu;
    return e & 0xFFu;
}

static HOT void huffman(struct br *b, unsigned g, unsigned c, uint32_t part3_end, int32_t *ix)
{
    const struct granule *x = &gi[g][c];
    unsigned bv = x->big_values * 2u;
    if (bv > 576u) bv = 576u;
    unsigned r1, r2;
    if (x->win_switch) {
        /* implicit regions (11172-3 2.4.2.7, 13818-3): region0 = 8 long bands, or 9 short band-windows (3 short
           bands) for pure short blocks; for an MPEG-2 mixed block, the long part plus two windows of short band 3.
           No region2. */
        if (x->block_type == 2u && !x->mixed)
            r1 = 3u * SFB_S[sr_index][3];
        else if (x->block_type == 2u && !mpeg1)
            r1 = SFB_L[sr_index][6] + 2u * (SFB_S[sr_index][4] - SFB_S[sr_index][3]);
        else
            r1 = SFB_L[sr_index][8];
        r2 = 576u;
    } else {
        unsigned a = x->region0 + 1u, bnd = x->region0 + x->region1 + 2u;
        r1 = SFB_L[sr_index][a > 22u ? 22u : a];
        r2 = SFB_L[sr_index][bnd > 22u ? 22u : bnd];
    }
    unsigned i = 0;
    for (; i < bv && b->pos <= part3_end; i += 2u) {   /* a broken part can end inside its big values */
        unsigned t = x->table[i < r1 ? 0 : i < r2 ? 1 : 2];
        int32_t a = 0, bb = 0;
        if (t && HUFF[t].tab) {                 /* 0: all zero; 4 and 14 carry no codes (a broken stream) */
            const struct huff *h = &HUFF[t];
            uint32_t v = huff_decode(b, h);
            unsigned xv = v >> 4, yv = v & 15u;
            if (xv == 15u && h->linbits) xv += br_get(b, h->linbits);
            if (xv && br_get(b, 1)) a = -(int32_t)xv; else a = (int32_t)xv;
            if (yv == 15u && h->linbits) yv += br_get(b, h->linbits);
            if (yv && br_get(b, 1)) bb = -(int32_t)yv; else bb = (int32_t)yv;
        }
        ix[i] = a;
        ix[i + 1u] = bb;
    }
    const struct huff *q = &HUFF[32u + x->count1];
    while (i + 4u <= 576u && b->pos < part3_end) {
        uint32_t v = huff_decode(b, q);
        int32_t s[4] = { (int32_t)((v >> 3) & 1u), (int32_t)((v >> 2) & 1u), (int32_t)((v >> 1) & 1u), (int32_t)(v & 1u) };
        for (unsigned k = 0; k < 4u; k++)
            if (s[k] && br_get(b, 1)) s[k] = -1;
        if (b->pos > part3_end)
            break;                              /* the last quadruple ran past the part: discard it */
        ix[i] = s[0]; ix[i + 1u] = s[1]; ix[i + 2u] = s[2]; ix[i + 3u] = s[3];
        i += 4u;
    }
    for (; i < 576u; i++)
        ix[i] = 0;
    b->pos = part3_end;
}

/* ---- requantisation ------------------------------------------------------------------------------------- */
/* |v|^(4/3) * 2^(e4 / 4), Q26 (e4 includes the +36 that turns Q17 into Q26) */
static inline int32_t requant(int32_t v, int e4)
{
    if (!v)
        return 0;
    uint32_t a = (uint32_t)(v < 0 ? -v : v);
    uint64_t p;                                 /* |v|^(4/3), Q17 (up to 8206^(4/3) * 2^17: needs 35 bits) */
    if (a < 1024u) {
        p = POW43[a];
    } else {                                    /* escape values: interpolate (a / 8)^(4/3) * 16 */
        if (a > 8206u)
            a = 8206u;                          /* the largest legal value (8191 + 15); beyond: a broken stream */
        uint32_t j = a >> 3, f = a & 7u;
        if (j >= 1023u) {                       /* 8184..8206: extrapolate from the last two entries */
            f = a - 8u * 1022u;
            j = 1022u;
        }
        uint32_t lo = POW43[j], hi = POW43[j + 1u];
        p = ((uint64_t)lo + (((uint64_t)(hi - lo) * f) >> 3)) << 4;
    }
    int sh = e4 >> 2;                           /* floor */
    unsigned b = (unsigned)(e4 & 3);
    /* 2^(b/4) = 2 * 2^(-(4-b)/4); p has up to 35 bits and the factor 31: pre-shift large p so the product fits */
    uint64_t m = !b ? p : p < (1ull << 33) ? (p * (uint32_t)GAINFRAC[4u - b]) >> 31
                                           : ((p >> 4) * (uint32_t)GAINFRAC[4u - b]) >> 27;
    if (b) sh += 1;
    if (sh >= 0) {
        m = sh > 30 || (m >> (31 - sh)) ? 0x7FFFFFFFu : m << sh;
    } else {
        m = sh < -63 ? 0 : m >> -sh;
        if (m > 0x7FFFFFFFu) m = 0x7FFFFFFFu;
    }
    return v < 0 ? -(int32_t)m : (int32_t)m;
}

/* one band, o[i] = requant(ix[i], e4) for i in [from, to): the exponent's work done once per band. For |v| < 1024
   the result is (|v|^(4/3) Q17 * g) >> r with g = 2^(e4 mod 4 / 4) (Q31) and r = 31 - floor(e4 / 4) - (e4 mod 4 ?
   1 : 0), one UMULL and a shift (more exact than requant()'s two steps when r < 31, the same otherwise); zero stays
   zero, escapes and extreme exponents take requant(). */
static HOT void requant_band(int32_t *o, const int32_t *ix, unsigned from, unsigned to, int e4)
{
    unsigned b = (unsigned)(e4 & 3);
    int r = 31 - (e4 >> 2) - (b ? 1 : 0);
    uint32_t g = b ? (uint32_t)GAINFRAC[4u - b] : 0x80000000u;
    if (r < 1) {
        for (unsigned i = from; i < to; i++)
            o[i] = requant(ix[i], e4);
        return;
    }
    for (unsigned i = from; i < to; i++) {
        int32_t v = ix[i];
        if (!v) { o[i] = 0; continue; }
        uint32_t a = (uint32_t)(v < 0 ? -v : v);
        if (a >= 1024u) { o[i] = requant(v, e4); continue; }
        uint64_t q = (uint64_t)POW43[a] * g;
        uint32_t hi = (uint32_t)(q >> 32), lo = (uint32_t)q, m;
        if (r >= 63)
            m = 0;
        else if (r >= 32)
            m = hi >> (r - 32);
        else
            m = (hi >> (r - 1)) ? 0x7FFFFFFFu : (lo >> r | hi << (32 - r));
        o[i] = v < 0 ? -(int32_t)m : (int32_t)m;
    }
}

static void requantise(unsigned g, unsigned c, const int32_t *ix)
{
    const struct granule *x = &gi[g][c];
    int base = (int)x->global_gain - 210 + 36;
    unsigned mult = x->sf_scale ? 2u : 1u;      /* in quarter steps: 2 * (1 + scalefac_scale) / 2 ... see below */
    /* exponent in quarter steps: gg - 210 - 8 sbg - 2 (1 + sf_scale) (sf + preflag pretab) */
    unsigned sfm = 2u * mult;
    int32_t *o = xr[c];
    unsigned i = 0;
    if (!(x->win_switch && x->block_type == 2u)) {
        for (unsigned sfb = 0; sfb < 22u; sfb++) {
            unsigned end = SFB_L[sr_index][sfb + 1u];
            int e4 = base - (int)(sfm * (sf_l[c][sfb] + (x->preflag ? PRETAB[sfb] : 0u)));
            requant_band(o, ix, i, end, e4);
            i = end;
        }
        return;
    }
    if (x->mixed) {
        for (unsigned sfb = 0; sfb < mixed_long(); sfb++) {
            unsigned end = SFB_L[sr_index][sfb + 1u];
            int e4 = base - (int)(sfm * (sf_l[c][sfb] + (x->preflag ? PRETAB[sfb] : 0u)));
            requant_band(o, ix, i, end, e4);
            i = end;
        }
    }
    for (unsigned sfb = x->mixed ? 3u : 0u; sfb < 13u; sfb++) {
        unsigned w0 = SFB_S[sr_index][sfb], width = SFB_S[sr_index][sfb + 1u] - w0;
        for (unsigned w = 0; w < 3u; w++) {
            int e4 = base - 8 * (int)x->subblock_gain[w] - (int)(sfm * sf_s[c][sfb][w]);
            requant_band(o, ix, i, i + width, e4);
            i += width;
        }
    }
}

/* ---- stereo ------------------------------------------------------------------------------------------- */
static void ms_stereo(unsigned from, unsigned to)
{
    for (unsigned i = from; i < to; i++) {
        int32_t m = xr[0][i], s = xr[1][i];
        xr[0][i] = (int32_t)(((int64_t)(m + s) * 1518500250) >> 31);     /* 1/sqrt(2), Q31 */
        xr[1][i] = (int32_t)(((int64_t)(m - s) * 1518500250) >> 31);
    }
}

/* the last nonzero line of the right channel decides where intensity stereo starts (per window for short blocks) */
static void stereo(unsigned g)
{
    if (nch != 2u || mode != 1u)                /* only joint stereo carries M/S or intensity */
        return;
    const struct granule *r = &gi[g][1];
    int ms = mode_ext & 2u, is = mode_ext & 1u;
    if (!is) {
        if (ms) ms_stereo(0, 576);
        return;
    }
    int short_blk = r->win_switch && r->block_type == 2u;
    if (!short_blk) {
        int last = -1;
        for (int i = 575; i >= 0; i--) if (xr[1][i]) { last = i; break; }
        unsigned sfb = 0;
        while (sfb < 22u && (int)SFB_L[sr_index][sfb + 1u] <= last) sfb++;
        if (last >= 0) sfb++;                   /* intensity starts at the band after the last nonzero one */
        unsigned is_from = sfb < 22u ? SFB_L[sr_index][sfb] : 576u;
        if (ms) ms_stereo(0, is_from);
        for (; sfb < 22u; sfb++) {
            unsigned b0 = SFB_L[sr_index][sfb], b1 = SFB_L[sr_index][sfb + 1u];
            unsigned pos = sfb < 21u ? sf_l[1][sfb] : (sf_l[1][20]);
            int32_t kl, kr;
            if (mpeg1) {
                if (pos >= 7u) { if (ms) ms_stereo(b0, b1); continue; }   /* illegal: plain or M/S */
                kl = IS1_KL[pos]; kr = IS1_KR[pos];
            } else {
                unsigned sc = gi[0][1].sf_compress & 1u;
                if (pos == ill_l[sfb < 21u ? sfb : 20u]) { if (ms) ms_stereo(b0, b1); continue; }
                int32_t k = IS2_K[(sc ? 32u : 0u) + ((pos + 1u) >> 1)];
                if (pos & 1u) { kl = k; kr = 0x40000000; } else { kl = 0x40000000; kr = pos ? k : 0x40000000; }
            }
            for (unsigned i = b0; i < b1; i++) {
                int32_t v = xr[0][i];
                xr[0][i] = (int32_t)(((int64_t)v * kl) >> 30);
                xr[1][i] = (int32_t)(((int64_t)v * kr) >> 30);
            }
        }
        return;
    }
    /* short blocks: per window; the windows are interleaved in requantisation order (sfb-major) */
    for (unsigned w = 0; w < 3u; w++) {
        int last_sfb = -1;
        for (unsigned sfb = 0; sfb < 13u; sfb++) {
            unsigned w0 = SFB_S[sr_index][sfb], width = SFB_S[sr_index][sfb + 1u] - w0;
            unsigned start = 3u * w0 + w * width;
            for (unsigned k = 0; k < width; k++)
                if (xr[1][start + k]) { last_sfb = (int)sfb; break; }
        }
        for (unsigned sfb = 0; sfb < 13u; sfb++) {
            unsigned w0 = SFB_S[sr_index][sfb], width = SFB_S[sr_index][sfb + 1u] - w0;
            unsigned start = 3u * w0 + w * width;
            if ((int)sfb <= last_sfb) {
                if (ms) ms_stereo(start, start + width);
                continue;
            }
            unsigned pos = sfb < 12u ? sf_s[1][sfb][w] : sf_s[1][11][w];
            int32_t kl, kr;
            if (mpeg1) {
                if (pos >= 7u) { if (ms) ms_stereo(start, start + width); continue; }
                kl = IS1_KL[pos]; kr = IS1_KR[pos];
            } else {
                unsigned sc = gi[0][1].sf_compress & 1u;
                if (pos == ill_s[sfb < 12u ? sfb : 11u]) { if (ms) ms_stereo(start, start + width); continue; }
                int32_t k = IS2_K[(sc ? 32u : 0u) + ((pos + 1u) >> 1)];
                if (pos & 1u) { kl = k; kr = 0x40000000; } else { kl = 0x40000000; kr = pos ? k : 0x40000000; }
            }
            for (unsigned i = start; i < start + width; i++) {
                int32_t v = xr[0][i];
                xr[0][i] = (int32_t)(((int64_t)v * kl) >> 30);
                xr[1][i] = (int32_t)(((int64_t)v * kr) >> 30);
            }
        }
    }
}

/* ---- reorder, alias reduction, IMDCT, synthesis ------------------------------------------------------ */
static int32_t tmp[576];

/* short blocks come sfb-major with the three windows one after the other; the IMDCT wants, per subband, the
   windows interleaved: out[3 * line + w] */
static void reorder(unsigned c, const struct granule *x)
{
    unsigned from = x->mixed ? SFB_L[sr_index][mixed_long()] : 0u;
    unsigned i = from;
    for (unsigned sfb = x->mixed ? 3u : 0u; sfb < 13u; sfb++) {
        unsigned w0 = SFB_S[sr_index][sfb], width = SFB_S[sr_index][sfb + 1u] - w0;
        for (unsigned w = 0; w < 3u; w++)
            for (unsigned k = 0; k < width; k++)
                tmp[3u * (w0 + k) + w] = xr[c][i++];
    }
    for (unsigned k = 3u * SFB_S[sr_index][x->mixed ? 3u : 0u]; k < 576u; k++)
        xr[c][k] = tmp[k];
}

static HOT void alias(unsigned c, unsigned subbands)
{
    int32_t *o = xr[c];
    for (unsigned sb = 1; sb < subbands; sb++) {
        int32_t *p = o + 18u * sb;
        _Pragma("GCC unroll 8")
        for (unsigned i = 0; i < 8u; i++) {     /* a cs - b ca as a cs + b (-ca): SMULL + SMLAL, the same sum */
            int32_t a = p[-1 - (int)i], b = p[i];
            p[-1 - (int)i] = (int32_t)(((int64_t)a * ALIAS_CS[i] + (int64_t)b * -ALIAS_CA[i]) >> 31);
            p[i] = (int32_t)(((int64_t)b * ALIAS_CS[i] + (int64_t)a * ALIAS_CA[i]) >> 31);
        }
    }
}

/* hybrid output: 18 time samples x 32 subbands for one channel */
static int32_t hyb[18][32];

static inline int32_t mq30(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 30); }
/* (a c + b s) >> 30 with one rounding: SMULL + SMLAL */
static inline int32_t mac30(int32_t a, int32_t c, int32_t b, int32_t s)
{
    return (int32_t)(((int64_t)a * c + (int64_t)b * s) >> 30);
}

/* one 3-point DFT in place on (r[0..2], i[0..2]) with stride st: X0 = a0 + a1 + a2, X1,2 = a0 - (a1 + a2) / 2
   -+ i sin(2 pi / 3) (a1 - a2) */
static inline __attribute__((always_inline)) void dft3(int32_t *r, int32_t *im, unsigned st)
{
    int32_t sr = r[st] + r[2u * st], si = im[st] + im[2u * st];
    int32_t dr = mq30(r[st] - r[2u * st], D4_S3), di = mq30(im[st] - im[2u * st], D4_S3);
    int32_t tr = r[0] - (sr >> 1), ti = im[0] - (si >> 1);
    r[0] += sr;
    im[0] += si;
    r[st] = tr + di;
    im[st] = ti - dr;
    r[2u * st] = tr - di;
    im[2u * st] = ti + dr;
}

/* 18-point DCT-IV, z[k] = sum x[n] cos(pi (2n + 1)(2k + 1) / 72), Q26 in and out (Q24 inside): pre-rotation of the
   9 complex pairs (x[2n] + i x[17 - 2n]) e^-i pi (4n + 1) / 72, a 9-point FFT as 3 x 3 (index n = 3 n1 + n2,
   k = k1 + 3 k2), post-rotation e^-i pi k / 18; z[2k] = real part, z[17 - 2k] = -imaginary part. About 100
   multiplications instead of 324; each rotation is two SMULL / SMLAL pairs, all loops unrolled. */
static inline __attribute__((always_inline)) void dct4_18(const int32_t *x, int32_t *z)
{
    int32_t r[9], im[9];
    _Pragma("GCC unroll 9")
    for (unsigned n = 0; n < 9u; n++) {
        int32_t a = x[2u * n] >> 2, b = x[17u - 2u * n] >> 2, c = D4_PRE[2u * n], s = D4_PRE[2u * n + 1u];
        r[n] = mac30(a, c, b, s);               /* (a + ib)(c - is) */
        im[n] = mac30(b, c, -a, s);
    }
    _Pragma("GCC unroll 3")
    for (unsigned n2 = 0; n2 < 3u; n2++)       /* 3-point DFTs over n1 (stride 3) */
        dft3(r + n2, im + n2, 3u);
    /* twiddles W9^(n2 k1) on the element at 3 k1 + n2 (n2, k1 = 1..2: exponents 1, 2, 2, 4) */
    static const uint8_t at[4] = { 4, 7, 5, 8 }, tw[4] = { 0, 1, 1, 2 };
    _Pragma("GCC unroll 4")
    for (unsigned m = 0; m < 4u; m++) {
        unsigned e = at[m];
        int32_t c = D4_TW[2u * tw[m]], s = D4_TW[2u * tw[m] + 1u], a = r[e], b = im[e];
        r[e] = mac30(a, c, b, s);
        im[e] = mac30(b, c, -a, s);
    }
    _Pragma("GCC unroll 3")
    for (unsigned k1 = 0; k1 < 3u; k1++)       /* 3-point DFTs over n2 (stride 1), result at k1 + 3 k2 */
        dft3(r + 3u * k1, im + 3u * k1, 1u);
    _Pragma("GCC unroll 3")
    for (unsigned k1 = 0; k1 < 3u; k1++) {
        _Pragma("GCC unroll 3")
        for (unsigned k2 = 0; k2 < 3u; k2++) {
            unsigned k = k1 + 3u * k2, from = 3u * k1 + k2;
            int32_t a = r[from], b = im[from], c = D4_POST[2u * k], s = D4_POST[2u * k + 1u];
            z[2u * k] = mac30(a, c, b, s) * 4;
            z[17u - 2u * k] = mac30(a, s, -b, c) * 4;
        }
    }
}

/* 36-point IMDCT = the DCT-IV z[], unfolded: y[i] = z[i + 9] (i < 9), -z[26 - i] (i < 27), -z[i - 27] */
static HOT void imdct_long(const int32_t *in, int32_t *ovl, unsigned bt, unsigned sb)
{
    int32_t z[18];
    dct4_18(in, z);
    const int32_t *w = WIN_L + 36u * bt;
    _Pragma("GCC unroll 9")
    for (unsigned i = 0; i < 9u; i++) {         /* y[i] = z[i + 9], y[18 + i] = -z[8 - i] */
        hyb[i][sb] = (int32_t)(((int64_t)z[i + 9u] * w[i]) >> 31) + ovl[i];
        ovl[i] = (int32_t)(((int64_t)-z[8u - i] * w[18u + i]) >> 31);
    }
    _Pragma("GCC unroll 9")
    for (unsigned i = 9; i < 18u; i++) {        /* y[i] = -z[26 - i], y[18 + i] = -z[i - 9] */
        hyb[i][sb] = (int32_t)(((int64_t)-z[26u - i] * w[i]) >> 31) + ovl[i];
        ovl[i] = (int32_t)(((int64_t)-z[i - 9u] * w[18u + i]) >> 31);
    }
}

static HOT void imdct_short(const int32_t *in, int32_t *ovl, unsigned sb)
{
    int32_t y[36];
    for (unsigned i = 0; i < 36u; i++)
        y[i] = 0;
    for (unsigned w = 0; w < 3u; w++)
        for (unsigned i = 0; i < 12u; i++) {
            int64_t acc = 0;
            for (unsigned j = 0; j < 6u; j++)
                acc += (int64_t)in[3u * j + w] * IMDCT_S[6u * i + j];
            y[6u + 6u * w + i] += (int32_t)(((acc >> 30) * (int64_t)WIN_S[i]) >> 31);
        }
    for (unsigned i = 0; i < 18u; i++) {
        hyb[i][sb] = y[i] + ovl[i];
        ovl[i] = y[18u + i];
    }
}

/* fast unnormalised DCT-II, X[n] = sum x[k] cos(pi (2k + 1) n / 2N), by Lee's even / odd split (Q22 data, Q27
   factors 1 / (2 cos(pi (2k + 1) / 2N)) from LEE: offsets 0, 16, 24, 28, 30 for N = 32, 16, 8, 4, 2). One function
   per size, all inlined into dct32 with their loops unrolled: the temporaries become registers and the recursion
   disappears. */
#define AINL static inline __attribute__((always_inline))
AINL void dct2_2(const int32_t *x, int32_t *out)
{
    out[0] = x[0] + x[1];                       /* X1 = (x0 - x1) / (2 cos(pi / 4)) */
    out[1] = (int32_t)(((int64_t)(x[0] - x[1]) * LEE[30]) >> 27);
}
#define DCT2_LEVEL(N, H, OFF, SUB)                                                                                \
AINL void dct2_##N(const int32_t *x, int32_t *out)                                                                \
{                                                                                                                 \
    int32_t a[H], b[H], A[H], B[H + 1];                                                                           \
    _Pragma("GCC unroll 16")                                                                                      \
    for (unsigned k = 0; k < H; k++) {                                                                            \
        a[k] = x[k] + x[N - 1u - k];                                                                              \
        b[k] = (int32_t)(((int64_t)(x[k] - x[N - 1u - k]) * LEE[OFF + k]) >> 27);                                 \
    }                                                                                                             \
    dct2_##SUB(a, A);                                                                                             \
    dct2_##SUB(b, B);                                                                                             \
    B[H] = 0;                                                                                                     \
    _Pragma("GCC unroll 16")                                                                                      \
    for (unsigned m = 0; m < H; m++) {                                                                            \
        out[2u * m] = A[m];                                                                                       \
        out[2u * m + 1u] = B[m] + B[m + 1u];                                                                      \
    }                                                                                                             \
}
DCT2_LEVEL(4, 2u, 28u, 2)
DCT2_LEVEL(8, 4u, 24u, 4)
DCT2_LEVEL(16, 8u, 16u, 8)
DCT2_LEVEL(32, 16u, 0u, 16)

/* the window D[] of 11172-3 Table 3-B.3 reordered for synth(): output j (1..15) and 32 - j share their V values, so
   per tap i the four factors D[64i + j], D[64i + 32 + j], -D[64i + 32 - j], D[64i + 64 - j] lie together; then
   output 0 (D[64i], D[64i + 32]) and output 16 (D[64i + 48]). Built once from SYNTH_D. */
static int32_t SW[15 * 32 + 16 + 8];
static uint8_t sw_ready;

static void synth_init(void)
{
    if (sw_ready)
        return;
    for (unsigned j = 1; j < 16u; j++)
        for (unsigned i = 0; i < 8u; i++) {
            int32_t *w = SW + 32u * (j - 1u) + 4u * i;
            w[0] = SYNTH_D[64u * i + j];
            w[1] = SYNTH_D[64u * i + 32u + j];
            w[2] = -SYNTH_D[64u * i + 32u - j];
            w[3] = SYNTH_D[64u * i + 64u - j];
        }
    for (unsigned i = 0; i < 8u; i++) {
        SW[480u + 2u * i] = SYNTH_D[64u * i];
        SW[480u + 2u * i + 1u] = SYNTH_D[64u * i + 32u];
        SW[496u + i] = SYNTH_D[64u * i + 48u];
    }
    sw_ready = 1;
}

/* one time step: 32 subband samples -> 32 PCM samples (11172-3 Figure A.2: matrixing, then the window D). The 64
   matrixing outputs V[i] = sum S[k] cos((16 + i)(2k + 1) pi / 64) are a 32-point DCT-II X[] read with its
   symmetries: V[i] = X[16 + i] (i < 16), 0 (i = 16), -X[48 - i] (i < 48), -X[i - 48]. So V[32 - j] = -V[j] and
   V[64 - j] = V[32 + j] (j = 1..15): only V[0..15] and V[32..48] are kept (vlo, vhi).
   The window: out[j] = sum over i < 8 of V_(b + 2i)[j] D[64i + j] + V_(b + 2i + 1)[32 + j] D[64i + 32 + j], with
   V_k the block written k steps ago. Stored by j with each block at b and b + 16, the 16 taps of one output are at
   fixed offsets from one pointer: the sums stay in registers, and outputs j and 32 - j share every load. The same
   exact 64-bit products and sums as the direct form: the output is identical. */
static HOT void synth(unsigned c, const int32_t *s, int32_t *out)
{
    unsigned b = vblk[c] = (vblk[c] - 1u) & 15u;
    int32_t sh[32], X[32];
    _Pragma("GCC unroll 32")
    for (unsigned k = 0; k < 32u; k++)
        sh[k] = s[k] >> 4;                      /* Q26 -> Q22: headroom for the butterflies */
    dct2_32(sh, X);
    for (unsigned j = 0; j < 16u; j++) {
        int32_t v = X[16u + j] * 16;
        vlo[c][j][b] = v;
        vlo[c][j][b + 16u] = v;
    }
    for (unsigned j = 0; j < 17u; j++) {
        int32_t v = -X[16u - j] * 16;
        vhi[c][j][b] = v;
        vhi[c][j][b + 16u] = v;
    }
    {
        const int32_t *l = &vlo[c][0][b], *h = &vhi[c][0][b + 1u], *d = SW + 480;
        int64_t a = 0;
        _Pragma("GCC unroll 8")
        for (unsigned i = 0; i < 8u; i++)
            a += (int64_t)l[2u * i] * d[2u * i] + (int64_t)h[2u * i] * d[2u * i + 1u];
        out[0] = (int32_t)(a >> 30);
    }
    for (unsigned j = 1; j < 16u; j++) {
        const int32_t *l = &vlo[c][j][b], *h = &vhi[c][j][b + 1u], *d = SW + 32u * (j - 1u);
#if defined(__thumb2__)
        /* GCC computes one sum after the other and spills the 16 shared V values; here both sums advance per tap
           (6 loads, 4 SMLAL), all in registers */
        uint32_t a0l = 0, a0h = 0, a1l = 0, a1h = 0, x, y, t;
#define SYN_TAP(i)                                                                                                \
        "ldr %[x], [%[l], #" #i " * 8]\n\t"                                                                       \
        "ldr %[y], [%[h], #" #i " * 8]\n\t"                                                                       \
        "ldr %[t], [%[d], #" #i " * 16]\n\t"                                                                      \
        "smlal %[a0l], %[a0h], %[x], %[t]\n\t"                                                                    \
        "ldr %[t], [%[d], #" #i " * 16 + 4]\n\t"                                                                  \
        "smlal %[a0l], %[a0h], %[y], %[t]\n\t"                                                                    \
        "ldr %[t], [%[d], #" #i " * 16 + 8]\n\t"                                                                  \
        "smlal %[a1l], %[a1h], %[x], %[t]\n\t"                                                                    \
        "ldr %[t], [%[d], #" #i " * 16 + 12]\n\t"                                                                 \
        "smlal %[a1l], %[a1h], %[y], %[t]\n\t"
        __asm__(SYN_TAP(0) SYN_TAP(1) SYN_TAP(2) SYN_TAP(3) SYN_TAP(4) SYN_TAP(5) SYN_TAP(6) SYN_TAP(7)
                : [a0l] "+r"(a0l), [a0h] "+r"(a0h), [a1l] "+r"(a1l), [a1h] "+r"(a1h),
                  [x] "=&r"(x), [y] "=&r"(y), [t] "=&r"(t)
                : [l] "r"(l), [h] "r"(h), [d] "r"(d)
                : "memory");
#undef SYN_TAP
        out[j] = (int32_t)(a0l >> 30 | a0h << 2);
        out[32u - j] = (int32_t)(a1l >> 30 | a1h << 2);
#else
        int64_t a0 = 0, a1 = 0;
        _Pragma("GCC unroll 8")
        for (unsigned i = 0; i < 8u; i++) {
            int32_t x = l[2u * i], y = h[2u * i];
            a0 += (int64_t)x * d[4u * i] + (int64_t)y * d[4u * i + 1u];
            a1 += (int64_t)x * d[4u * i + 2u] + (int64_t)y * d[4u * i + 3u];
        }
        out[j] = (int32_t)(a0 >> 30);
        out[32u - j] = (int32_t)(a1 >> 30);
#endif
    }
    {
        const int32_t *h = &vhi[c][16][b + 1u], *d = SW + 496;
        int64_t a = 0;
        _Pragma("GCC unroll 8")
        for (unsigned i = 0; i < 8u; i++)
            a += (int64_t)h[2u * i] * d[i];
        out[16] = (int32_t)(a >> 30);
    }
}

static void granule_out(unsigned g, unsigned c, uint32_t at)
{
    const struct granule *x = &gi[g][c];
    int short_blk = x->win_switch && x->block_type == 2u;
    /* a mixed block's long part: 36 lines (72 at 8 kHz), i.e. its first 2 (4) subbands */
    unsigned long_sb = x->mixed ? SFB_L[sr_index][mixed_long()] / 18u : 0u;
    if (short_blk)
        reorder(c, x);
    /* subbands above the last nonzero line need no transform: their output is the overlap, then zero. The alias
       butterflies only reach one subband further (boundaries above that see zeros on both sides). */
    unsigned nz = 0;
    for (int i = 575; i >= 0; i--)
        if (xr[c][i]) { nz = (unsigned)i / 18u + 1u; break; }
    unsigned al = short_blk ? long_sb : 32u;
    if (al > nz + 1u)
        al = nz + 1u;
    alias(c, al);
    if (nz && al > nz)
        nz++;                                   /* the boundary at nz spread into subband nz */
    for (unsigned sb = nz; sb < 32u; sb++)
        for (unsigned i = 0; i < 18u; i++) {
            hyb[i][sb] = ov[c][sb][i];
            ov[c][sb][i] = 0;
        }
    for (unsigned sb = 0; sb < nz; sb++) {
        unsigned bt = x->win_switch && !(x->mixed && sb < long_sb) ? x->block_type : 0u;
        if (bt == 2u)
            imdct_short(xr[c] + 18u * sb, ov[c][sb], sb);
        else
            imdct_long(xr[c] + 18u * sb, ov[c][sb], bt, sb);
    }
    for (unsigned t = 1; t < 18u; t += 2u)       /* frequency inversion */
        for (unsigned sb = 1; sb < 32u; sb += 2u)
            hyb[t][sb] = -hyb[t][sb];
    for (unsigned t = 0; t < 18u; t++)
        synth(c, hyb[t], pcm[c] + at + 32u * t);
}

/* ---- one frame ---------------------------------------------------------------------------------------- */
static int32_t ix[576];

/* decode the frame at ib_pos (header checked) into pcm[]; 1 = audio, 0 = no audio this frame */
static int decode_frame(const struct hdr *h)
{
    const uint8_t *f = ib + ib_pos;
    uint32_t si_len = mpeg1 ? (nch == 1u ? 17u : 32u) : (nch == 1u ? 9u : 17u);
    uint32_t off = 4u + (h->crc ? 2u : 0u);
    mode = h->mode;
    mode_ext = h->mode_ext;
    if (h->len < off + si_len) { ib_pos += 1; return 0; }
    struct br b = { f + off, 0, si_len * 8u };
    side_info(&b);
    uint32_t md_len = h->len - off - si_len;
    /* the reservoir: this frame's main data starts main_data_begin bytes back */
    int have = res_len >= main_data_begin;
    uint32_t start = have ? res_len - main_data_begin : 0u;
    if (res_len + md_len > RES_MAX) {           /* keep the last 511 bytes */
        uint32_t keep = res_len > 511u ? 511u : res_len, drop = res_len - keep;
        for (uint32_t i = 0; i < keep; i++) res[i] = res[drop + i];
        res_len = keep;
        start = have ? res_len - main_data_begin : 0u;
    }
    for (uint32_t i = 0; i < md_len; i++)
        res[res_len + i] = f[off + si_len + i];
    res_len += md_len;
    for (uint32_t i = 0; i < BR_PAD; i++) res[res_len + i] = 0;
    ib_pos += h->len;
    unsigned ngr0 = mpeg1 ? 2u : 1u;
    if (!have) {
        /* after a seek (or a broken stream): the reservoir reaches back past what we have. The frame still takes
           its place in time, as silence, so the sample count stays right; the filterbank state refills from the
           next frames, which the seek decodes before its target. */
        for (unsigned c = 0; c < nch; c++)
            for (uint32_t i = 0; i < ngr0 * 576u; i++)
                pcm[c][i] = 0;
        pcm_len = ngr0 * 576u;
        pcm_pos = 0;
        return 1;
    }
    struct br m = { res + start, 0, (res_len - start) * 8u };
    unsigned ngr = mpeg1 ? 2u : 1u;
    for (unsigned g = 0; g < ngr; g++) {
        for (unsigned c = 0; c < nch; c++) {
            uint32_t part_start = m.pos;
            if (mpeg1) scalefactors_mpeg1(&m, g, c);
            else scalefactors_lsf(&m, c);
            uint32_t end = part_start + gi[g][c].part23;
            if (end > m.end) { errors++; end = m.end; }
            huffman(&m, g, c, end, ix);
            requantise(g, c, ix);
        }
        stereo(g);
        for (unsigned c = 0; c < nch; c++)
            granule_out(g, c, 576u * g);
    }
    pcm_len = ngr * 576u;
    pcm_pos = 0;
    return 1;
}

/* ---- Xing / Info and LAME tag ---------------------------------------------------------------------------- */
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* the first frame: a Xing / Info tag in place of audio? (the tag sits right after the side information) */
/* iTunes' gapless tag, in an ID3v2 comment frame: the description "iTunSMPB", then hex fields
   " 00000000 DELAY PADDING TOTAL ..." (encoder delay, padding, original sample count; ASCII or UTF-16, so zero bytes
   are ignored while matching). Scanned while the ID3v2 tag is skipped; the fields are taken in the encoder's
   domain, like the LAME tag's (skip delay + the decoder delay) [?: no public statement on that point]. */
static const char SMPB[] = "iTunSMPB";
static uint8_t sm_state, sm_n, itun_ok;
static char sm_buf[96];
static uint32_t itun_delay, itun_pad, itun_total;

static void smpb_feed(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        /* core A feeds a cover as zeros (M-052), up to megabytes of them: sixteen at a time */
        while (n - i >= 16u && !p[i]) {
            uint32_t w[4];
            __builtin_memcpy(w, p + i, 16);     /* (unaligned loads: fine on the Cortex-M3) */
            if (w[0] | w[1] | w[2] | w[3])
                break;
            i += 16u;
        }
        if (i == n)
            break;
        uint8_t c = p[i];
        if (!c)
            continue;
        if (sm_state < 8u)
            sm_state = c == (uint8_t)SMPB[sm_state] ? (uint8_t)(sm_state + 1u) : (c == 'i' ? 1u : 0u);
        else if (sm_n < sizeof sm_buf)
            sm_buf[sm_n++] = (char)c;
    }
}

static void smpb_parse(void)
{
    uint32_t f[4] = { 0, 0, 0, 0 };             /* the 64-bit total keeps its low 32 bits */
    unsigned nf = 0, digits = 0;
    for (unsigned i = 0; i < sm_n && nf < 4u; i++) {
        char c = sm_buf[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v >= 0) {
            f[nf] = f[nf] << 4 | (uint32_t)v;
            digits++;
        } else if (digits) {
            nf++;
            digits = 0;
        }
    }
    if (digits && nf < 4u)
        nf++;
    if (nf == 4u && f[1] < 0x10000u && f[2] < 0x10000u) {
        itun_delay = f[1];
        itun_pad = f[2];
        itun_total = f[3];
        itun_ok = 1;
    }
}

static int xing(const struct hdr *h)
{
    const uint8_t *f = ib + ib_pos;
    uint32_t at = 4u + (h->mpeg1 ? (h->nch == 1u ? 17u : 32u) : (h->nch == 1u ? 9u : 17u));
    if (at + 8u > h->len)
        return 0;
    const uint8_t *x = f + at;
    if (!((x[0] == 'X' && x[1] == 'i' && x[2] == 'n' && x[3] == 'g') || (x[0] == 'I' && x[1] == 'n' && x[2] == 'f' && x[3] == 'o')))
        return 0;
    vbr = x[0] == 'X';
    uint32_t flags = be32(x + 4), p = 8;         /* (each field only as far as the frame goes) */
    if (flags & 1u) { if (at + p + 4u <= h->len) stream_frames = be32(x + p); p += 4; }
    if (flags & 2u) p += 4;
    if (flags & 4u) {
        if (at + p + 100u <= h->len) {
            for (unsigned i = 0; i < 100u; i++) toc[i] = x[p + i];
            have_toc = 1;
        }
        p += 100;
    }
    if (flags & 8u) p += 4;
    /* LAME extension: 9-byte version string, then at +21 the 12-bit delay and 12-bit padding. ffmpeg writes the same with
       its own name ("Lavc" or "Lavf") in front (M-054) */
    if (at + p + 24u <= h->len && x[p] == 'L' &&
        ((x[p + 1u] == 'A' && x[p + 2u] == 'M' && x[p + 3u] == 'E') ||
         (x[p + 1u] == 'a' && x[p + 2u] == 'v' && (x[p + 3u] == 'c' || x[p + 3u] == 'f')))) {
        const uint8_t *d = x + p + 21u;
        enc_delay = (uint32_t)d[0] << 4 | d[1] >> 4;
        enc_padding = (uint32_t)(d[1] & 15u) << 8 | d[2];
        lame_ok = 1;
    }
    return 1;
}

/* ---- module entry points ------------------------------------------------------------------------------- */
static int mp3_probe(const uint8_t *h, uint32_t len)
{
    struct hdr x;
    if (len >= 3u && h[0] == 'I' && h[1] == 'D' && h[2] == '3')
        return 50;
    if (len >= 4u && parse_hdr(h, &x))
        return 60;
    return 0;
}

static void reset_state(void)
{
    synth_init();
    res_len = 0;
    pcm_len = pcm_pos = 0;
    for (unsigned c = 0; c < 2u; c++) {
        for (unsigned sb = 0; sb < 32u; sb++)
            for (unsigned i = 0; i < 18u; i++) ov[c][sb][i] = 0;
        for (unsigned i = 0; i < 32u; i++) {
            for (unsigned j = 0; j < 16u; j++) vlo[c][j][i] = 0;
            for (unsigned j = 0; j < 17u; j++) vhi[c][j][i] = 0;
        }
        vblk[c] = 0;
    }
}

static int mp3_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    svc = s;
    ib_len = ib_pos = 0;
    ib_abs = svc->pos();
    ib_end = 0;
    rate = 0;
    nch = 0;
    stream_frames = 0;
    have_toc = 0;
    enc_delay = enc_padding = 0;
    lame_ok = itun_ok = 0;
    sm_state = sm_n = 0;
    vbr = 0;
    cbr_len = 0;
    errors = 0;
    out_count = 0;
    reset_state();
    if (!need(10))
        return COREB_DEC_ESHORT;
    int id3 = 0;
    while (need(10) && ib[ib_pos] == 'I' && ib[ib_pos + 1u] == 'D' && ib[ib_pos + 2u] == '3') {    /* ID3v2, or two in a row */
        const uint8_t *t = ib + ib_pos;         /* synchsafe size, optional footer */
        uint32_t sz = (uint32_t)(t[6] & 0x7Fu) << 21 | (uint32_t)(t[7] & 0x7Fu) << 14 |
                      (uint32_t)(t[8] & 0x7Fu) << 7 | (t[9] & 0x7Fu);
        sz += 10u + ((t[5] & 0x10u) ? 10u : 0u);
        id3 = 1;
        while (sz) {
            if (!need(1)) return COREB_DEC_ESHORT;
            uint32_t k = ib_len - ib_pos;
            if (k > sz) k = sz;
            smpb_feed(ib + ib_pos, k);
            ib_pos += k;
            sz -= k;
        }
    }
    if (id3)
        smpb_parse();
    struct hdr h;
    if (!find_frame(&h))
        return COREB_DEC_EFORMAT;
    rate = h.rate;
    sr_index = h.sri;
    nch = h.nch;
    mpeg1 = h.mpeg1;
    lsf = h.lsf;
    spf = mpeg1 ? 1152u : 576u;
    first_frame = ib_abs + ib_pos;
    if (need(h.len) && xing(&h)) {
        ib_pos += h.len;                        /* the tag frame is not audio */
        first_frame = ib_abs + ib_pos;
        if (find_frame(&h))
            first_frame = ib_abs + ib_pos;
    }
    cbr_len = h.len;
    cbr_kbps = h.kbps;                          /* from a checked header (the bytes at ib_pos may be no header) */
    if (!lame_ok && itun_ok) {
        enc_delay = itun_delay;
        enc_padding = itun_pad;
    }
    skip_front = enc_delay || enc_padding ? enc_delay + DECODER_DELAY : 0u;
    total_out = stream_frames ? stream_frames * spf : 0u;
    if (total_out && (enc_delay || enc_padding))
        total_out = total_out > enc_delay + enc_padding ? total_out - enc_delay - enc_padding : 0u;
    if (!lame_ok && itun_ok && itun_total)
        total_out = itun_total;                 /* the original length, exactly */
    info->rate = rate;
    info->channels = nch;
    info->bits = 16;                            /* nominal: the decoder delivers more than 16 bits */
    info->frames_lo = total_out;
    info->frames_hi = 0;
    return 0;
}

/* Q26 -> full-scale int32, clamped to the 27-bit range first (SSAT on the Cortex-M3) */
static inline int32_t out_sample(int32_t v)
{
#if defined(__ARM_FEATURE_SAT)
    v = __builtin_arm_ssat(v, 27);
#else
    if (v > 0x3FFFFFF) v = 0x3FFFFFF;
    if (v < -0x4000000) v = -0x4000000;
#endif
    return (int32_t)((uint32_t)v << 5);
}

static HOT int mp3_decode(int32_t *out, uint32_t max)
{
    for (;;) {
        if (total_out && out_count >= total_out)
            return COREB_DEC_END;
        if (pcm_pos >= pcm_len) {
            struct hdr h;
            if (!find_frame(&h))
                return COREB_DEC_END;
            if (!need(h.len))
                return COREB_DEC_END;           /* a cut last frame: the stream ends here */
            if (!decode_frame(&h))
                continue;
        }
        uint32_t avail = pcm_len - pcm_pos;
        if (skip_front) {
            uint32_t d = skip_front < avail ? skip_front : avail;
            skip_front -= d;
            pcm_pos += d;
            continue;
        }
        uint32_t n = avail < max ? avail : max;
        if (total_out && n > total_out - out_count)
            n = total_out - out_count;
        const int32_t *l = pcm[0] + pcm_pos, *r = pcm[1] + pcm_pos;
        if (nch == 2u)
            for (uint32_t i = 0; i < n; i++) {
                out[2u * i] = out_sample(l[i]);
                out[2u * i + 1u] = out_sample(r[i]);
            }
        else
            for (uint32_t i = 0; i < n; i++)
                out[i] = out_sample(l[i]);
        pcm_pos += n;
        out_count += n;
        return (int)n;
    }
}

/* Seek. CBR (no Xing tag, or LAME's "Info" tag): frame n starts at first_frame + n * the average frame size, give or
   take the padding byte, so landing a few bytes early and syncing forward finds exactly frame n: frame-exact. VBR
   (a "Xing" tag): the table of contents is only accurate to 1 % of the stream, the landing frame is estimated and
   the position may be off by up to that much (a frame index from the library scan will make it exact, later).
   Decoding starts early enough to refill the bit reservoir (up to 511 bytes back) and the filterbank state, and the
   samples before the target are dropped. */
static int mp3_seek(uint32_t frame, uint32_t *byte_pos, uint32_t *actual)
{
    uint32_t size = svc->size ? svc->size() : 0u;
    uint32_t trim = enc_delay || enc_padding ? enc_delay + DECODER_DELAY : 0u;
    uint32_t target = frame + trim;
    uint32_t audio_bytes = size > first_frame ? size - first_frame : 0u;
    uint32_t nframes = stream_frames ? stream_frames : (cbr_len ? audio_bytes / cbr_len : 0u);
    uint32_t avg = nframes ? audio_bytes / nframes : cbr_len;
    uint32_t back = 2u + (avg ? (511u + avg - 1u) / avg : 1u);
    uint32_t n = target / spf;
    if (nframes && n > nframes)
        n = nframes;                            /* past the end: decoding then ends at once */
    n = n > back ? n - back : 0u;
    uint32_t pos = first_frame;
    if (n && nframes && audio_bytes) {
        if (vbr && have_toc) {
            uint32_t pct = (uint32_t)((uint64_t)n * 100u / nframes);
            if (pct > 99u) pct = 99u;
            pos = first_frame + (uint32_t)((uint64_t)toc[pct] * audio_bytes / 256u);
            n = (uint32_t)((uint64_t)toc[pct] * nframes / 256u);       /* the frame that byte belongs to, roughly */
        } else {
            /* CBR: frames are (144 or 72) * bitrate / rate bytes on average (the padding bit makes up the fraction) */
            uint64_t at = (uint64_t)n * (mpeg1 ? 144u : 72u) * cbr_kbps * 1000u / rate;
            pos = first_frame + (uint32_t)(at > 4u ? at - 4u : 0u);       /* a few bytes early, then sync */
        }
    }
    if (size && pos > size)
        pos = size;                             /* never past the stream (a damaged Xing table, a cut file) */
    ib_len = ib_pos = 0;
    ib_abs = pos;
    ib_end = 0;
    reset_state();
    skip_front = target > n * spf ? target - n * spf : 0u;
    out_count = frame;
    *byte_pos = pos;
    *actual = frame;
    return 0;
}

static void mp3_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, mp3_probe, mp3_open, mp3_decode, mp3_seek, mp3_close,
};
