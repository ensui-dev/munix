/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * WAV decoder module (core B; include/munix/coreb_module.h).
 *
 * RIFF / WAVE: a 12-byte RIFF header, then chunks of { id, little-endian size, body, pad byte if the size is odd }.
 * "fmt " gives the format tag (1 = PCM; 0xFFFE = WAVE_FORMAT_EXTENSIBLE, whose sub-format GUID starts with the
 * real tag), channels, rate, block align (bytes per frame) and bits per sample. "data" holds the frames. Accepted:
 * PCM, 1-2 channels, 16 / 24 / 32 bits, block align = channels * bits / 8. A data size of 0 or 0xFFFFFFFF (streams
 * written without a final size) means "to the end of the stream".
 *
 * Output: int32 per sample, MSB-aligned. All state is in this module's data slot.
 */
#include <stdint.h>
#include "munix/coreb_module.h"

#define CHUNK_FRAMES 512u                       /* = COREB_PCM_CHUNK: the executive asks for no more */
#define MAX_BPF 8u                              /* 2 channels x 32 bits */

static const struct coreb_svc *svc;
static uint32_t data_start;                     /* stream byte offset of the first frame */
static uint32_t frames_total;                   /* 0xFFFFFFFF = until the stream ends */
static uint32_t frame_pos;                      /* next frame decode() returns */
static uint16_t bpf;
static uint8_t channels, bits;
static uint8_t buf[CHUNK_FRAMES * MAX_BPF];

static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int wav_probe(const uint8_t *h, uint32_t len)
{
    if (len >= 12u && rd32(h) == 0x46464952u && rd32(h + 8) == 0x45564157u)   /* "RIFF" .... "WAVE" */
        return 100;
    return 0;
}

static int wav_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    uint8_t h[40];
    svc = s;
    frame_pos = 0;
    if (svc->read(h, 12) != 12u)
        return COREB_DEC_ESHORT;
    if (!wav_probe(h, 12))
        return COREB_DEC_EFORMAT;
    int have_fmt = 0;
    uint32_t tag = 0, rate = 0;
    for (int guard = 0; guard < 64; guard++) {
        if (svc->read(h, 8) != 8u)
            return COREB_DEC_ESHORT;
        uint32_t id = rd32(h), size = rd32(h + 4);
        if (id == 0x20746D66u) {                /* "fmt " */
            if (size < 16u)
                return COREB_DEC_ECORRUPT;
            uint32_t take = size < sizeof h ? size : sizeof h;
            if (svc->read(h, take) != take)
                return COREB_DEC_ESHORT;
            tag = rd16(h);
            channels = (uint8_t)rd16(h + 2);
            rate = rd32(h + 4);
            bpf = (uint16_t)rd16(h + 12);
            bits = (uint8_t)rd16(h + 14);
            if (tag == 0xFFFEu)
                tag = take >= 26u ? rd16(h + 24) : 0u;     /* sub-format GUID, first two bytes */
            uint32_t rest = size - take + (size & 1u);
            if (rest && svc->skip(rest) != rest)
                return COREB_DEC_ESHORT;
            have_fmt = 1;
            continue;
        }
        if (id == 0x61746164u) {                /* "data" */
            if (!have_fmt)
                return COREB_DEC_ECORRUPT;
            if (tag != 1u || channels < 1u || channels > 2u || (bits != 16u && bits != 24u && bits != 32u) ||
                bpf != channels * bits / 8u || !rate || rate > COREB_RATE_MAX)
                return COREB_DEC_EFORMAT;
            data_start = svc->pos();
            frames_total = size && size != 0xFFFFFFFFu ? size / bpf : 0xFFFFFFFFu;
            /* never more than the stream holds (a header may claim more, e.g. a cut file): so a seek stays inside
               the stream and frame * bpf cannot overflow */
            if (svc->abi >= 0x00010001u && svc->size) {
                uint32_t total = svc->size(), avail = total > data_start ? (total - data_start) / bpf : 0u;
                if (avail < frames_total)
                    frames_total = avail;
            }
            info->rate = rate;
            info->channels = channels;
            info->bits = bits;
            info->frames_lo = frames_total == 0xFFFFFFFFu ? 0u : frames_total;
            info->frames_hi = 0;
            return 0;
        }
        uint32_t skip = size + (size & 1u);
        if (skip < size || svc->skip(skip) != skip)
            return COREB_DEC_ESHORT;
    }
    return COREB_DEC_ECORRUPT;
}

static int wav_decode(int32_t *out, uint32_t max)
{
    if (max > CHUNK_FRAMES)
        max = CHUNK_FRAMES;
    if (frames_total != 0xFFFFFFFFu) {
        uint32_t left = frames_total - frame_pos;
        if (max > left)
            max = left;
    }
    if (!max)
        return COREB_DEC_END;
    uint32_t want = max * bpf;
    uint32_t got = svc->read(buf, want);
    uint32_t n = got / bpf;
    if (!n)
        return COREB_DEC_END;                   /* the stream ended (or the call was aborted) */
    const uint8_t *p = buf;
    uint32_t samples = n * channels;
    if (bits == 16u) {
        for (uint32_t i = 0; i < samples; i++, p += 2)
            out[i] = (int32_t)((uint32_t)p[0] << 16 | (uint32_t)p[1] << 24);
    } else if (bits == 24u) {
        for (uint32_t i = 0; i < samples; i++, p += 3)
            out[i] = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
    } else {
        for (uint32_t i = 0; i < samples; i++, p += 4)
            out[i] = (int32_t)rd32(p);
    }
    frame_pos += n;
    return (int)n;
}

static int wav_seek(uint32_t frame, uint32_t *byte_pos, uint32_t *actual)
{
    if (frames_total != 0xFFFFFFFFu && frame > frames_total)
        frame = frames_total;
    frame_pos = frame;
    *byte_pos = data_start + frame * bpf;
    *actual = frame;
    return 0;
}

static void wav_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, wav_probe, wav_open, wav_decode, wav_seek, wav_close,
};
