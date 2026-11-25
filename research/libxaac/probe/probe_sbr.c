/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 * Probe for the SBR persistent-size helper (see probe_api.c). */
#include "ixheaacd_sbrdec_initfuncs.c"
int probe_sbr_persistent(void) { return ixheaacd_getsize_sbr_persistent(); }
