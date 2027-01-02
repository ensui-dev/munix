/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * What an app keeps (permission MAPP_P_DATA, `data` in its manifest): one record of up to 4096 bytes, loaded and saved as a whole, such as
 * a best score or where somebody was in a book. It lies on the memory card, in the firmware's hidden folder.
 *
 * Load it at the start, and save when something worth keeping has happened: not in every frame, as each save writes to the card. A save
 * that fails leaves the last one as it was. Put a version number first: a later version of the app may get what this one saved.
 *
 * Both calls return when it is done, at most about 3 s later. Nobody checks what is in the record: the card may have been anywhere.
 */
#ifndef MUNIX_SVC_DATA_H
#define MUNIX_SVC_DATA_H

#include "munix/app.h"

#define APP_DATA_MAX 4096u
enum {
    APP_DATA_LOAD = 1,                  /* w1 = memory, w2 = its size -> w1 = bytes, or an APP_DATA_E* */
    APP_DATA_SAVE = 2,                  /* w1 = memory, w2 = bytes -> w1 = 0, APP_DATA_HELD, or an APP_DATA_E* */
};
#define APP_DATA_HELD    1              /* saving: at most 1024 bytes are kept for now and written once the music pauses. Good enough for an app to go on */
#define APP_DATA_ENONE   (-32)          /* nothing saved yet */
#define APP_DATA_ECARD   (-33)          /* no card, a computer uses it, or it can't be read or written */
#define APP_DATA_ELATER  (-34)          /* not now: the card is busy, or music plays and the record is too large to wait. Try again at the next occasion */
#define APP_DATA_EFULL   (-35)          /* no room on the card, or 32 other apps have theirs there */
#define APP_DATA_EOTHER  (-36)          /* another app that gives the same id saved it, and the user hasn't agreed to share */
#define APP_DATA_ELARGE  (-37)          /* more bytes than there is memory for, or than APP_DATA_MAX */

#if defined(__wasm__)
SYS_WASM_IMPORT("data_load") int32_t app_data_load(void *p, uint32_t max);
SYS_WASM_IMPORT("data_save") int32_t app_data_save(const void *p, uint32_t n);
#else
static inline int32_t app_data_req(uint32_t what, const void *p, uint32_t n)
{
    sys_msg m = { { what, (uint32_t)(uintptr_t)p, n, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_DATA, &m);
    return r != APP_OK ? r : (int32_t)m.w[1];
}
/* the bytes loaded, or < 0: APP_DATA_E*, SYS_E* */
static inline int32_t app_data_load(void *p, uint32_t max) { return app_data_req(APP_DATA_LOAD, p, max); }
/* 0, APP_DATA_HELD, or < 0 */
static inline int32_t app_data_save(const void *p, uint32_t n) { return app_data_req(APP_DATA_SAVE, p, n); }
#endif

#endif
