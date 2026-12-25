/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The CELT decoder's data tables printed in RFC 6716's prose, and the ones computed from a formula: celt_tables.h. */
#include "celt_tables.h"

/* Table 55: bins per band at 2.5 ms: 1 x 8, 2 x 4, 4 x 3, 6 x 2, 8, 12, 18, 22 */
const uint8_t celt_edge[CELT_NBANDS + 1] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100,
};
const uint8_t celt_width[CELT_NBANDS] = {
    1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 6, 6, 8, 12, 18, 22,
};

/* Table 57: rows = bands, columns = quality 0 .. 10 */
const uint8_t celt_alloc_table[CELT_NBANDS][11] = {
    {0, 90, 110, 118, 126, 134, 144, 152, 162, 172, 200},
    {0, 80, 100, 110, 119, 127, 137, 145, 155, 165, 200},
    {0, 75, 90, 103, 112, 120, 130, 138, 148, 158, 200},
    {0, 69, 84, 93, 104, 114, 124, 132, 142, 152, 200},
    {0, 63, 78, 86, 95, 103, 113, 123, 133, 143, 200},
    {0, 56, 71, 80, 89, 97, 107, 117, 127, 137, 200},
    {0, 49, 65, 75, 83, 91, 101, 111, 121, 131, 200},
    {0, 40, 58, 70, 78, 85, 95, 105, 115, 125, 200},
    {0, 34, 51, 65, 72, 78, 88, 98, 108, 118, 198},
    {0, 29, 45, 59, 66, 72, 82, 92, 102, 112, 193},
    {0, 20, 39, 53, 60, 66, 76, 86, 96, 106, 188},
    {0, 18, 32, 47, 54, 60, 70, 80, 90, 100, 183},
    {0, 10, 26, 40, 47, 54, 64, 74, 84, 94, 178},
    {0, 0, 20, 31, 39, 47, 57, 67, 77, 87, 173},
    {0, 0, 12, 23, 32, 41, 51, 61, 71, 81, 168},
    {0, 0, 0, 15, 25, 35, 45, 55, 65, 75, 163},
    {0, 0, 0, 4, 17, 29, 39, 49, 59, 69, 158},
    {0, 0, 0, 0, 12, 23, 33, 43, 53, 63, 153},
    {0, 0, 0, 0, 1, 16, 26, 36, 46, 56, 148},
    {0, 0, 0, 0, 0, 10, 15, 20, 30, 45, 129},
    {0, 0, 0, 0, 0, 1, 1, 1, 1, 20, 104},
};

/* A3: computed, lambda(k) = ceil(8 log2(k + 1)) and l_i = ceil(8 log2 w_i) (tools/tests/test_celt_host.py checks
   both against the formulas) */
const uint8_t celt_log2_count[24] = {
    0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29, 30, 31, 32, 32, 33, 34, 34, 35, 36, 36, 37, 37,
};
const uint8_t celt_log2_width[CELT_NBANDS] = {
    0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 16, 16, 16, 21, 21, 24, 29, 34, 36,
};

/* Tables 60 (non-transient, select 0), 61 (non-transient, 1), 62 (transient, 0), 63 (transient, 1); the last
   index is the decoded TF value (column "0" or "1") */
const int8_t celt_tf_table[4][2][2][2] = {
    {{{0, -1}, {0, -1}}, {{0, -1}, {0, -1}}},
    {{{0, -1}, {0, -2}}, {{1, 0}, {1, -1}}},
    {{{0, -2}, {0, -3}}, {{2, 0}, {1, -1}}},
    {{{0, -2}, {0, -3}}, {{3, 0}, {1, -1}}},
};

/* § 4.3.7.1: the taps are exact multiples of 1/4096 (0.3066406250 = 1256/4096, ...) */
const int32_t celt_pf_taps[3][3] = {
    {1256, 889, 531},
    {1900, 1098, 0},
    {3276, 410, 0},
};

const uint8_t celt_icdf_tapset[3] = {2, 1, 0};
const uint8_t celt_icdf_spread[4] = {25, 23, 2, 0};
const uint8_t celt_icdf_trim[11] = {126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0};
