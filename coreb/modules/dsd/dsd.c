/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * DSD decoder module (core B; include/munix/coreb_module.h): DSF and DSDIFF files to PCM at 88.2 kHz (96 kHz for
 * the 48 kHz family), the rate the AP30 produces exactly (MUNIX specs audio.md: 176.4 kHz runs 0.68 % fast).
 *
 * File formats, from their published specifications:
 *   DSF (Sony, "DSF File Format Specification" 1.01), little-endian: a "DSD " chunk (28 bytes), a "fmt " chunk
 *     (format version 1, format id 0 = raw DSD, channel type, channel count, sampling frequency, bits per sample
 *     1 = LSB first in each byte / 8 = MSB first, sample count per channel, block size per channel 4096), then a
 *     "data" chunk whose 12-byte header counts in its size. The data is a sequence of block groups: one block per
 *     channel, channel 0 first; the last group is zero-padded, the sample count says where the audio ends.
 *   DSDIFF (Philips, "DSDIFF" 1.5), big-endian: a "FRM8" container of form type "DSD " holding local chunks
 *     ("FVER", "PROP" of type "SND " with "FS  " the rate, "CHNL" the channel count, "CMPR" the compression type,
 *     then the sound data "DSD " or "DST "); every chunk is padded to an even length. Uncompressed data interleaves
 *     one byte per channel, the first bit in time the most significant.
 *   Accepted: raw DSD (DST-compressed DSDIFF is refused), 1-2 channels, 64 or 128 x 44.1 / 48 kHz. DSD256 is
 *   refused until its cost is measured (docs/design_review.md A5).
 *
 * Conversion (filters from tools/dsdfilt.py, dsd_coef.h; Kaiser-window designs, 110 dB, flat to 20 kHz, nothing
 * aliased into 0 .. 20 kHz): per channel
 *   S1: the 1-bit stream through a 152-tap (DSD64) or 136-tap (DSD128) FIR decimating by 16, to 176.4 kHz (DSD64)
 *       or 352.8 kHz (DSD128). Computed with byte tables: tab[k][b] is the filter's response to the 8 bits of byte b
 *       at distance k bytes, so an output is one table lookup per 8 taps and no multiply. The tables are built at
 *       open() for the stream's bit order.
 *   S2 (DSD128 only): half-band, 27 taps (7 multiplies after folding), 352.8 -> 176.4 kHz.
 *   S3: half-band, 35 taps (9 multiplies), 176.4 -> 88.2 kHz.
 * Gain: a stream of all ones is full scale (int32 range); SA-CD's 0 dB (50 % modulation) is -6 dBFS, its
 * allowed peaks (+3 dB) are -3 dBFS, so nothing clips. Output: int32 per sample, MSB-aligned.
 *
 * Gapless: a stream gives exactly its sample count / decimation frames, and output frame k is the filters' output
 * after k frames of input, so the output lags the music by the chain's delay (11 frames for DSD64, 13 for DSD128,
 * ~0.13 ms). When the executive says a stream continues the previous one (module ABI 1.3, svc->continues) and the
 * previous one ended cleanly at the same rate and channel count, the filters keep their state: the delayed tail of
 * the previous file comes out at the start of this one and the join is sample-exact (only bytes past the last whole
 * output frame, < 4 x m per channel, are dropped). Otherwise the filters start from DSD silence (the idle pattern
 * 0x69): a stream starts with the filters' rise from silence, and the last ~0.13 ms of a file that nothing continues
 * stays in the filters.
 *
 * All state is in this module's data slot.
 */
#include <stdint.h>
#include "munix/coreb_module.h"
#include "dsd_coef.h"

#define HOT __attribute__((optimize("O2")))
#define OUT_MAX 256u                            /* output frames per decode step */
#define M_MAX 2u                                /* DSD128 */
#define NT1 (DSD_S1_TAPS_1 / 8u)                /* byte tables, DSD64 */
#define NT2 (DSD_S1_TAPS_2 / 8u)
#define NT_MAX (NT1 > NT2 ? NT1 : NT2)
#define BYTES_MAX (OUT_MAX * 4u * M_MAX)        /* input bytes per channel per step: 4 x m per output frame */
#define H1 (NT_MAX - 1u)                        /* byte history kept in front of the new bytes */
#define H2 (DSD_S2_TAPS - 1u)
#define H3 (DSD_S3_TAPS - 1u)
#define NSIDE2 (sizeof dsd_s2_side / sizeof dsd_s2_side[0])
#define NSIDE3 (sizeof dsd_s3_side / sizeof dsd_s3_side[0])
#define STAGE 8192u                             /* one DSF block group (2 x 4096) or interleaved DSDIFF bytes */
/* the chain's delay in output frames, rounded (worked in tenths of a frame): S1 delays (taps - 1) / 2 bits (32 or
 * 64 bits a frame), a half-band (taps - 1) / 2 samples (2 or 4 a frame). DSD64 10.9 -> 11, DSD128 12.8 -> 13. */
#define DELAY64 (((DSD_S1_TAPS_1 - 1u) * 5u / 32u + (H3 / 2u) * 5u + 5u) / 10u)
#define DELAY128 (((DSD_S1_TAPS_2 - 1u) * 5u / 64u + (H2 / 2u) * 10u / 4u + (H3 / 2u) * 5u + 5u) / 10u)
#define WARM 48u                                /* output frames decoded and dropped before a seek target */
#define SILENCE 0x69u                           /* DSD idle pattern: equal ones and zeros, nothing below 300 kHz */
#define BASE44 2822400u
#define BASE48 3072000u

_Static_assert(DSD_S2_TAPS % 4u == 3u && DSD_S3_TAPS % 4u == 3u, "half-band lengths");
_Static_assert(NSIDE2 == (DSD_S2_TAPS + 1u) / 4u && NSIDE3 == (DSD_S3_TAPS + 1u) / 4u, "half-band sides");
_Static_assert(DSD_S1_TAPS_1 % 8u == 0u && DSD_S1_TAPS_2 % 8u == 0u, "S1 in whole bytes");
_Static_assert(DELAY64 == 11u && DELAY128 == 13u, "the delays documented above");
_Static_assert(WARM > 2u * (DELAY128 + 1u), "warm-up covers the filters' memory");

static const struct coreb_svc *svc;
static int32_t tab[NT_MAX][256];
static uint8_t inb[2][H1 + BYTES_MAX];
static int32_t b1[2][H2 + OUT_MAX * 4u];      /* DSD128: S1 output, 352.8 kHz */
static int32_t b2[2][H3 + OUT_MAX * 2u];      /* S3 input, 176.4 kHz */
static uint8_t stage[STAGE];
static int32_t y[OUT_MAX];                      /* S3's output of one channel (the executive's stack is 4 KiB) */

static uint8_t is_dsf, lsb_first, channels, m, nt;
static uint8_t tab_m, tab_lsb;                  /* what tab[] was built for (0 = nothing yet) */
static uint32_t block;                          /* DSF: bytes per channel per block */
static uint32_t data_start;                     /* stream offset of the first data byte */
static uint32_t data_bytes;                     /* data bytes per channel the file holds (whole blocks for DSF) */
static uint32_t st_len, st_pos;                 /* staged bytes per channel, the next one to take */
static uint32_t taken;                          /* data bytes per channel taken so far */
static uint32_t audio_bytes;                    /* bytes per channel that are audio (DSF: the sample count) */
static uint32_t frames_total, frames_out, skip_out;
static uint8_t ended_clean, prev_m, prev_ch, prev_lsb;   /* the last stream ran to its end: may be continued */
static uint32_t prev_rate;

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
/* 64-bit sizes: anything past 4 GiB is clamped (stream offsets are 32-bit) */
static uint32_t le64c(const uint8_t *p) { return le32(p + 4) ? 0xFFFFFFFFu : le32(p); }
static uint32_t be64c(const uint8_t *p) { return be32(p) ? 0xFFFFFFFFu : be32(p + 4); }

#define ID(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static int dsd_probe(const uint8_t *h, uint32_t len)
{
    if (len >= 4u && be32(h) == ID('D', 'S', 'D', ' '))
        return 100;                             /* DSF */
    if (len >= 16u && be32(h) == ID('F', 'R', 'M', '8') && be32(h + 12) == ID('D', 'S', 'D', ' '))
        return 100;                             /* DSDIFF */
    return 0;
}

static void build_tables(void)
{
    const int32_t *h = m == 1u ? dsd_s1_1 : dsd_s1_2;
    if (tab_m == m && tab_lsb == lsb_first)
        return;
    /* byte k back from the newest holds bits at taps 8k .. 8k + 7, its last bit in time at tap 8k */
    for (unsigned k = 0; k < nt; k++)
        for (unsigned b = 0; b < 256u; b++) {
            int32_t s = 0;
            for (unsigned j = 0; j < 8u; j++) {           /* j = 0: the first bit in time */
                unsigned bit = lsb_first ? (b >> j) & 1u : (b >> (7u - j)) & 1u;
                int32_t c = h[8u * k + 7u - j];
                s += bit ? c : -c;
            }
            tab[k][b] = s;
        }
    tab_m = m;
    tab_lsb = lsb_first;
}

/* the filters back to silence and the input to `taken` bytes per channel */
static void restart(uint32_t at)
{
    for (unsigned c = 0; c < 2u; c++) {
        for (unsigned i = 0; i < H1; i++) inb[c][i] = lsb_first ? 0x96u : SILENCE;   /* the same pattern in time */
        for (unsigned i = 0; i < H2; i++) b1[c][i] = 0;
        for (unsigned i = 0; i < H3; i++) b2[c][i] = 0;
    }
    taken = at;
    st_len = st_pos = 0;
}

/* DSF, after the 4-byte id "DSD " */
static int open_dsf(void)
{
    uint8_t h[52];
    if (svc->read(h, 24) != 24u)                /* the rest of the "DSD " chunk */
        return COREB_DEC_ESHORT;
    uint32_t csize = le64c(h);
    if (csize < 28u)
        return COREB_DEC_ECORRUPT;
    if (csize > 28u && svc->skip(csize - 28u) != csize - 28u)
        return COREB_DEC_ESHORT;
    if (svc->read(h, 52) != 52u)
        return COREB_DEC_ESHORT;
    if (be32(h) != ID('f', 'm', 't', ' '))
        return COREB_DEC_ECORRUPT;
    uint32_t fsize = le64c(h + 4);
    if (fsize < 52u)
        return COREB_DEC_ECORRUPT;
    uint32_t version = le32(h + 12), fmt = le32(h + 16), ch = le32(h + 24), rate = le32(h + 28),
             bits = le32(h + 32), count = le32(h + 36), count_hi = le32(h + 40);
    block = le32(h + 44);
    if (fsize > 52u && svc->skip(fsize - 52u) != fsize - 52u)
        return COREB_DEC_ESHORT;
    if (version != 1u || fmt != 0u || ch < 1u || ch > 2u || (bits != 1u && bits != 8u) || block < 8u ||
        block > STAGE / ch || block % 8u)
        return COREB_DEC_EFORMAT;
    channels = (uint8_t)ch;
    lsb_first = bits == 1u;
    for (int guard = 0; guard < 16; guard++) {
        if (svc->read(h, 12) != 12u)
            return COREB_DEC_ESHORT;
        uint32_t size = le64c(h + 4);
        if (size < 12u)
            return COREB_DEC_ECORRUPT;
        if (be32(h) == ID('d', 'a', 't', 'a')) {
            data_start = svc->pos();
            uint32_t total = svc->size ? svc->size() : 0xFFFFFFFFu;
            uint32_t avail = total > data_start ? total - data_start : 0u, n = size - 12u;
            if (n > avail) n = avail;
            data_bytes = n / (block * ch) * block;          /* whole block groups, per channel */
            /* samples of one bit: more than 32 bits hold after 25 minutes. A partial last byte is dropped */
            audio_bytes = count_hi > 7u ? 0xFFFFFFFFu : count_hi << 29 | count >> 3;
            if (audio_bytes > data_bytes) audio_bytes = data_bytes;
            is_dsf = 1;
            return (int)(rate & 0x7FFFFFFFu);
        }
        if (svc->skip(size - 12u) != size - 12u)
            return COREB_DEC_ESHORT;
    }
    return COREB_DEC_ECORRUPT;
}

/* DSDIFF, after the 4-byte id "FRM8" */
static int open_dff(void)
{
    uint8_t h[12];
    uint32_t rate = 0, ch = 0, cmpr = ID('D', 'S', 'D', ' ');
    if (svc->read(h, 12) != 12u)                /* container size, form type */
        return COREB_DEC_ESHORT;
    if (be32(h + 8) != ID('D', 'S', 'D', ' '))
        return COREB_DEC_EFORMAT;
    for (int guard = 0; guard < 64; guard++) {
        if (svc->read(h, 12) != 12u)
            return COREB_DEC_ESHORT;
        uint32_t id = be32(h), size = be64c(h + 4), pad = size & 1u;
        if (id == ID('P', 'R', 'O', 'P')) {
            if (size < 4u)
                return COREB_DEC_ECORRUPT;
            if (svc->read(h, 4) != 4u)
                return COREB_DEC_ESHORT;
            if (be32(h) != ID('S', 'N', 'D', ' '))
                return COREB_DEC_EFORMAT;
            uint32_t left = size - 4u;
            while (left >= 12u) {
                if (svc->read(h, 12) != 12u)
                    return COREB_DEC_ESHORT;
                left -= 12u;
                uint32_t sid = be32(h), ssize = be64c(h + 4), used = 0;
                if (ssize > left)
                    return COREB_DEC_ECORRUPT;
                uint32_t full = ssize + (ssize & 1u) <= left ? ssize + (ssize & 1u) : ssize;
                if (sid == ID('F', 'S', ' ', ' ') && ssize >= 4u) {
                    if (svc->read(h, 4) != 4u) return COREB_DEC_ESHORT;
                    rate = be32(h);
                    used = 4;
                } else if (sid == ID('C', 'H', 'N', 'L') && ssize >= 2u) {
                    if (svc->read(h, 2) != 2u) return COREB_DEC_ESHORT;
                    ch = (uint32_t)h[0] << 8 | h[1];
                    used = 2;
                } else if (sid == ID('C', 'M', 'P', 'R') && ssize >= 4u) {
                    if (svc->read(h, 4) != 4u) return COREB_DEC_ESHORT;
                    cmpr = be32(h);
                    used = 4;
                }
                if (full > used && svc->skip(full - used) != full - used)
                    return COREB_DEC_ESHORT;
                left -= full;
            }
            if (left + pad && svc->skip(left + pad) != left + pad)
                return COREB_DEC_ESHORT;
            continue;
        }
        if (id == ID('D', 'S', 'T', ' '))
            return COREB_DEC_EFORMAT;           /* DST compression: not supported */
        if (id == ID('D', 'S', 'D', ' ')) {
            if (cmpr != ID('D', 'S', 'D', ' ') || ch < 1u || ch > 2u)
                return COREB_DEC_EFORMAT;
            data_start = svc->pos();
            uint32_t total = svc->size ? svc->size() : 0xFFFFFFFFu;
            uint32_t avail = total > data_start ? total - data_start : 0u;
            if (size > avail) size = avail;
            channels = (uint8_t)ch;
            lsb_first = 0;
            block = 0;
            data_bytes = audio_bytes = size / ch;
            is_dsf = 0;
            return (int)(rate & 0x7FFFFFFFu);
        }
        uint32_t skip = size + pad;
        if (skip < size || svc->skip(skip) != skip)
            return COREB_DEC_ESHORT;
    }
    return COREB_DEC_ECORRUPT;
}

static int dsd_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    uint8_t h[4];
    svc = s;
    if (svc->read(h, 4) != 4u)
        return COREB_DEC_ESHORT;
    int r = be32(h) == ID('D', 'S', 'D', ' ') ? open_dsf() : be32(h) == ID('F', 'R', 'M', '8') ? open_dff()
                                                                                             : COREB_DEC_EFORMAT;
    if (r < 0)
        return r;
    uint32_t rate = (uint32_t)r, base = rate % BASE44 == 0u ? BASE44 : rate % BASE48 == 0u ? BASE48 : 0u;
    uint32_t mul = base ? rate / base : 0u;
    if (mul != 1u && mul != 2u) {
        if (mul == 4u && svc->log)
            svc->log("DSD256: not supported yet");
        return COREB_DEC_EFORMAT;
    }
    m = (uint8_t)mul;
    nt = (uint8_t)(m == 1u ? NT1 : NT2);
    int carry = ended_clean && svc->abi >= 0x00010003u && svc->continues && svc->continues() && m == prev_m &&
                channels == prev_ch && rate == prev_rate;
    ended_clean = 0;
    build_tables();
    frames_total = audio_bytes / (4u * m);
    frames_out = 0;
    skip_out = 0;
    if (carry) {                                /* keep the filters: the join is sample-exact */
        if (lsb_first != prev_lsb)
            for (unsigned c = 0; c < channels; c++)
                for (unsigned i = 0; i < H1; i++) {
                    uint8_t b = inb[c][i], r = 0;
                    for (unsigned j = 0; j < 8u; j++) r = (uint8_t)(r | ((b >> j) & 1u) << (7u - j));
                    inb[c][i] = r;              /* the history in the new stream's bit order */
                }
        taken = 0;
        st_len = st_pos = 0;
    } else {
        restart(0);
    }
    prev_m = m;
    prev_ch = channels;
    prev_lsb = lsb_first;
    prev_rate = rate;
    info->rate = rate / (32u * m);
    info->channels = channels;
    info->bits = 1;
    info->frames_lo = frames_total;
    info->frames_hi = 0;
    return 0;
}

/* next n bytes per channel into inb[c][H1 ..]: the file's audio, then silence; 0 = the input ended early
 * (a cut file or an aborted read: what was delivered is kept and the stream ends there) */
static int take_bytes(uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        if (taken >= audio_bytes) {
            uint8_t sil = lsb_first ? 0x96u : SILENCE;
            for (unsigned c = 0; c < channels; c++)
                for (uint32_t i = done; i < n; i++) inb[c][H1 + i] = sil;
            return 1;
        }
        if (st_pos >= st_len) {
            uint32_t want, got;
            if (is_dsf) {
                want = block * channels;        /* one block group */
                got = svc->read(stage, want);
                if (got != want)
                    return 0;
                st_len = block;
            } else {
                uint32_t per = STAGE / channels, left = data_bytes - taken;
                if (per > left) per = left;
                want = per * channels;
                got = svc->read(stage, want);
                st_len = got / channels;
                if (!st_len)
                    return 0;
            }
            st_pos = 0;
        }
        uint32_t k = st_len - st_pos, need = n - done, aud = audio_bytes - taken;
        if (k > need) k = need;
        if (k > aud) k = aud;
        for (unsigned c = 0; c < channels; c++) {
            uint8_t *d = &inb[c][H1 + done];
            if (is_dsf) {
                const uint8_t *s = &stage[c * block + st_pos];
                for (uint32_t i = 0; i < k; i++) d[i] = s[i];
            } else {
                const uint8_t *s = &stage[st_pos * channels + c];
                for (uint32_t i = 0; i < k; i++, s += channels) d[i] = s[0];
            }
        }
        st_pos += k;
        taken += k;
        done += k;
    }
    return 1;
}

/* S1: n outputs, 2 bytes per output; in = the newest byte of the first output's window */
#define LK(k) t[(k) * 256 + in[-(k)]]
static HOT void s1_run(const uint8_t *in, int32_t *o, uint32_t n)
{
    const int32_t *t = &tab[0][0];
    if (nt == NT1) {
        for (uint32_t j = 0; j < n; j++, in += 2)
            o[j] = LK(0) + LK(1) + LK(2) + LK(3) + LK(4) + LK(5) + LK(6) + LK(7) + LK(8) + LK(9) + LK(10) +
                   LK(11) + LK(12) + LK(13) + LK(14) + LK(15) + LK(16) + LK(17) + LK(18);
    } else {
        for (uint32_t j = 0; j < n; j++, in += 2)
            o[j] = LK(0) + LK(1) + LK(2) + LK(3) + LK(4) + LK(5) + LK(6) + LK(7) + LK(8) + LK(9) + LK(10) +
                   LK(11) + LK(12) + LK(13) + LK(14) + LK(15) + LK(16);
    }
}
_Static_assert(NT1 == 19u && NT2 == 17u, "s1_run's unrolled sums follow dsd_coef.h");

/* half-band decimation by 2: n outputs from x[0 .. 2n + taps - 2] (taps = 4 * NS - 1), the taps unrolled */
#define HB_TAP(t) acc += (int64_t)side[t] * (w[-(2 * (t) + 1)] + w[2 * (t) + 1])
static HOT void hb7(const int32_t *x, int32_t *o, uint32_t n)
{
    const int32_t *side = dsd_s2_side;
    for (uint32_t i = 0; i < n; i++, x += 2) {
        const int32_t *w = x + 13;
        int64_t acc = (int64_t)DSD_S2_CENTRE * w[0] + ((int64_t)1 << (DSD_HB_Q - 1));
        HB_TAP(0); HB_TAP(1); HB_TAP(2); HB_TAP(3); HB_TAP(4); HB_TAP(5); HB_TAP(6);
        o[i] = (int32_t)(acc >> DSD_HB_Q);
    }
}
static HOT void hb9(const int32_t *x, int32_t *o, uint32_t n)
{
    const int32_t *side = dsd_s3_side;
    for (uint32_t i = 0; i < n; i++, x += 2) {
        const int32_t *w = x + 17;
        int64_t acc = (int64_t)DSD_S3_CENTRE * w[0] + ((int64_t)1 << (DSD_HB_Q - 1));
        HB_TAP(0); HB_TAP(1); HB_TAP(2); HB_TAP(3); HB_TAP(4); HB_TAP(5); HB_TAP(6); HB_TAP(7); HB_TAP(8);
        o[i] = (int32_t)(acc >> DSD_HB_Q);
    }
}
_Static_assert(NSIDE2 == 7u && NSIDE3 == 9u, "hb7 / hb9 follow dsd_coef.h");

/* n output frames (n <= OUT_MAX) into out; 0 = the input ended early */
static HOT int run(int32_t *out, uint32_t n)
{
    uint32_t nb = n * 4u * m;
    if (!take_bytes(nb))
        return 0;
    for (unsigned c = 0; c < channels; c++) {
        if (m == 1u) {
            s1_run(&inb[c][H1 + 1u], &b2[c][H3], 2u * n);
        } else {
            s1_run(&inb[c][H1 + 1u], &b1[c][H2], 4u * n);
            hb7(b1[c], &b2[c][H3], 2u * n);
            for (unsigned i = 0; i < H2; i++) b1[c][i] = b1[c][4u * n + i];
        }
        hb9(b2[c], y, n);
        int32_t *d = out + c;
        for (uint32_t i = 0; i < n; i++, d += channels) {   /* Q28 -> int32 full scale, saturated */
            int32_t v = y[i];
            v = v > 0x0FFFFFFF ? 0x0FFFFFFF : v < -0x10000000 ? -0x10000000 : v;
            *d = (int32_t)((uint32_t)v << 3);
        }
        for (unsigned i = 0; i < H1; i++) inb[c][i] = inb[c][nb + i];
        for (unsigned i = 0; i < H3; i++) b2[c][i] = b2[c][2u * n + i];
    }
    return 1;
}

static int dsd_decode(int32_t *out, uint32_t max)
{
    if (!svc)
        return COREB_DEC_END;
    while (skip_out) {                          /* the warm-up before a seek target */
        uint32_t k = skip_out < max ? skip_out : max;
        if (k > OUT_MAX) k = OUT_MAX;
        if (!k || !run(out, k)) {
            frames_total = frames_out;
            return COREB_DEC_END;
        }
        skip_out -= k;
    }
    uint32_t n = frames_total - frames_out;
    if (n > max) n = max;
    if (n > OUT_MAX) n = OUT_MAX;
    if (!n) {
        ended_clean = 1;                        /* every frame given: the next stream may continue this one */
        return COREB_DEC_END;
    }
    if (!run(out, n)) {
        frames_total = frames_out;              /* cut file or aborted: end here */
        return COREB_DEC_END;
    }
    frames_out += n;
    return (int)n;
}

static int dsd_seek(uint32_t frame, uint32_t *byte_pos, uint32_t *actual)
{
    if (!svc)
        return COREB_DEC_EFORMAT;
    if (frame > frames_total)
        frame = frames_total;
    uint32_t from = frame > WARM ? frame - WARM : 0u;
    uint32_t at = from * 4u * m;                /* bytes per channel */
    uint32_t pos;
    if (is_dsf) {
        uint32_t g = at / block;                /* restart at a block group */
        at = g * block;
        pos = data_start + g * block * channels;
    } else {
        pos = data_start + at * channels;
    }
    uint32_t start_frame = at / (4u * m);       /* exact: a block is a multiple of 8 bytes */
    restart(at);
    skip_out = frame - start_frame;             /* pipeline output r is output frame start_frame + r */
    ended_clean = 0;
    frames_out = frame;
    *byte_pos = pos;
    *actual = frame;
    return 0;
}

static void dsd_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, dsd_probe, dsd_open, dsd_decode, dsd_seek, dsd_close,
};
