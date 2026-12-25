/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Opus packets (IETF RFC 6716 § 3, from the prose: D-036): the TOC byte, the four frame packings, Opus padding and
 * the rules [R1]-[R7] of § 3.4. A packet that breaks a rule is refused whole (§ 3.4: it MUST NOT be processed as a
 * normal packet). Frames are returned in place (offsets into the packet), so parsing copies nothing.
 */
#ifndef MUNIX_OPUS_PACKET_H
#define MUNIX_OPUS_PACKET_H

#include <stdint.h>

#define OPUS_MODE_SILK   0
#define OPUS_MODE_HYBRID 1
#define OPUS_MODE_CELT   2
#define OPUS_BW_NB  0                            /* 4 kHz audio bandwidth */
#define OPUS_BW_MB  1                            /* 6 kHz */
#define OPUS_BW_WB  2                            /* 8 kHz */
#define OPUS_BW_SWB 3                            /* 12 kHz */
#define OPUS_BW_FB  4                            /* 20 kHz */
#define OPUS_MAX_FRAMES 48                       /* 120 ms of 2.5 ms frames ([R5]) */
#define OPUS_MAX_FRAME_BYTES 1275                /* [R2] */
#define OPUS_MAX_PACKET_SAMPLES 5760             /* 120 ms at 48 kHz ([R5]) */

struct opus_packet {
    uint8_t config;                              /* TOC bits 0-4 (Table 2) */
    uint8_t stereo;                              /* TOC "s" */
    uint8_t code;                                /* TOC "c": the packing */
    uint8_t mode, bandwidth;                     /* from the config */
    uint8_t nframes;                             /* 1 .. OPUS_MAX_FRAMES */
    uint16_t frame_samples;                      /* one frame's duration at 48 kHz: 120 .. 2880 */
    uint16_t off[OPUS_MAX_FRAMES];               /* each frame's first byte, from the packet's start */
    uint16_t len[OPUS_MAX_FRAMES];               /* each frame's length (0 = no frame: DTX or lost, § 3.2.1) */
    uint32_t padding;                            /* Opus padding bytes at the end (code 3) */
};

/* 0 = a well-formed packet of n bytes, described in *pk; -1 = malformed (§ 3.4), *pk undefined.
   Only p[0 .. avail) is read (avail <= n: a packet kept in part, RFC 7845 § 6); a packet whose header or frames
   reach past avail is refused too. */
int opus_packet_parse(const uint8_t *p, uint32_t n, uint32_t avail, struct opus_packet *pk);
/* the duration at 48 kHz of a packet of n bytes: 0 when it is not well formed */
uint32_t opus_packet_samples(const uint8_t *p, uint32_t n);

#endif
