/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Codec modules embedded in the image (build/<product>/modules/<name>.mmod, tools/mkmod.py). */
    .section .rodata.rk_mod_wav, "a"
    .balign 4
    .global rk_mod_wav_start, rk_mod_wav_end
rk_mod_wav_start:
    .incbin "wav.mmod"
rk_mod_wav_end:
    .balign 4

    .section .rodata.rk_mod_flac, "a"
    .balign 4
    .global rk_mod_flac_start, rk_mod_flac_end
rk_mod_flac_start:
    .incbin "flac.mmod"
rk_mod_flac_end:
    .balign 4

    .section .rodata.rk_mod_mp3, "a"
    .balign 4
    .global rk_mod_mp3_start, rk_mod_mp3_end
rk_mod_mp3_start:
    .incbin "mp3.mmod"
rk_mod_mp3_end:
    .balign 4

    .section .rodata.rk_mod_dsd, "a"
    .balign 4
    .global rk_mod_dsd_start, rk_mod_dsd_end
rk_mod_dsd_start:
    .incbin "dsd.mmod"
rk_mod_dsd_end:
    .balign 4
