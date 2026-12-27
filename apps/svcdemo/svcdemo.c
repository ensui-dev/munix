/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The demo service of T26: squares numbers for its host; can also exit, fault, loop, or ignore the stop bit. */
#include "munix/app.h"
#include "munix/mapp.h"
#include "svcdemo.h"

static uint32_t done;                            /* .bss: 0 again in every life */
static uint32_t factor = 1;                      /* .data */
static uint32_t *const table[2] = { &done, &factor };    /* two relocations */

int app_main(const struct app_start *st)
{
    uint32_t stop = MAPP_SVC_EV_STOP;
    (void)st;
    for (;;) {
        uint32_t got = 0;
        (void)sys_wait(SVCD_EV_WORK | stop, SYS_FOREVER, &got);
        if (got & MAPP_SVC_EV_STOP)
            return 7;
        for (;;) {
            sys_msg m = { { SVCD_GET, 0, 0, 0, 0, 0 } };
            if (app_req(0, &m) != APP_OK || m.w[1] == SVCD_W_NONE)
                break;
            switch (m.w[1]) {
            case SVCD_W_SQUARE: {
                sys_msg p = { { SVCD_PUT, m.w[2] * m.w[2] * *table[1], ++*table[0], 0, 0, 0 } };
                (void)app_req(0, &p);
                break;
            }
            case SVCD_W_EXIT:
                return (int)m.w[2];
            case SVCD_W_FAULT:
                __asm volatile("udf #0");
                break;
            case SVCD_W_HANG:
                for (;;)
                    __asm volatile("nop");
            case SVCD_W_DEAF:
                stop = 0;
                break;
            }
        }
    }
}
