/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Bluetooth page, and what the song's screen says about it. The system does the work (munix/svc_bt.h). */
#ifndef MUNIX_UI_BT_H
#define MUNIX_UI_BT_H
#include "munix/ui_shell.h"

extern const struct ui_page_ops bt_page_ops;
int bt_init(void);                               /* 1: this image has it */
/* looks at the system's page; 1: something is new. *row: the page's selected row, moved along with what it stood for */
int bt_news(int *row);
int bt_soon(void);                               /* paused still, but the music goes on by itself in a moment */
const char *bt_out(void);                        /* the device the music is heard on; NULL: by cable */
/* the connection broke and nothing has played since: what to say, in three lines; 0: it didn't */
int bt_lost(const char *t[3]);
#endif
