/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * One app at a time from the slot's resource store (munix/res.h) or from a file, run as an unprivileged task: what a firmware
 * whose screens are an app needs. The firmware keeps what is its own: who serves the app (started), what is shown when it ends. All
 * calls in the task that owns the app's end (conf.owner).
 *
 *   apprun_start(&r)                   read, checked, placed, created
 *   k_wait(... conf.owner_bits ...)    it ended, by itself, by a fault or by apprun_kill()
 *   apprun_ended(&r, now)              why (log), the capabilities taken back; APPRUN_AGAIN or APPRUN_STOP
 */
#ifndef MUNIX_APPRUN_H
#define MUNIX_APPRUN_H

#include <stdint.h>
#include "munix/app_loader.h"
#include "munix/kernel.h"
#include "munix/res.h"

struct apprun_conf {
    const struct res_store *files;               /* the slot's, NULL: none could be read */
    const char *name;                            /* the app's among them */
    const char *vm;                              /* the VM's name among them (apps/wasmvm), NULL: no modules */
    uint8_t bare;                                /* 1: apprun_start_from() takes native code too, which nothing keeps in its
                                                    own memory. For tests only: what a user copies onto the device must be safe */
    void *arena;                                 /* its code, data and stack; the guards around it are not in here */
    uint32_t arena_size, guard;                  /* guard: k_user_def's */
    void *sect;                                  /* 512 bytes, 4-byte aligned, while it starts */
    uint16_t w, h;                               /* the window it is told */
    uint8_t prio;
    struct k_task *owner;                        /* signalled owner_bits at its end */
    uint32_t owner_bits;
    void (*log)(const char *text);
    void (*clear)(void);                         /* before the task exists: what the last app left (may be NULL) */
    /* the task exists and hasn't run yet: its grants, its place in front. The return value is logged */
    uint32_t (*started)(const struct app_image *img, struct k_task *t);
    /* 1 while a service still works on a request (appsrv.busy of each server). An app can be stopped in the middle of one, and
       the service goes on writing to its memory, the arena, until it is done: apprun_ended() and apprun_closed() wait for it,
       and nothing starts before. NULL: no service writes to an app's memory */
    int (*served)(void);
    /* rk_dma_writes(), or another SoC's: munix/confine.h. NULL: no confined app is started */
    int (*written)(uintptr_t lo, uintptr_t hi);
};

struct apprun {
    const struct apprun_conf *conf;
    struct k_task task;                          /* the app's, also while none runs */
    volatile uint8_t running;
    uint32_t perms;                              /* the running or last app's MAPP_P_* */
    uint32_t load_us;                            /* the last start's reading and checking */
    /* the file whose SHA-256 was checked in this boot: started again, its bytes are checked against the store's CRC-32
       instead, which still catches a bad read (design review K5) */
    struct { uint32_t lba, size, crc; uint8_t sha[32]; uint8_t ok; } seen;
    uint32_t ends[3], nends;                     /* when the last three ended (ms) */
};

/* 0 = it runs. -1: not there, unreadable, damaged, refused or no task; the reason is in the log */
int apprun_start(struct apprun *r);

/* the same for an app from anywhere else (munix/appfiles.h: a file on the card). It is hashed at every start: nothing
   vouches for a file. An app that asks for more than allow is refused. -1 as above */
enum { APPRUN_BARE = 0, APPRUN_VM, APPRUN_CONFINED };
struct apprun_src {
    int32_t (*load)(void *ctx, void *dst, uint32_t max);          /* the whole container; its size, or < 0 */
    void *ctx;
    uint32_t allow;                              /* MAPP_P_* */
    uint32_t size;                               /* vm: the file's bytes */
    uint8_t vm;                                  /* APPRUN_VM: a module (container type 2), run in the VM. APPRUN_CONFINED: native code that
                                                    is checked (type 4). A file of another kind is refused then: what a list said about
                                                    it can't be wrong */
};
/* what a module may need in all: its file and the memory it says it uses. The rest is the VM itself (26.3 KB with its stack),
   what it works with (apps/wasmvm/vm.c's WORK) and the rounding to whole sectors and KiB */
#define APPRUN_VM_SELF 27648u
#define APPRUN_VM_WORK 12288u
#define APPRUN_VM_ROOM(arena_size) ((arena_size) > APPRUN_VM_SELF + APPRUN_VM_WORK + 4096u ? \
                                    (arena_size) - APPRUN_VM_SELF - APPRUN_VM_WORK - 4096u : 0u)
#define APPRUN_UNSAFE (-2)                       /* its code didn't pass the check; everything else that keeps it from starting is -1 */
int apprun_start_from(struct apprun *r, const struct apprun_src *s);

#define APPRUN_SERVED_MS 5000u                   /* so long, longer than any card may take; then APPRUN_STOP */
enum { APPRUN_AGAIN = 0,                         /* start it again */
       APPRUN_STOP };                            /* the third end within a minute: it would only go on failing. Or a service that doesn't finish */
int apprun_ended(struct apprun *r, uint32_t t_ms);
void apprun_closed(struct apprun *r);             /* the same for an end that was asked for: it counts for nothing */
const char *apprun_why(const struct apprun *r);  /* the last end, one word */
int apprun_kill(struct apprun *r);               /* K_OK: its end is signalled; no app: K_OK too, and nothing happens */

#endif
