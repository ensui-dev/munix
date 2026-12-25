/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The CELT decoder's data tables (celt_dec.h), by origin:
 *   - printed in RFC 6716's prose (here, celt_tables.c): Table 55's band edges, Table 57, the PDFs of Tables 56 and
 *     58, Tables 60-63, the post-filter taps of § 4.3.7.1 (the intra alpha/beta and the de-emphasis coefficient are
 *     prose constants in celt_dec.c);
 *   - computed from a formula: lambda and l (A3, here, checked against their formulas by the host test) and
 *     everything in celt_tables_gen.h (codebook costs, B2's e8 and sequency orders, window, twiddles, ...:
 *     celt_gen_tables.py);
 *   - copied as data from RFC 6716's code components, by way of MUNIX specs opus_celt.md: the coarse-energy model
 *     and the inter alpha/beta (E2), the band means (E4) and the band caps (A2). Those four are a third-party
 *     component of their own, third_party/rfc6716-celt-tables/ (decision D-038), under the RFC's licence
 *     (BSD-3-Clause), declared by its celt_rfc_tables.h.
 * The constants inside the spec's rules (in the code that implements them) were also read in those code components
 * by the spec's writer; they are facts of the format (D-038, amended) and are not tables here.
 */
#ifndef MUNIX_CELT_TABLES_H
#define MUNIX_CELT_TABLES_H

#include <stdint.h>
#include "celt_rfc_tables.h"

#define CELT_NBANDS 21

extern const uint8_t celt_edge[CELT_NBANDS + 1];          /* band edges at LM = 0 (Table 55, running sums) */
extern const uint8_t celt_width[CELT_NBANDS];              /* w_i */
extern const uint8_t celt_alloc_table[CELT_NBANDS][11];    /* Table 57, 1/32 bit per bin */
extern const uint8_t celt_log2_count[24];                  /* A3: lambda(k) = ceil(8 log2(k + 1)) */
extern const uint8_t celt_log2_width[CELT_NBANDS];         /* A3: l_i = ceil(8 log2 w_i) */
extern const int8_t celt_tf_table[4][2][2][2];             /* Tables 60-63: [LM][transient][tf_select][raw] */
extern const int32_t celt_pf_taps[3][3];                   /* § 4.3.7.1: g0, g1, g2 per tapset, x 4096 */
extern const uint8_t celt_icdf_tapset[3];                  /* {2, 1, 1}/4 (also E2's small-budget symbol) */
extern const uint8_t celt_icdf_spread[4];                  /* {7, 2, 21, 2}/32 */
extern const uint8_t celt_icdf_trim[11];                   /* Table 58 */

#endif
