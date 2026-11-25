/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) the MUNIX contributors
 * Link-test driver for the faad2 size comparison. Never run. */
#include "neaacdec.h"
extern unsigned char fa_buf[];
void *lc_entry(void)
{
    unsigned long rate; unsigned char ch; NeAACDecFrameInfo fi;
    NeAACDecHandle h = NeAACDecOpen();
    NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(h);
    c->outputFormat = FAAD_FMT_16BIT;
    NeAACDecSetConfiguration(h, c);
    NeAACDecInit2(h, fa_buf, 2, &rate, &ch);
    return NeAACDecDecode(h, &fi, fa_buf, 768);
}
unsigned char fa_buf[1];
