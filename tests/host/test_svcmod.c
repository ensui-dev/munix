/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host harness for services/svcmod (tools/tests/test_svcmod_host.py): the real store reader and app loader over a disk
   file, the kernel's task calls stubbed (the service's code is ARM: it is placed, not run).
   test_svcmod DISK SLOT_LBA */
#include <stdio.h>
#include <string.h>
#include "munix/svcmod.h"
#include "munix/ksys.h"
#include "munix/mapp.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static struct k_task me = { .base_prio = 10 };
static int no_task, kills, granted;
static uint32_t signals;
static struct k_user_def got_u;
static struct k_task_def got_t;
static struct k_endpoint host, *got_ep;
struct k_task *k_self(void) { return &me; }
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u)
{
    if (no_task) return 0;
    got_t = *d;
    got_u = *u;
    t->state = K_READY;
    t->death = K_DEATH_NONE;
    return t;
}
int k_task_kill(struct k_task *t)
{
    if (t->state == K_EXITED) return K_ESTATE;
    kills++;
    t->state = K_EXITED;
    t->death = K_DEATH_KILLED;
    return K_OK;
}
void k_signal(struct k_task *t, uint32_t bits) { (void)t; signals |= bits; }
int k_cap_grant(struct k_task *t, unsigned cap, struct k_endpoint *ep)
{
    (void)t;
    granted += cap == 0;
    got_ep = ep;
    return 0;
}

static FILE *disk;
static int fail_read;
static int rd(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (fail_read && n > 1) return -1;
    return fseek(disk, (long)lba * 512L, SEEK_SET) || fread(dst, 512, n, disk) != n ? -1 : 0;
}
static void exits(struct svcmod *m, uint8_t why) { m->task.state = K_EXITED; m->task.death = why; }

int main(int argc, char **argv)
{
    static uint8_t ram[4096] __attribute__((aligned(8)));
    static uint32_t sect[256];
    struct res_store st;
    unsigned lba;
    if (argc != 3 || sscanf(argv[2], "%u", &lba) != 1 || !(disk = fopen(argv[1], "rb"))) return 2;
    CHECK(res_open(&st, rd, 0, lba, sect) == 0);
    struct svcmod_slot slot = { .base = ram, .size = sizeof ram, .guard = 64 };
    struct svcmod_def d = { "demo.svc", &slot, &host, &me, 4u, 5 };
    static struct svcmod m, o;

    CHECK(svcmod_tick(&m, 0) == SVCMOD_OFF);
    svcmod_stop(&m, 0, 10);                      /* not running: nothing */
    CHECK(signals == 0);
    CHECK(svcmod_start(&m, &d, &st, sect) == SVCMOD_OK);
    CHECK(slot.user == &m && granted == 1 && got_ep == &host && got_u.owner == &me && got_u.owner_bits == 4u);
    CHECK(got_u.region_base == (uintptr_t)ram + 64 && got_u.region_size == sizeof ram - 128 && got_u.guard == 64);
    CHECK((uint8_t *)got_t.stack >= ram + 64 && (uint8_t *)(got_t.stack + got_t.stack_words) <= ram + sizeof ram - 64);
    for (int i = 0; i < 64; i++) CHECK(ram[i] == 0 && ram[sizeof ram - 1 - (unsigned)i] == 0);   /* the guards' bytes */
    CHECK(svcmod_start(&m, &d, &st, sect) == SVCMOD_EBUSY && svcmod_start(&o, &d, &st, sect) == SVCMOD_EBUSY);
    CHECK(svcmod_tick(&m, 5) == SVCMOD_RUNS);
    svcmod_stop(&m, 0xFFFFFFF0u, 100);           /* over the clock's wrap */
    CHECK(svcmod_tick(&m, 0xFFFFFFF8u) == SVCMOD_STOPS && kills == 0);
    CHECK(signals == MAPP_SVC_EV_STOP && svcmod_tick(&m, 0x20) == SVCMOD_STOPS);
    exits(&m, K_DEATH_EXIT);
    CHECK(svcmod_tick(&m, 0x30) == SVCMOD_ENDED && !m.killed && m.end == K_DEATH_EXIT && !slot.user);
    CHECK(svcmod_tick(&m, 0x31) == SVCMOD_OFF);

    CHECK(svcmod_start(&o, &d, &st, sect) == SVCMOD_OK);          /* by force, then a fault */
    svcmod_stop(&o, 100, 50);
    svcmod_stop(&o, 120, 1000);                  /* asked twice: the first limit holds */
    CHECK(svcmod_tick(&o, 149) == SVCMOD_STOPS && kills == 0);
    CHECK(svcmod_tick(&o, 150) == SVCMOD_ENDED && kills == 1 && o.killed && o.end == K_DEATH_KILLED);
    CHECK(svcmod_start(&o, &d, &st, sect) == SVCMOD_OK && !o.killed);
    exits(&o, K_DEATH_FAULT);
    CHECK(svcmod_tick(&o, 151) == SVCMOD_ENDED && !o.killed && o.end == K_DEATH_FAULT && !slot.user);

    struct svcmod_def x = d;                     /* refusals leave the slot free */
    x.res = "app.mapp";
    CHECK(svcmod_start(&m, &x, &st, sect) == SVCMOD_EREFUSED);
    x.res = "none";
    CHECK(svcmod_start(&m, &x, &st, sect) == SVCMOD_ENOENT);
    x.res = "bad.svc";
    CHECK(svcmod_start(&m, &x, &st, sect) == SVCMOD_EREFUSED);
    x = d;
    x.prio = 10;
    CHECK(svcmod_start(&m, &x, &st, sect) == SVCMOD_EPARAM);
    slot.size = 1024;
    CHECK(svcmod_start(&m, &d, &st, sect) == SVCMOD_ENOMEM);
    slot.size = 128;
    CHECK(svcmod_start(&m, &d, &st, sect) == SVCMOD_EPARAM);
    slot.size = sizeof ram;
    no_task = 1;
    CHECK(svcmod_start(&m, &d, &st, sect) == SVCMOD_ENOMEM);
    no_task = 0;
    CHECK(!slot.user && !m.running && svcmod_start(&m, &d, &st, sect) == SVCMOD_OK);
    exits(&m, K_DEATH_EXIT);
    CHECK(svcmod_tick(&m, 0) == SVCMOD_ENDED);
    st.read = rd;
    x.prio = 5;
    x.res = "crc.svc";                           /* the harness's file has a byte changed after the store was built */
    CHECK(svcmod_start(&m, &x, &st, sect) == SVCMOD_EIO && !slot.user);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    fclose(disk);
    return bad != 0;
}
