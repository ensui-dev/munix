/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 *
 * Link-test driver: the smallest caller that keeps the libxaac decode path alive under --gc-sections.
 * It mirrors the upstream API flow (size query, memtabs, init, execute) without any I/O. Never run. */
#include "ixheaac_type_def.h"
#include "ixheaac_error_standards.h"
#include "ixheaacd_apicmd_standards.h"
#include "ixheaacd_aac_config.h"

IA_ERRORCODE ixheaacd_dec_api(pVOID p_ia_xheaac_dec_obj, WORD32 i_cmd, WORD32 i_idx, pVOID pv_value);

extern UWORD8 lc_api_obj[];   /* placed by the caller (module data slot) */
extern UWORD8 lc_memtabs[];
extern pVOID lc_mem[4];

int lc_entry(void)
{
    WORD32 v = 0;
    IA_ERRORCODE e = 0;
    pVOID h = lc_api_obj;
    e |= ixheaacd_dec_api(h, IA_API_CMD_GET_API_SIZE, 0, &v);
    e |= ixheaacd_dec_api(h, IA_API_CMD_INIT, IA_CMD_TYPE_INIT_API_PRE_CONFIG_PARAMS, 0);
    v = 2;  /* AAC-LC stereo, no DRC, PCM 16-bit */
    e |= ixheaacd_dec_api(h, IA_API_CMD_SET_CONFIG_PARAM, IA_XHEAAC_DEC_CONFIG_PARAM_PCM_WDSZ, &v);
    e |= ixheaacd_dec_api(h, IA_API_CMD_SET_MEMTABS_PTR, 0, lc_memtabs);
    e |= ixheaacd_dec_api(h, IA_API_CMD_INIT, IA_CMD_TYPE_INIT_API_POST_CONFIG_PARAMS, 0);
    for (int i = 0; i < 4; i++)
        e |= ixheaacd_dec_api(h, IA_API_CMD_SET_MEM_PTR, i, lc_mem[i]);
    e |= ixheaacd_dec_api(h, IA_API_CMD_INIT, IA_CMD_TYPE_INIT_PROCESS, 0);
    e |= ixheaacd_dec_api(h, IA_API_CMD_EXECUTE, IA_CMD_TYPE_DO_EXECUTE, 0);
    e |= ixheaacd_dec_api(h, IA_API_CMD_GET_OUTPUT_BYTES, 0, &v);
    return e ? -1 : v;
}
