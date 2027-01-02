/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What a start of an unattended test does, from what the last one left (tests/common/autorun). Walks every chain of bad starts:
   each must end in the boot loader, the log saved at most one start late. */
#include <assert.h>
#include <stdio.h>
#include "munix/autorun.h"

int main(void)
{
    uint32_t why = 9;
    assert(autorun_decide(AR_NONE, &why) == AR_DO_NEW && autorun_decide(AR_SENT, &why) == AR_DO_NEW);
    assert(autorun_decide(AR_PLANNED, &why) == AR_DO_GO_ON && why == 9);
    assert(autorun_decide(AR_FAILED, &why) == AR_DO_REPORT && why == 9);        /* keeps the reason noted before */
    assert(autorun_decide(AR_RUN, &why) == AR_DO_REPORT && why == AR_RESET);
    assert(autorun_decide(AR_ENDING, &why) == AR_DO_REPORT && why == AR_SAVE);
    assert(autorun_decide(AR_SAVING_FAILED, &why) == AR_DO_LEAVE);
    assert(autorun_decide(AR_STATES, &why) == AR_DO_NEW && autorun_decide(0xFFFFFFFFu, &why) == AR_DO_NEW);
    /* whatever goes wrong, and however often: no more than two starts until it leaves */
    for (uint32_t s = AR_RUN; s < AR_SENT; s++) {
        uint32_t state = s;
        unsigned starts = 0;
        for (;; starts++) {
            int d = autorun_decide(state, &why);
            if (d == AR_DO_LEAVE) break;
            state = d == AR_DO_REPORT ? AR_SAVING_FAILED : AR_RUN;              /* and this start hangs too */
            assert(starts < 3u);
        }
        assert(starts <= (s == AR_PLANNED ? 2u : 1u));
    }
    puts("autorun ok");
    return 0;
}
