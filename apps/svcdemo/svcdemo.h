/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* the demo service and its host: requests on capability slot 0 (the host) */
#ifndef SVCDEMO_H
#define SVCDEMO_H
#define SVCD_EV_WORK 0x1u                        /* the host has work */
enum { SVCD_GET = 1,                             /* -> w1 = SVCD_W_*, w2 = argument */
       SVCD_PUT = 2 };                           /* w1 = result, w2 = results so far in this life */
enum { SVCD_W_NONE = 0, SVCD_W_SQUARE, SVCD_W_EXIT, SVCD_W_FAULT, SVCD_W_HANG, SVCD_W_DEAF };
#endif
