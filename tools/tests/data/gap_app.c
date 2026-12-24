/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A test app for tools/tests/test_apps_host.py: 4 bytes of data, then a bss object that needs 8-byte alignment, so
   the linker leaves a 4-byte gap between .data and .bss (the UI app's case: its scene holds 64-bit fields). */
#include "munix/app.h"

int one = 1;                                            /* .data, 4 bytes */
static uint64_t wide[2];                                /* .bss, 8-aligned */

int app_main(const struct app_start *st)
{
    (void)st;
    wide[0] += (uint64_t)one;
    return (int)wide[0] + (int)wide[1];
}
