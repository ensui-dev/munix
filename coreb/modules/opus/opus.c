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
 * § 4.5.2's CELT reset around mode changes never comes into play.
 *
 * Length and seeking (RFC 7845 § 4.4-4.6), through svc->read_at, each with a fixed number of reads (OPEN_READS,
 * SEEK_READS) so that no stream, however damaged, holds core A longer: open() reads the first audio page (the
 * initial granule position, § 4.5) and the last page (the final one, § 4.4), which give the exact length. seek()
 * finds the latest page at least 400 ms (PREROLL; § 4.6 asks for 80 ms) before the target by a bisection; the input
 * restarts there, whole packets up to 400 ms before the target are passed without decoding, and the decoder starts
 * from its reset state on the rest, whose samples before the target are dropped. A pre-roll that begins within a
 * second of the start, a stream the bisection cannot read, or a budget spent without a page found restarts from the
 * first audio page instead (the same, from further back; with no page found far into a long stream, the input is
 * then read up to the target); a target in the first PREROLL frames is decoded from the start in full. So *actual
 * is always the frame asked for.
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
/* RFC 7845 § 4.6 asks for at least 80 ms. Our decoder, started from its reset state that early, still differs from
   a decode of the whole stream by 20-37 dB (SNR) over the first 300 ms after the target: the coarse energies
   converge slowly. Measured (the worst first 20 ms after the target over 30 random targets; a 240 s libopus file at
   128 kbit/s / the CELT test vectors 01, 07 and 11 as one stream):
     80 ms 25.4 / 19.8 dB, 200 ms 61.3 / 35.0, 300 ms 78.3 / 40.7, 400 ms 85.7 / 94.5, 600 ms 93.6 / bit for bit.
   400 ms puts every target far below the codec's own error (about 45 dB from the source at 128 kbit/s). The cost
   is the decoding at a seek or a resume: in ap30emu 139-149 ms of core B at 100 MHz for long.opus (88 kbit/s; it was
   253-272 ms before the faster decoder; a shorter pre-roll saves in proportion, at 40.7 dB on the vectors for 300 ms).
   Not yet measured on the device. */
#define PREROLL 19200u
#define OPEN_READS 12u                          /* read_at calls open() may make (each up to ACCESS_CAP bytes) */
#define SEEK_READS 32u                          /* ... and seek() */
#define ACCESS_CAP (OGG_FRAG_MAX + OGG_HDR_MAX) /* the part of ogg_buf free while no packet is held */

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
static uint32_t total;                          /* output frames in the stream, 0 = unknown */
static int seeking;                             /* packets before seek_d are being passed or dropped */
static int seek_pass;                           /* ... and those before the pre-roll passed without decoding */
static uint64_t seek_d;                         /* the target, as samples decoded from the stream's start */
static uint32_t nodec;                          /* the current packet's samples [0, nodec) are not decoded */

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
    for (;;) {
        int r = opus_ogg_next(&oo, &pkt);
        if (r < 0) return stop = COREB_DEC_ECORRUPT;
        if (r == 0) return 0;
        skip_left = pkt.skip;
        keep_left = pkt.keep;
        nodec = 0;
        if (seeking) {
            uint64_t end = pkt.start + pkt.samples;
            if (seek_pass && end + PREROLL <= seek_d) continue;   /* before the pre-roll: passed, not decoded */
            uint32_t want = seek_d > pkt.start ? (uint32_t)(seek_d - pkt.start) : 0u;   /* < samples + PREROLL */
            if (want > skip_left) {              /* drop up to the target, keep what the stream keeps after it */
                uint32_t kept_end = skip_left + keep_left;
                skip_left = want < pkt.samples ? want : pkt.samples;
                keep_left = kept_end > skip_left ? kept_end - skip_left : 0u;
            }
            nodec = seek_pass && want > PREROLL ? want - PREROLL : 0u;
            if (end > seek_d) seeking = 0;
        }
        if (pkt.pk.mode != OPUS_MODE_CELT) {
            if (svc && svc->log) svc->log("opus: a SILK or hybrid packet: not supported yet");
            return stop = COREB_DEC_EFORMAT;
        }
        have_pkt = 1;
        frame_k = 0;
        return 1;
    }
}

static int opus_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    svc = s;
    have_pkt = 0;
    frame_k = 0;
    out_pos = out_end = 0;
    stop = 0;
    total = 0;
    seeking = seek_pass = 0;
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
    /* the length: between the headers and the first audio packet, ogg_buf holds no packet (ACCESS_CAP) */
    if (s->abi >= 0x00010005u && s->read_at && s->size) {
        struct oo_access a = { s->read_at, ogg_buf, ACCESS_CAP, s->size(), OPEN_READS, 0, 0 };
        uint64_t last;
        if (opus_ogg_survey(&oo, &a, &last) && last > oo.init_gran + h->preskip) {
            uint64_t n = last - oo.init_gran - h->preskip;
            total = n > 0xFFFFFFFFu ? 0u : (uint32_t)n;
        }
    }
    r = next_packet();                           /* the first audio packet: its mode decides; it is kept */
    if (r < 0) return r;
    info->rate = 48000;
    info->channels = out_ch;
    info->bits = 16;                             /* what the CELT layer delivers */
    info->frames_lo = total;                     /* 0: unknown (no read_at, or the survey could not tell) */
    info->frames_hi = 0;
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
        if ((uint32_t)(frame_k + 1) * n > nodec) {   /* frames that end before the pre-roll are not decoded */
            int lm = 0;
            while ((120u << lm) < n) lm++;
            struct ec_dec ec;
            uint32_t len = pkt.pk.len[frame_k];
            ec_dec_init(&ec, pkt.data + pkt.pk.off[frame_k], len);
            if (celt_decode_frame(&celt, &ec, len, lm, pkt.pk.stereo + 1, 0, end_band[pkt.pk.bandwidth], pcm,
                                  dec_ch))
                return stop = COREB_DEC_ECORRUPT;    /* not reached: the packet parser gives valid parameters */
        }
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
        if (gain_unity && dec_ch == out_ch && chan_map[0] == 0u && (out_ch == 1u || chan_map[1] == 1u)) {
            /* the usual case: the channels as decoded, no gain (a word a sample, no per-sample tests) */
            for (uint32_t t = 0, e = take * out_ch; t < e; t++) o[t] = (int32_t)((uint32_t)(int32_t)src[t] << 16);
        } else {
            for (uint32_t t = 0; t < take; t++, o += out_ch, src += dec_ch)
                for (unsigned c = 0; c < out_ch; c++) o[c] = chan_map[c] == 255u ? 0 : scale(src[chan_map[c]]);
        }
        out_pos += take;
        n += take;
    }
    if (n) return (int)n;                        /* what came before an error plays first */
    return stop ? stop : COREB_DEC_END;
}

/* RFC 7845 § 4.6 (the file comment): restart the input at a page PREROLL or more before the target, or at the first
   audio page; the frames before the target are dropped as they come (pre-roll: PREROLL) */
static int opus_seek(uint32_t frame, uint32_t *byte_pos, uint32_t *actual)
{
    if (!svc) return COREB_DEC_EFORMAT;
    if (total && frame > total) frame = total;
    uint64_t d = (uint64_t)frame + oo.head.preskip;
    uint32_t off = 0;
    uint64_t g = 0;
    int found = 0;
    if (d >= PREROLL && svc->abi >= 0x00010005u && svc->read_at && svc->size) {
        struct oo_access a = { svc->read_at, ogg_buf, ACCESS_CAP, svc->size(), SEEK_READS, 0, 0 };
        found = opus_ogg_find(&oo, &a, oo.init_gran + d - PREROLL, &off, &g);
    }
    if (found) {
        opus_ogg_restart_at(&oo, off, g);
    } else {
        opus_ogg_restart(&oo);
        off = oo.ogg.base;
    }
    celt_reset(&celt);
    celt.phase_inversion = dec_ch == 2;
    have_pkt = 0;
    frame_k = 0;
    out_pos = out_end = 0;
    stop = 0;
    seeking = d > 0;
    seek_d = d;
    /* § 4.6: a pre-roll that would begin before the first frame (in the pre-skip, the encoder's start) begins at the
       stream's start: everything is decoded (at most pre-skip + PREROLL samples), so the output is the whole
       stream's from the target on, bit for bit */
    seek_pass = frame >= PREROLL;
    *byte_pos = off;
    *actual = frame;
    return 0;
}

static void opus_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, opus_probe, opus_open, opus_decode, opus_seek, opus_close,
};
