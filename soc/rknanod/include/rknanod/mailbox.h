/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Mailbox (0x40110000): 4 one-slot channels per direction. The TRM has no
 * register chapter; layout from the MUNIX specs (dualcore.md § Mailbox). The
 * line a core sees for channel ch is IRQ 9 + ch, for the direction towards it. */
#ifndef MUNIX_RKNANOD_MAILBOX_H
#define MUNIX_RKNANOD_MAILBOX_H

#include "armv7m.h"

#define RK_MAILBOX_BASE_ADDR 0x40110000u
#define MBOX_A2B_INTEN      0x00u
#define MBOX_A2B_STATUS     0x04u /* bit ch = pending; write 1 to clear */
#define MBOX_A2B_CMD(ch)    (0x08u + 8u * (ch))
#define MBOX_A2B_DAT(ch)    (0x0Cu + 8u * (ch))
#define MBOX_B2A_INTEN      0x28u
#define MBOX_B2A_STATUS     0x2Cu
#define MBOX_B2A_CMD(ch)    (0x30u + 8u * (ch))
#define MBOX_B2A_DAT(ch)    (0x34u + 8u * (ch))
#define MBOX_IRQ(ch)        (9u + (ch))

#define MBOX_REG(off)       REG32(RK_MAILBOX_BASE_ADDR + (off))

#endif
