/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Apps from the card in the player: the list and the change-over (services/appsrv/apps) run on the folders' task; the main
   task asks what comes next when an app ends. They get the screen, the keys and a record of their own, nothing else. */
#include "munix/hooks.h"
#include "munix/kernel.h"
#include "munix/mapp.h"
#include "munix/svc_system.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_apps.h"
#include "ap30_player.h"

_Static_assert((int)AP30_NEXT_HOME == APPS_NEXT_HOME && (int)AP30_NEXT_FILE == APPS_NEXT_FILE &&
               (int)AP30_NEXT_AGAIN == APPS_NEXT_AGAIN && (int)AP30_NEXT_STOP == APPS_NEXT_STOP, "the same answers");

static struct appsapp apps;
static uint32_t ms(void) { return (uint32_t)(k_now() / K_TICKS_PER_MS); }
static int ended(uint32_t t) { return appsapp_ended(&apps, t); }
static int next(void) { return appsapp_start(&apps); }
static int leave(void) { return appsapp_leave(&apps); }
static void tick(void *ctx, uint32_t t) { (void)ctx; appsapp_tick(&apps, t); }
static struct svc_hook hook = { .tick = tick, .every_ms = 100 };

/* what an app from the card may ask for; one that asks for more isn't opened */
#define CARD_APPS_MAY (MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_DATA)
_Static_assert(!(CARD_APPS_MAY & (MAPP_P_SYSTEM | MAPP_P_SETTINGS | MAPP_P_PLAYER | MAPP_P_MUSIC)), "switching off, the boot loader, the settings: the player's own");
static SVC_ONCE void start(void)
{
    static const struct ap30_apps a = { ended, next, leave };
    appsapp_init(&apps, ap30_browser(), ap30_app(), CARD_APPS_MAY, ms);
    hooks_add(&hook);
    ap30_apps(&a);
    ap30_can(SYSI_CAN_APPS);
}
SVC_PART(apps, PART_LATE, start);                /* after the themes: they replace the chain of requests, this goes on with it */
