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
