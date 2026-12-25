/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The CELT layer of Opus (IETF RFC 6716 § 4.3, updated by RFC 8251), for core B. Written from the prose of both RFCs
 * and MUNIX specs opus_celt.md, the behaviour spec (decision D-036, the clean rewrite). This code's writer did not
 * have the reference code. The spec's writer did: the behaviour it adds beyond the prose, its rules and their
 * constants, was read in RFC 6716's code components and written up there. Those rules and constants are facts of the
 * format (decision D-038, amended). Four tables of numbers were copied as data (the coarse-energy model, the inter
 * alpha/beta, the band means, the band caps): they are the third-party component third_party/rfc6716-celt-tables/
 * (D-038) and keep the RFC's licence.
 * Section names in comments ("A3", "B2", "S1", ...) are opus_celt.md's; "§" names RFC 6716's.
 *
 * Integer only (celt_fixed.h lists the Q formats). The bitstream half is bit-exact (the final range of every packet
 * equals the encoder's); the signal half is our own fixed-point design (block floating point into the IMDCT, 32-bit
 * values with 64-bit products), checked against the RFC 8251 test vectors by tools/tests/test_celt_host.py.
 *
 * Memory (bytes, Cortex-M3 build): struct celt_decoder, the state of one stream: 9 704 (post-filter history
 * 2 x 1024 x 4, overlap 2 x 120 x 4, energies 3 x 2 x 21 x 4). Scratch, static in the module (core B runs one
 * decoder): 17 968: the normalised spectrum, then in place the spectrum (2 x 800 x 4); B1's fold memory, then one
 * channel's time line (history copy, frame, overlap tail: 2104 x 4; its first 1024 words are the FFT's buffer
 * during the IMDCT); the band recursion's vectors 3 x 176 x 4 and codeword rows 2 x 130 x 4 (the sharing:
 * celt_dec.c). Code and tables 34 K. Stack about 2.5 K: the frame (768), and the band
 * recursion at most 6 calls deep (a joint stereo call, its depth-0 half, LM + 1 <= 4 mono splits) of 160 each.
 *
 * Cost (estimate: per-line counts from the vectors x Cortex-M3 instruction counts at -O2, the build of the loops
 * marked CELT_HOT; no cycle-exact model was run):
 * a 20 ms stereo frame at 48 kHz takes about 490 k cycles (IMDCT 2 x 100 k, band shapes 170 k, post-filter and
 * de-emphasis 70 k, parsing, energies and allocation 35 k, the rest 15 k): about 25 MHz; a mono stream about half.
 */
#ifndef MUNIX_CELT_DEC_H
#define MUNIX_CELT_DEC_H

#include <stdint.h>
#include "opus_ec.h"

#define CELT_MAX_N 960                           /* 20 ms at 48 kHz */
#define CELT_OVERLAP 120
#define CELT_PF_HIST 1024                        /* the post-filter reads back up to period 1022 + 2 */

struct celt_pf_set {
    int32_t period;                              /* Tp, 15 .. 1022 */
    int32_t c[3];                                /* G g0, G g1, G g2 in Q30 (all 0: off) */
};

struct celt_decoder {
    int32_t energy[2][21];                       /* E5: the previous frame's energies (E hat), Q24 */
    int32_t hist1[2][21], hist2[2][21];          /* E5: H1, H2, Q24 */
    uint32_t prev_range;                         /* B3: the previous frame's final range */
    struct celt_pf_set pf_old, pf_cur;           /* S2: P_old, P_cur */
    int32_t overlap[2][CELT_OVERLAP];            /* S1: the overlap tail, Q11 */
    int32_t pf_buf[2][CELT_PF_HIST];             /* S2: the post-filter's output history; Q11 */
    int32_t deemph[2];                           /* S3: out(n - 1), Q11 */
    uint8_t phase_inversion;                     /* RFC 8251 § 10: 1 = apply B2's phase flag (the default) */
};

/* the reset state (opus_celt.md "The reset state"); phase_inversion is set to 1 */
void celt_reset(struct celt_decoder *d);

/* One CELT frame from ec (§ 4.3), the frame being nbytes long in all (for a hybrid frame: the whole frame, ec
   already past the SILK part). lm 0 .. 3 (120 << lm samples), channels 1 or 2 (coded), bands [start, end) with start
   0 or 17 and end 13, 17, 19 or 21. Writes 120 << lm samples of out_channels (1 or 2) interleaved int16 to pcm.
   Returns 0, or -1 for invalid parameters (nothing is decoded then). */
int celt_decode_frame(struct celt_decoder *d, struct ec_dec *ec, uint32_t nbytes, int lm, int channels, int start,
                      int end, int16_t *pcm, int out_channels);

/* A whole CELT-only Opus packet (§ 3): each frame with its own range decoder. Returns the samples per channel
   written to pcm (at most 2880), -1 for a malformed packet, -2 for a SILK or hybrid packet (not decoded);
   *final_range = the range decoder's rng after the packet's last frame (§ 6.1's check). */
int celt_decode_packet(struct celt_decoder *d, const uint8_t *pkt, uint32_t len, int16_t *pcm, int out_channels,
                       uint32_t *final_range);

#endif
