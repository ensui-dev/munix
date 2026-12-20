/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * App start (munix/app.h): the loader has copied and relocated the images, zeroed the bss and the heap, and starts
 * the task here, unprivileged, with r0 = the start block. app_main()'s return value is the exit code.
 */
#include "munix/app.h"

__attribute__((noreturn, used, section(".text.start"))) void _start(const struct app_start *start)
{
    sys_exit(app_main(start));
}
