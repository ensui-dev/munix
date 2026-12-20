/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The WebAssembly VM, a system app embedded in the image (build/<product>/apps/wasmvm.mapp, sdk/tools/mkapp.py). */
    .section .rodata.rk_app_wasmvm, "a"
    .balign 8
    .global rk_app_wasmvm_start, rk_app_wasmvm_end
rk_app_wasmvm_start:
    .incbin "wasmvm.mapp"
rk_app_wasmvm_end:
    .balign 4
