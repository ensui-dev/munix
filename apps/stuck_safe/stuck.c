/* SPDX-License-Identifier: MIT */
/* draws for 3 s without a stop, then loops without a call; never reads its input */
#include "munix/app.h"
int app_main(const struct app_start *st)
{
    (void)st;
    uint64_t t = sys_time_us();
    volatile uint32_t n = 0;
    while (sys_time_us() - t < 3000000u) {
        app_gfx_fill(0, 0, 296, 240, (n & 1u) ? APP_RGB(120, 0, 0) : APP_RGB(0, 0, 120));
        app_gfx_text(20, 100, "STUCK: DRAWING", APP_RGB(255, 255, 255), 0, 1);
        n++;
    }
    app_gfx_fill(0, 0, 296, 240, APP_RGB(0, 90, 0));
    app_gfx_text(20, 100, "STUCK: LOOPING", APP_RGB(255, 255, 255), 0, 1);
    for (;;) n++;
}
