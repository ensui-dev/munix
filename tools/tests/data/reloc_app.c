/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A test app for tools/tests/test_apps_host.py: every kind of pointer the loader relocates. */
#include "munix/app.h"

int counter = 5;                                        /* .data */
int zeroed[4];                                          /* .bss */
static int helper(int x) { return x + counter; }
int (*const volatile code_ptr_in_rodata)(int) = helper; /* code -> code (volatile: read, not folded) */
int *const volatile data_ptr_in_rodata = &counter;      /* code -> data */
int (*code_ptr_in_data)(int) = helper;                  /* data -> code */
int *data_ptr_in_data = &zeroed[2];                     /* data -> data (into the bss) */
const char *const volatile greeting = "HELLO";          /* code -> code (a string) */

int app_main(const struct app_start *st)
{
    (void)st;
    /* use every pointer, so --gc-sections keeps them all */
    return code_ptr_in_data(*data_ptr_in_data) + code_ptr_in_rodata(zeroed[0]) + *data_ptr_in_rodata + greeting[0];
}
