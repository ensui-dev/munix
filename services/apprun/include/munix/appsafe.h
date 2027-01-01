/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Lays a confined app (container type 4) out in its arena, for k_task_start_confined():

   (spare) | code window 2^c | (spare) | data window 2^k | slop | the system's stack for it | (spare)
   The data window:  256 bytes of nothing (a null pointer) | data | bss | start block | heap | the app's own stack (top)

   Nothing here is trusted by the kernel, which looks at the result itself. */
#ifndef MUNIX_APPSAFE_H
#define MUNIX_APPSAFE_H
#include <stdint.h>
#include "munix/app_loader.h"
#include "munix/confine.h"

struct appsafe {
    uint8_t *arena;                              /* the file (its hash is right) lies at its start */
    uint32_t size;
    uint32_t len;                                /* the file's; read again here, nothing is read past it */
    struct app_image *img;                       /* in: h. Out: the rest */
    struct k_confined c;                         /* out, but .written */
};
int appsafe(struct appsafe *j);                  /* APP_LOAD_* */
#endif
