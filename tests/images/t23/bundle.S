/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The UI app, bundled in the image (build/<product>/apps/ui.mapp, sdk/tools/mkapp.py; specs services.md § 9). */
    .section .rodata.rk_app_ui, "a"
    .balign 8
    .global rk_app_ui_start, rk_app_ui_end
rk_app_ui_start:
    .incbin "ui.mapp"
rk_app_ui_end:
    .balign 4
