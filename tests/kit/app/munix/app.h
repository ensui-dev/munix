/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* In place of sdk/include/munix/app.h when an app runs on a PC as a test: its requests go to the test (app_req). The words of a
   message have 32 bits, so the test is linked -no-pie and only static data is handed over. */
#ifndef MUNIX_APP_H
#define MUNIX_APP_H
#include <stdint.h>
typedef struct { uint32_t w[6]; } sys_msg;
#define APP_OK 0
#define SYS_EINVAL (-1)
#define APP_CAP_SETTINGS 4u
#define APP_CAP_SYSTEM 5u
int32_t app_req(uint32_t cap, sys_msg *m);
int app_page_read(const volatile void *page, void *out, uint32_t size);
#endif
