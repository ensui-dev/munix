/* SPDX-License-Identifier: BSD-3-Clause */
/* Table data from RFC 6716's code components, by way of MUNIX specs opus_celt.md:
   Copyright (c) 2007-2012 IETF Trust, CSIRO, Xiph.Org Foundation, Gregory Maxwell. All rights reserved.
   Written by Jean-Marc Valin and Gregory Maxwell. */
/*
   Redistribution and use in source and binary forms, with or without modification, are permitted provided that
   the following conditions are met:
   - Redistributions of source code must retain the above copyright notice, this list of conditions and the
     following disclaimer.
   - Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
     following disclaimer in the documentation and/or other materials provided with the distribution.
   - Neither the name of Internet Society, IETF or IETF Trust, nor the names of specific contributors, may be used
     to endorse or promote products derived from this software without specific prior written permission.
   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND ANY EXPRESS OR IMPLIED
   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
   PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
   INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
   GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
   OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/
/*
 * The declarations of the four CELT tables that came from RFC 6716's code components (MUNIX decision D-038), by
 * way of MUNIX specs opus_celt.md: the numbers are in celt_rfc_tables.c. The MUNIX Opus module uses them.
 */
#ifndef MUNIX_CELT_RFC_TABLES_H
#define MUNIX_CELT_RFC_TABLES_H

#include <stdint.h>

extern const uint8_t celt_energy_model[4][2][21][2];       /* E2: [LM][intra][band] = (x, y): f0 = 128x, d = 64y */
extern const uint16_t celt_alpha[4], celt_beta[4];         /* E2: the inter-frame predictor, x 32768 */
extern const uint8_t celt_band_mean[21];                   /* E4: mu_i, the mean is mu_i / 16 */
extern const uint8_t celt_cap_table[4][2][21];             /* A2: kappa[LM][C - 1][band] */

#endif
