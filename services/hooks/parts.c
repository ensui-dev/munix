/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The parts that start themselves: munix/hooks.h. The list is the linker's (soc/<name>/ld/sections.ld). */
#include "munix/hooks.h"

extern const struct svc_part __parts_start[], __parts_end[];

void parts_start(unsigned stage)
{
    for (const struct svc_part *p = __parts_start; p != __parts_end; p++)
        if (p->stage == stage) p->start();
}
