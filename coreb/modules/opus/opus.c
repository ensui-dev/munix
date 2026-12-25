/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Opus decoder module for core B (MUNIX specs decisions.md D-036, F-007): Ogg Opus files (IETF RFC 7845) through
 * opus_ogg.c, CELT-only packets through our own CELT decoder (celt_dec.h, RFC 6716 § 4.3).
 *
 * Supported: channel mapping family 0, and family 1 with one stream (opus_ogg.h); one or two channels out (a mono
 * stream gives one channel, the player handles it), 48 kHz.
 *
 * Not yet: SILK and hybrid packets. A stream that starts with one is refused in open() (COREB_DEC_EFORMAT: the
 * player marks the track unsupported and moves on); one that changes to SILK or hybrid later plays up to there and
 * then decode() returns COREB_DEC_EFORMAT. So nothing is ever decoded after a SILK or hybrid packet, and RFC 6716
 * § 4.5.2's CELT reset around mode changes never comes into play. Seeking: not yet (the entry has no seek(): the
 * executive answers "unsupported" and keeps playing).
 *
 * Timing (RFC 7845 § 4.2, § 4.4): opus_ogg gives, per packet, the decoded samples to drop from its front (pre-skip)
 * and how many to play after them (end trimming); dropped samples are still decoded (the decoder converges on them).
 * The output gain (§ 5.1, dB in Q7.8) is applied as 2^(gain log2(10) / 5120) in fixed point (exact when 0).
 *
 * Decoding goes one Opus frame (at most 20 ms) at a time from the packet the Ogg layer keeps in its buffer, so the
 * PCM buffer holds one frame, not a whole 120 ms packet. open() reads the two header packets and the first audio
 * packet (to see its mode), nothing more.
 */
#include <stdint.h>
#include "munix/coreb_module.h"
#include "celt_dec.h"
#include "celt_fixed.h"
#include "opus_ogg.h"


#define GAIN_Q24_PER_Q8 713378626               /* log2(10) / 5120 in Q24, times 2^16: dB Q7.8 -> log2 Q24 */

static const struct coreb_svc *svc;
static uint8_t ogg_buf[OGG_BUF_SIZE];
static struct opus_ogg oo;
static struct celt_decoder celt;
static int16_t pcm[CELT_MAX_N * 2];             /* one decoded frame, dec_ch interleaved */

static struct opus_ogg_packet pkt;              /* the packet being decoded (its bytes stay in ogg_buf) */
static int have_pkt, frame_k;                   /* ... and its next frame */
static uint32_t skip_left, keep_left;           /* its samples still to drop, then to play */
static uint32_t out_pos, out_end;               /* the current frame's samples to emit: [out_pos, out_end) */
static uint8_t dec_ch, out_ch, chan_map[2];     /* decoded channels; output channel -> decoded (255: silence) */
static int stop;                                /* 0, or what decode() reports from now on (EFORMAT, ECORRUPT) */
static int32_t gain_m;                          /* the output gain: gain_m 2^-gain_sh (Q30 mantissa) */
static int gain_sh, gain_unity;

static int opus_probe(const uint8_t *h, uint32_t len)
{
    if (len < 4u || h[0] != 'O' || h[1] != 'g' || h[2] != 'g' || h[3] != 'S') return 0;
    /* the identification header alone on the first page: 27 header bytes + 1 lacing value, then "OpusHead" */
    if (len >= 36u) {
        static const char m[8] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
        for (int i = 0; i < 8; i++)
            if (h[28 + i] != (uint8_t)m[i]) return 0;
        return 100;
    }
    return 40;                                  /* an Ogg file; the codec is not visible in so few bytes */
}

static void set_gain(int16_t g)
{
    gain_unity = g == 0;
    int e;
    gain_m = celt_exp2((int32_t)(((int64_t)g * GAIN_Q24_PER_Q8) >> 16), &e);
    gain_sh = 14 - e;                            /* int16 x Q30 mantissa 2^e -> MSB-aligned int32 (x 2^16) */
}

static int32_t scale(int32_t s)
{
    if (gain_unity) return s * 65536;
    int64_t v = (int64_t)s * gain_m;
    if (gain_sh > 62) v = 0;
    else if (gain_sh > 0) v = (v + ((int64_t)1 << (gain_sh - 1))) >> gain_sh;
    else v *= (int64_t)1 << -gain_sh;
    return celt_sat32(v);
}

/* the next audio packet into pkt; 1, 0 at the end, or a COREB_DEC_* error (also kept in `stop`) */
static int next_packet(void)
{
    int r = opus_ogg_next(&oo, &pkt);
    if (r < 0) return stop = COREB_DEC_ECORRUPT;
    if (r == 0) return 0;
    if (pkt.pk.mode != OPUS_MODE_CELT) {
        if (svc && svc->log) svc->log("opus: a SILK or hybrid packet: not supported yet");
        return stop = COREB_DEC_EFORMAT;
    }
    have_pkt = 1;
    frame_k = 0;
    skip_left = pkt.skip;
    keep_left = pkt.keep;
    return 1;
}

static int opus_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    svc = s;
    have_pkt = 0;
    frame_k = 0;
    out_pos = out_end = 0;
    stop = 0;
    int r = opus_ogg_open(&oo, s->read, ogg_buf);
    if (r == OO_EFORMAT) return COREB_DEC_EFORMAT;
    if (r == OO_ESHORT) return COREB_DEC_ESHORT;
    if (r) return COREB_DEC_ECORRUPT;
    const struct opus_head *h = &oo.head;
    out_ch = h->channels;
    dec_ch = h->family == 0u ? h->channels : (uint8_t)(1u + h->coupled);
    chan_map[0] = h->map[0];
    chan_map[1] = h->channels > 1u ? h->map[1] : 255u;
    set_gain(h->gain_q8);
    celt_reset(&celt);                           /* a new stream (svc->continues is not used: no gapless join yet) */
    /* RFC 8251 § 10: a decoder that mixes the two coded channels into one (a mono stream) may skip the phase flag of
       intensity-coded bands, whose inverted side would otherwise cancel in the mean */
    celt.phase_inversion = dec_ch == 2;
    r = next_packet();                           /* the first audio packet: its mode decides; it is kept */
    if (r < 0) return r;
    info->rate = 48000;
    info->channels = out_ch;
    info->bits = 16;                             /* what the CELT layer delivers */
    info->frames_lo = info->frames_hi = 0;      /* unknown until the last page's granule is read (with seeking) */
    return 0;
}

/* the next frame's samples to emit; 1, 0 at the end, or a COREB_DEC_* error */
static int next_frame(void)
{
    static const uint8_t end_band[5] = {13, 17, 17, 19, 21};     /* NB, MB, WB, SWB, FB */
    for (;;) {
        if (!have_pkt || frame_k >= pkt.pk.nframes) {
            have_pkt = 0;
            int r = next_packet();
            if (r <= 0) return r;
        }
        const uint32_t n = pkt.pk.frame_samples;
        int lm = 0;
        while ((120u << lm) < n) lm++;
        struct ec_dec ec;
        uint32_t len = pkt.pk.len[frame_k];
        ec_dec_init(&ec, pkt.data + pkt.pk.off[frame_k], len);
        if (celt_decode_frame(&celt, &ec, len, lm, pkt.pk.stereo + 1, 0, end_band[pkt.pk.bandwidth], pcm, dec_ch))
            return stop = COREB_DEC_ECORRUPT;    /* not reached: the packet parser gives valid parameters */
        frame_k++;
        uint32_t s = skip_left < n ? skip_left : n;
        skip_left -= s;
        uint32_t k = keep_left < n - s ? keep_left : n - s;
        keep_left -= k;
        out_pos = s;
        out_end = s + k;
        if (k) return 1;
    }
}

static int opus_decode(int32_t *out, uint32_t max_frames)
{
    if (!svc) return COREB_DEC_EFORMAT;
    uint32_t n = 0;
    while (n < max_frames) {
        if (out_pos == out_end && (stop || next_frame() <= 0)) break;
        uint32_t take = out_end - out_pos;
        if (take > max_frames - n) take = max_frames - n;
        int32_t *o = out + n * out_ch;
        const int16_t *src = pcm + out_pos * dec_ch;
        for (uint32_t t = 0; t < take; t++, o += out_ch, src += dec_ch)
            for (unsigned c = 0; c < out_ch; c++) o[c] = chan_map[c] == 255u ? 0 : scale(src[chan_map[c]]);
        out_pos += take;
        n += take;
    }
    if (n) return (int)n;                        /* what came before an error plays first */
    return stop ? stop : COREB_DEC_END;
}

static void opus_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, opus_probe, opus_open, opus_decode, 0, opus_close,
};
