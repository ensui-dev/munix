/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 *
 * Memory-requirement probe: includes the upstream API translation unit so its static sizing helpers and macros
 * are visible, and returns each term from its own function. Compiled for the target ABI (Cortex-M3) with -O2,
 * every function folds to a constant that tools/probe.py reads from the assembly. Nothing is executed. */
#include "ixheaacd_api.c"

#define P(name, expr) int probe_##name(void) { return (int)(expr); }
P(api_struct, sizeof(ia_exhaacplus_dec_api_struct))
P(state_struct, IXHEAAC_GET_SIZE_ALIGNED(sizeof(ia_aac_dec_state_struct), BYTE_ALIGN_8))
P(aac_persistent_struct, IXHEAAC_GET_SIZE_ALIGNED(sizeof(struct ia_aac_persistent_struct), BYTE_ALIGN_8))
P(pers_buffers_1ch, ixheaacd_persistent_buffer_sizes(1))
P(pers_buffers_2ch, ixheaacd_persistent_buffer_sizes(2))
P(dec_data_struct, IXHEAAC_GET_SIZE_ALIGNED(sizeof(ia_dec_data_struct), BYTE_ALIGN_8))
P(asc_struct, IXHEAAC_GET_SIZE_ALIGNED(sizeof(ia_audio_specific_config_struct), BYTE_ALIGN_8))
P(header_buf, IXHEAAC_GET_SIZE_ALIGNED(MAX_HEADER_BUF_SIZE, BYTE_ALIGN_8))
P(scratch_max, MAX_SCR_SIZE)
P(scr_base_8k, SCR_BASE_SCR_8K_SIZE)
P(scr_extra_4k0, SCR_EXTRA_SCR_4K_0_SIZE)
P(scr_extra_4k2, SCR_EXTRA_SCR_4K_2_SIZE)
P(scr_inter, SCR_INTER_SCR_SIZE)
P(scr_coup, SCR_COUP_CH_OUT_SIZE)
P(scr_mps, MPS_SCRATCH_MEM_SIZE)
P(input_buf, IA_MAX_INP_BUFFER_SIZE)
P(output_buf, IA_ENHAACPLUS_DEC_OUT_BUF_SIZE)
P(lc_overlap_2ch, IXHEAAC_GET_SIZE_ALIGNED(4 * 512 * 2 * sizeof(WORD32), BYTE_ALIGN_8))
P(ltp_buf_1ch, IXHEAAC_GET_SIZE_ALIGNED(ltp_buffer_size * sizeof(WORD16), BYTE_ALIGN_8))
P(chan_info_1ch, IXHEAAC_GET_SIZE_ALIGNED(sizeof(ia_aac_dec_channel_info), BYTE_ALIGN_8))
P(chan_info_struct, sizeof(ia_aac_dec_channel_info_struct))
P(sbr_bs_struct, sizeof(ia_aac_dec_sbr_bitstream_struct))
P(ps_dec_struct, sizeof(ia_ps_dec_struct))
P(hbe_txposer, sizeof(ia_esbr_hbe_txposer_struct))
P(pvc_struct, sizeof(ia_pvc_data_struct))
P(usac_data_struct, sizeof(ia_usac_data_struct))
