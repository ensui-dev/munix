/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The tasks' priorities by name, for every firmware on MUNIX: 1 to 31, the HIGHER number runs first. (Interrupts count the other way,
 * the lower number first, as the processor has it: their levels stand in the manifests' [[irq]] and never here.)
 *
 * Tasks with the same number take turns. A task that serves a call runs at its caller's priority if that is higher (kernel.h). A firmware
 * may use numbers of its own in between; the order below is what the services are built for.
 */
#ifndef MUNIX_PRIO_H
#define MUNIX_PRIO_H
#include "munix/kernel.h"

#define K_PRIO_INPUT    24u                      /* keys and wheel: short, and never late */
#define K_PRIO_ALIVE    20u                      /* the watchdog's beat */
#define K_PRIO_SOUND    16u                      /* keeps the second core and the sound's buffer going */
#define K_PRIO_USB      15u                      /* a computer waits only so long */
#define K_PRIO_SERVER   14u                      /* answers the apps' requests */
#define K_PRIO_SCREEN   13u                      /* sends finished pictures */
#define K_PRIO_STORAGE  12u                      /* the card's and the internal flash's readers */
#define K_PRIO_WORK     11u                      /* longer requests: folders, the panel's start */
#define K_PRIO_MAIN     10u                      /* the firmware's own loop */
#define K_PRIO_GUARD    6u                       /* looks after what the kernel keeps: above the apps, or one could keep it from looking */
#define K_PRIO_APP      5u                       /* apps, and work in the background beside them */

_Static_assert(K_PRIO_INPUT < K_PRIO_LEVELS && K_PRIO_INPUT > K_PRIO_ALIVE && K_PRIO_ALIVE > K_PRIO_SOUND && K_PRIO_SOUND > K_PRIO_USB &&
               K_PRIO_USB > K_PRIO_SERVER && K_PRIO_SERVER > K_PRIO_SCREEN && K_PRIO_SCREEN > K_PRIO_STORAGE && K_PRIO_STORAGE > K_PRIO_WORK &&
               K_PRIO_WORK > K_PRIO_MAIN && K_PRIO_MAIN > K_PRIO_GUARD && K_PRIO_GUARD > K_PRIO_APP && K_PRIO_APP > K_PRIO_IDLE,
               "the order of the tasks: an app never runs before a service");
#endif
