/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host tests of the core A <-> core B ring protocol (munix/coreb_proto.h):
 * full/empty, wrap-around, corrupt indices, and a two-thread SPSC stress run. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "munix/coreb_proto.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static struct coreb_ring ring;

static void basic(void)
{
    struct coreb_rec r = { 0 }, o;
    coreb_ring_init(&ring);
    CHECK(coreb_ring_pop(&ring, &o) == 0);
    for (uint32_t i = 0; i < COREB_RING_N; i++) {
        r.seq = i;
        CHECK(coreb_ring_push(&ring, &r) == 0);
    }
    CHECK(coreb_ring_push(&ring, &r) == -1);            /* full */
    for (uint32_t i = 0; i < COREB_RING_N; i++) {
        CHECK(coreb_ring_pop(&ring, &o) == 1);
        CHECK(o.seq == i);
    }
    CHECK(coreb_ring_pop(&ring, &o) == 0);
}

static void wrap(void)
{
    struct coreb_rec r = { 0 }, o;
    coreb_ring_init(&ring);
    ring.head = ring.tail = 0xFFFFFFF0u;                /* indices wrap through 2^32 */
    for (uint32_t i = 0; i < 100; i++) {
        r.type = 7; r.seq = i; r.w[5] = ~i;
        CHECK(coreb_ring_push(&ring, &r) == 0);
        CHECK(coreb_ring_pop(&ring, &o) == 1);
        CHECK(o.seq == i && o.w[5] == ~i && o.type == 7);
    }
}

static void corrupt(void)
{
    struct coreb_rec r = { 0 }, o;
    coreb_ring_init(&ring);
    ring.head = COREB_RING_N + 5;                       /* producer index beyond the ring */
    CHECK(coreb_ring_pop(&ring, &o) == -2);
    CHECK(ring.tail == 0);
    coreb_ring_init(&ring);
    ring.tail = 3;                                      /* consumer ahead of producer */
    CHECK(coreb_ring_push(&ring, &r) == -1);
    CHECK(coreb_ring_pop(&ring, &o) == -2);
}

#define STRESS_N 2000000u
static void *producer(void *arg)
{
    (void)arg;
    struct coreb_rec r = { 0 };
    for (uint32_t i = 0; i < STRESS_N; i++) {
        r.seq = i;
        for (unsigned k = 0; k < 6; k++)
            r.w[k] = i * 7u + k;
        while (coreb_ring_push(&ring, &r) != 0) {
        }
    }
    return 0;
}

static void stress(void)
{
    pthread_t th;
    struct coreb_rec o;
    uint32_t bad = 0, i = 0;
    coreb_ring_init(&ring);
    pthread_create(&th, 0, producer, 0);
    while (i < STRESS_N) {
        int n = coreb_ring_pop(&ring, &o);
        if (n < 0) { bad++; break; }
        if (n == 0)
            continue;
        if (o.seq != i)
            bad++;
        for (unsigned k = 0; k < 6; k++)
            if (o.w[k] != i * 7u + k)
                bad++;
        i++;
    }
    pthread_join(th, 0);
    CHECK(bad == 0);
    CHECK(i == STRESS_N);
}

int main(void)
{
    basic();
    wrap();
    corrupt();
    stress();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
