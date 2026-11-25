/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 * Probe for the SBR and MPS persistent-size helpers (see probe_api.c). */
#include "ixheaacd_mps_initfuncs.c"
WORD32 ixheaacd_getsize_sbr_persistent();
int probe_mps_persistent(void) { return ixheaacd_mps_persistent_buffer_sizes(); }
