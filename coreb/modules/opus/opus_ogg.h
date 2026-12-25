/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Opus in Ogg (IETF RFC 7845, from the prose: D-036): the identification header (§ 5.1), the comment header's place
 * (§ 3, § 5.2: its contents are read by services/library, not here), and the timing of the audio packets:
 * pre-skip (§ 4.2) and end trimming (§ 4.4) as two counts per packet, `skip` decoded samples to drop from its front
 * and then `keep` samples to play. The validity rules of § 4.5 are applied. Malformed audio packets (§ 3, RFC 6716
 * § 3.4, and the empty packet) are counted and left out.
 *
 * Supported: channel mapping family 0, and family 1 with one Opus stream (1-2 channels, the same content). More
 * streams (multichannel) are refused as unsupported.
 */
#ifndef MUNIX_OPUS_OGG_H
#define MUNIX_OPUS_OGG_H

#include <stdint.h>
#include "ogg.h"
#include "opus_packet.h"

#define OO_EFORMAT  (-1)                         /* not Ogg Opus, or a variant not supported */
#define OO_ECORRUPT (-2)                         /* an invalid stream (§ 4.5, § 5.1) */
#define OO_ESHORT   (-3)                         /* the input ended in the headers */

struct opus_head {
    uint8_t version, channels, family, streams, coupled;
    uint8_t map[2];                              /* output channel -> decoded channel (255 = silence) */
    uint8_t pad;
    uint16_t preskip;
    int16_t gain_q8;                             /* output gain, dB in Q7.8 */
    uint32_t input_rate;                         /* information only */
};

struct opus_ogg_packet {
    const uint8_t *data;                         /* the packet (valid until the next call) */
    struct opus_packet pk;
    uint32_t samples;                            /* its duration at 48 kHz */
    uint32_t skip;                               /* decoded samples to drop from its front */
    uint32_t keep;                               /* then samples to play (the rest is dropped) */
    uint8_t last;                                /* the stream's final packet */
    uint8_t pad[3];
};

struct opus_ogg {
    struct ogg ogg;
    struct opus_head head;
    uint64_t decoded;                            /* samples decoded so far (of well-formed packets) */
    uint64_t prev_gran;                          /* granule of the latest audio page with completed packets */
    uint8_t have_prev;                           /* one was seen */
    uint8_t eos_page;                            /* the packets now coming complete on the final page */
    uint8_t first_page;                          /* the first audio page with completed packets is being read */
    uint8_t ended;
    uint32_t keep_left;                          /* samples the final page may still give */
    uint64_t first_sum;                          /* samples completed on the first audio page so far */
    uint32_t malformed;                          /* audio packets left out */
};

/* read both headers; 0 or OO_E*. buf: OGG_BUF_SIZE bytes */
int opus_ogg_open(struct opus_ogg *s, ogg_read_fn read, uint8_t *buf);
/* the next audio packet: 1, 0 at the end, OO_ECORRUPT when the stream turns out invalid (§ 4.5) */
int opus_ogg_next(struct opus_ogg *s, struct opus_ogg_packet *out);

#endif
