/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Theme files for apps (UI backlog S-1): the .mthm files (munix/ui_themefile.h) in /.munix/themes of the internal user
 * volume and the microSD. Requests of the folder browser's capability (APP_CAP_MUSIC, permission MAPP_P_MUSIC: files
 * of the same volumes), without a session; an image without theme files answers SYS_EINVAL. A file is named by the
 * theme's short name, which is also what the setting SETK_THEME_FILE holds; a name on both volumes is the internal
 * one. The system checks a file's fixed fields only: the reader checks its CRCs (ui_thm_open) before using it.
 */
#ifndef MUNIX_SVC_THEME_H
#define MUNIX_SVC_THEME_H

#include <stdint.h>
#include "munix/app.h"

enum {
    /* w1 = index, w2 = a struct thm_item, w3 = its size -> w1 = 1 if there is one (0 past the last, nothing written),
       w2 = the change counter: it moves when a volume goes or comes back, and the list starts again then. Sorted by
       name, without case. The first request after a change reads the folders. */
    THM_LIST = 32,
    /* w1 = the name (THM_NAME bytes, zero-filled), w2 = offset in the file, w3 = buffer, w4 = bytes -> w1 = copied
       (fewer at the file's end), w2 = the change counter. SYS_ESTATE: no such theme (any more), or a read error */
    THM_READ = 33,
};
#define THM_NAME 16u
#define THM_MAX  32u                             /* themes listed at most */
enum { THM_MICROSD = 0, THM_INTERNAL = 1 };      /* thm_item.volume: as BRS_ROOT's */
struct thm_item { char name[THM_NAME]; uint32_t len, app_len; uint8_t volume, pad[3]; };   /* 28 bytes */

#if !defined(__wasm__)
/* 1 = *it filled, 0 = past the last, < 0 = error; *gen = the change counter */
static inline int32_t thm_list(uint32_t i, struct thm_item *it, uint32_t *gen)
{
    sys_msg m = { { THM_LIST, i, (uint32_t)(uintptr_t)it, sizeof *it, 0, 0 } };
    int32_t r = app_req(APP_CAP_MUSIC, &m);
    if (r != APP_OK) return r;
    *gen = m.w[2];
    return (int32_t)m.w[1];
}
/* bytes copied, or < 0 */
static inline int32_t thm_read(const char name[THM_NAME], uint32_t off, void *buf, uint32_t n, uint32_t *gen)
{
    sys_msg m = { { THM_READ, (uint32_t)(uintptr_t)name, off, (uint32_t)(uintptr_t)buf, n, 0 } };
    int32_t r = app_req(APP_CAP_MUSIC, &m);
    if (r != APP_OK) return r;
    *gen = m.w[2];
    return (int32_t)m.w[1];
}
#endif

#endif
