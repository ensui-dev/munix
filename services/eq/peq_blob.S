/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The EQ's core-B stage (coreb/dsp/peq), built by tools/mkmod.py, embedded in the image. */
    .section .rodata.peq_mmod, "a"
    .balign 4
    .global eq_peq_mmod, eq_peq_mmod_end
eq_peq_mmod:
    .incbin "peq.mmod"
eq_peq_mmod_end:
