/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A piece of RAM lent out: munix/lend.h. */
#include "munix/lend.h"
#include "munix/port.h"

void *lend_take(struct lend *l, volatile uint8_t *stop)
{
    void *p = 0;
    uint32_t k = port_crit_enter();
    if (l->who == LEND_FREE && !l->asked) {
        l->who = LEND_OUT;
        l->stop = stop;
        *stop = 0;
        l->turns++;
        p = l->p;
    }
    port_crit_exit(k);
    return p;
}

void lend_back(struct lend *l)
{
    uint32_t k = port_crit_enter();
    int tell = 0;
    if (l->who == LEND_OUT) {
        l->who = LEND_FREE;
        l->stop = 0;
        tell = l->asked;
    }
    port_crit_exit(k);
    if (tell && l->tell) l->tell();
}

void lend_ask(struct lend *l)
{
    uint32_t k = port_crit_enter();
    if (l->who == LEND_OUT) *l->stop = 1;
    port_crit_exit(k);
}

void *lend_own(struct lend *l)
{
    void *p = 0;
    uint32_t k = port_crit_enter();
    if (l->who == LEND_OUT) {
        l->asked = 1;
        *l->stop = 1;
    } else {
        if (l->who != LEND_OWNER) l->turns++;
        l->who = LEND_OWNER;
        l->asked = 0;
        p = l->p;
    }
    port_crit_exit(k);
    return p;
}

void lend_free(struct lend *l)
{
    uint32_t k = port_crit_enter();
    l->asked = 0;                                /* (a borrower that was asked still stops: it may begin again) */
    if (l->who == LEND_OWNER) l->who = LEND_FREE;
    port_crit_exit(k);
}
