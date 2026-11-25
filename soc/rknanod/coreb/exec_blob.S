/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The core-B executive binary (build/<product>/coreb/coreb_exec.bin). */
    .section .rodata.coreb_exec, "a"
    .balign 4
    .global rk_coreb_exec_start, rk_coreb_exec_end
rk_coreb_exec_start:
    .incbin "coreb_exec.bin"
rk_coreb_exec_end:
    .balign 4
