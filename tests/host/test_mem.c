/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Memory that changes hands (munix/mem.h): the rules one by one, then random calls against a plain model. */
#include <stdio.h>
#include <string.h>
#include "munix/mem.h"
#include "munix/port.h"

static int crit, checks, bad;
uint32_t port_crit_enter(void) { return (uint32_t)crit++; }
void port_crit_exit(uint32_t old) { crit = (int)old; }
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 20) printf("line %d: %s\n", __LINE__, #c); } } while (0)

#define N 64u
static uint32_t ram[N * MEM_STEP / 4u + 8u] __attribute__((aligned(1024)));
static uint8_t own[N], *R = (uint8_t *)ram;
static struct mem_pool p;
static int wants[MEM_HOLDERS], gots[MEM_HOLDERS];
static uint32_t asked_for;
static void want(void *c, uint32_t bytes) { CHECK(!crit); wants[(uintptr_t)c]++; asked_for = bytes; }
static void got(void *c) { CHECK(!crit); gots[(uintptr_t)c]++; }
static int zero(const uint8_t *a, uint32_t n) { while (n--) if (*a++) return 0; return 1; }

#define H(i) [i] = { .want = want, .got = got, .ctx = (void *)(uintptr_t)(i) }
#define C(i) [i] = { .got = got, .ctx = (void *)(uintptr_t)(i), .cache = 1 }
static const struct mem_holder plain[] = { H(1), H(2), H(3), H(4), H(5), H(6), H(7) },
    mixed[] = { H(1), H(2), H(3), H(4), C(5), C(6) },
    timed[] = { [1] = { .want = want, .back_ms = 80 }, [2] = { .want = want, .back_ms = 81 }, [3] = { .want = want }, [4] = { .cache = 1 }, [5] = { .got = got }, [6] = { .back_ms = 80 } };
#define T(t) t, sizeof t / sizeof *t

static void fresh(const struct mem_holder *who, unsigned holders)
{
    memset(ram, 0x5A, sizeof(ram));
    mem_pool_init(&p, (uintptr_t)R, N * MEM_STEP, own, who, holders);
    memset(wants, 0, sizeof(wants));
    memset(gots, 0, sizeof(gots));
}

static void rules(void)
{
    uint32_t f, l;
    fresh(T(plain));
    CHECK(!mem_get(&p, 8, 1024, MEM_NEEDED) && mem_claim(&p, 8, R, 1024) < 0 && mem_claim(&p, 0, R, 1024) < 0);   /* not in the table */
    uint8_t *a = mem_get(&p, 1, 1500, MEM_NEEDED), *b = mem_get(&p, 2, 4096, MEM_SPARE);
    CHECK(a == R && b == R + (N - 4u) * MEM_STEP && zero(a, 2048) && zero(b, 4096));   /* from the two ends */
    CHECK(!mem_get(&p, 3, (N - 5u) * MEM_STEP, MEM_NEEDED) && !mem_get(&p, 3, 0, MEM_NEEDED) && !mem_get(&p, 0, 9, MEM_NEEDED));
    CHECK(!mem_get(&p, 3, 0xFFFFFFFFu, MEM_SPARE));
    mem_info(&p, &f, &l);
    CHECK(f == (N - 6u) * MEM_STEP && l == f);
    /* whose is it: pointer checks at every edge */
    CHECK(mem_owns(&p, 1, (uintptr_t)a, 2048) && !mem_owns(&p, 1, (uintptr_t)a, 2049) && mem_owns(&p, 1, (uintptr_t)a + 2047, 1));
    CHECK(!mem_owns(&p, 2, (uintptr_t)a, 1) && !mem_owns(&p, 1, (uintptr_t)a - 1u, 1) && !mem_owns(&p, 0, (uintptr_t)a + 4096, 1));
    CHECK(mem_owns(&p, 2, (uintptr_t)b, 4096) && !mem_owns(&p, 2, (uintptr_t)b, 4097) && !mem_owns(&p, 2, (uintptr_t)b + 4096, 0));
    CHECK(!mem_owns(&p, 1, (uintptr_t)a + 16, 0xFFFFFFF0u));
    /* giving back: never another's, never twice, any part in whole steps */
    CHECK(mem_put(&p, 2, a, 1024) < 0 && mem_put(&p, 1, a + 4, 1024) < 0 && mem_put(&p, 1, a, 3000) < 0 && mem_put(&p, 1, a, 0) < 0);
    CHECK(mem_put(&p, 2, b, 1024) == 0 && mem_put(&p, 2, b, 1024) < 0 && mem_put(&p, 2, b + 1024, 3072) == 0);
    CHECK(mem_put(&p, 1, a, 1500) == 0);
    mem_info(&p, &f, &l);
    CHECK(f == N * MEM_STEP && l == f && !p.scribbles);
    /* asked: those with something, not the one who asks */
    a = mem_get(&p, 1, 1024, MEM_SPARE);
    b = mem_get(&p, 2, 1024, MEM_SPARE);
    mem_ask(&p, 1, 7000);
    CHECK(asked_for == 7000 && wants[2] == 1 && !wants[1] && !wants[3]);
    /* a claim: only the area's holders are asked, nobody new gets in, it is settled by the last piece */
    CHECK(mem_claim(&p, 5, R + 60u * MEM_STEP, 4096) == 0 && wants[1] == 1 && wants[2] == 2 && !wants[3]);
    CHECK(asked_for == 4096 && mem_waiting(&p) == (1u << 1 | 1u << 2));
    mem_info(&p, &f, &l);
    CHECK(f == 60u * MEM_STEP && l == f);        /* the claimed area is promised */
    CHECK(mem_claim(&p, 6, R, 1024) < 0);        /* one at a time */
    uint8_t *c = mem_get(&p, 3, 1024, MEM_SPARE);
    CHECK(c == R + 59u * MEM_STEP);              /* below the area, though it has room */
    mem_put(&p, 1, a, 1024);
    CHECK(!gots[5] && mem_waiting(&p) == 1u << 2);
    mem_drop(&p, 2);                             /* gone without giving back */
    CHECK(gots[5] == 1 && !mem_waiting(&p) && mem_owns(&p, 5, (uintptr_t)R + 60u * MEM_STEP, 4096));
    CHECK(mem_put(&p, 5, R + 60u * MEM_STEP, 4096) == 0 && mem_claim(&p, 5, R + 60u * MEM_STEP, 4096) == 1 && gots[5] == 1);
    CHECK(mem_claim(&p, 5, R + 62u * MEM_STEP, 4096) < 0 && mem_claim(&p, 5, R + 1u, 1024) < 0);
    /* a claimer that ends leaves the way open */
    CHECK(mem_claim(&p, 6, c, 1024) == 0);
    CHECK(!mem_get(&p, 7, 60u * MEM_STEP, MEM_NEEDED));
    mem_drop(&p, 6);
    mem_drop(&p, 3);
    CHECK(!gots[6] && mem_get(&p, 7, 60u * MEM_STEP, MEM_NEEDED) == R);
    /* a write after giving back is found when the piece is handed out again */
    CHECK(mem_put(&p, 7, R, 60u * MEM_STEP) == 0);
    R[5000] = 1;
    CHECK(mem_get(&p, 1, 4096, MEM_NEEDED) == R && !p.scribbles);
    CHECK(mem_get(&p, 1, 4096, MEM_NEEDED) == R + 4096 && p.scribbles == 1 && p.scribble_at == (uintptr_t)R + 5000);
}

/* caches: gone without a word when somebody needs the room, but never while in use */
static void caches(void)
{
    uint32_t f, l;
    fresh(T(mixed));
    uint8_t *a = mem_get(&p, 5, 8192, MEM_SPARE), *b = mem_get(&p, 6, 8192, MEM_SPARE);
    CHECK(a == R + 56u * MEM_STEP && b == R + 48u * MEM_STEP);
    mem_info(&p, &f, &l);
    CHECK(f == 48u * MEM_STEP && l == f);
    CHECK(mem_use(&p, 5, a, 8192) && !mem_use(&p, 5, a, 8193) && !mem_use(&p, 5, b, 1) && !mem_use(&p, 5, a, 0) && !mem_use(&p, 0, a, 1));
    CHECK(!mem_get(&p, 6, 49u * MEM_STEP, MEM_NEEDED) && mem_owns(&p, 5, (uintptr_t)a, 8192));    /* not for another cache */
    uint8_t *c = mem_get(&p, 1, 48u * MEM_STEP, MEM_NEEDED);
    CHECK(c == R && mem_owns(&p, 6, (uintptr_t)b, 8192));                                          /* there was room without */
    CHECK(!mem_get(&p, 2, 9u * MEM_STEP, MEM_SPARE) && mem_owns(&p, 6, (uintptr_t)b, 8192));       /* no use: nothing taken */
    uint8_t *d = mem_get(&p, 2, 2048, MEM_SPARE);
    CHECK(d == b + 6144 && zero(d, 2048) && !wants[6] && !mem_use(&p, 6, b, 8192) && mem_use(&p, 6, b, 6144));   /* 5 is in use: 6 goes */
    mem_done(&p, 6);
    mem_drop(&p, 6);
    /* a claim: a loose cache doesn't hold it up, one in use does until it is done, and isn't taken into use again */
    CHECK(mem_claim(&p, 3, b, 6144) == 1 && !mem_put(&p, 3, b, 6144));
    CHECK(mem_claim(&p, 3, a, 8192) == 0 && mem_waiting(&p) == 1u << 5 && !mem_use(&p, 5, a, 1) && !gots[3]);
    mem_done(&p, 5);
    CHECK(gots[3] == 1 && mem_owns(&p, 3, (uintptr_t)a, 8192) && !mem_use(&p, 5, a, 1));
    mem_done(&p, 5);                             /* once too often: nothing happens */
    CHECK(gots[3] == 1 && !p.used[5] && !p.scribbles);
    /* it uses one piece while another of its is wanted: done with that, it gets neither until the claimer has its area */
    CHECK(!mem_put(&p, 3, a, 8192) && mem_get(&p, 5, 4096, MEM_SPARE) == a + 4096 && mem_get(&p, 5, 4096, MEM_SPARE) == a && mem_use(&p, 5, a, 4096));
    CHECK(mem_claim(&p, 3, a + 4096, 4096) == 0 && !mem_use(&p, 5, a, 1));
    mem_done(&p, 5);
    CHECK(gots[3] == 2 && mem_owns(&p, 3, (uintptr_t)a + 4096, 4096) && mem_use(&p, 5, a, 4096));
    mem_done(&p, 5);
    CHECK(!mem_put(&p, 3, a + 4096, 4096) && !mem_put(&p, 5, a, 4096) && mem_get(&p, 3, 8192, MEM_SPARE) == a);
    /* its task gone in the middle of a use */
    CHECK(!mem_put(&p, 3, a, 8192) && mem_get(&p, 5, 8192, MEM_SPARE) == a && mem_use(&p, 5, a, 1) && !mem_use(&p, 5, a, 1));
    CHECK(mem_claim(&p, 3, a, 8192) == 0);
    mem_drop(&p, 5);
    CHECK(gots[3] == 3 && !p.used[5]);
    /* only who promises to be back in time borrows from a pool with an owner; a cache always may */
    fresh(T(timed));
    p.lend_ms = 80;
    CHECK(mem_get(&p, 1, 1024, MEM_SPARE) && !mem_get(&p, 2, 1024, MEM_SPARE) && !mem_get(&p, 3, 1024, MEM_SPARE) && !mem_get(&p, 6, 1024, MEM_SPARE) && mem_get(&p, 4, 1024, MEM_SPARE));
    CHECK(!mem_put(&p, 1, R + 63u * MEM_STEP, 1024) && mem_claim(&p, 5, R, N * MEM_STEP) == 1);
    /* a write after giving back is found at a claim too */
    CHECK(!mem_put(&p, 5, R, N * MEM_STEP) && !p.scribbles);
    R[7000] = 1;
    CHECK(mem_claim(&p, 5, R, 8192) == 1 && p.scribbles == 1 && p.scribble_at == (uintptr_t)R + 7000);
}

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

/* 1..4 plain holders, 5 and 6 caches */
static int loose_m(const uint8_t *m, uint32_t i, const uint8_t *in_use) { return m[i] >= 5 && !in_use[m[i]]; }
static void model(void)
{
    static uint8_t m[N], in_use[8];
    uint32_t evicted = 0, uses = 0, gone = 0;
    uint32_t got_n = 0, full = 0, claims = 0;
    fresh(T(mixed));
    memset(m, 0, sizeof(m));
    uint32_t ca = 0, cn = 0;
    unsigned cid = 0;
    for (uint32_t step = 0; step < 300000u; step++) {
        unsigned id = 1u + rnd(6);
        uint32_t n = 1u + rnd(rnd(4) ? 6u : 40u), at = rnd(N), what = rnd(100);
        int g0 = gots[cid], now_free;
        if (what < 45) {
            enum mem_kind kind = rnd(2) ? MEM_NEEDED : MEM_SPARE;
            int want_at = -1;
            for (uint32_t s = 0; s < 2u * (N - n + 1u) && want_at < 0; s++) {
                uint32_t r = s % (N - n + 1u), a = kind == MEM_NEEDED ? r : N - n - r, i = 0;
                int take = s > N - n;
                if (take && id >= 5) break;
                while (i < n && (!m[a + i] || (take && loose_m(m, a + i, in_use))) && (!cn || cid == id || a + i < ca || a + i >= ca + cn)) i++;
                if (i == n) want_at = (int)a;
            }
            uint8_t *q = mem_get(&p, id, n * MEM_STEP - rnd(MEM_STEP), kind);
            CHECK(q == (want_at < 0 ? 0 : R + (uint32_t)want_at * MEM_STEP));
            if (q) {
                CHECK(q[0] == 0 && zero(q + n * MEM_STEP - 64u, 64) && zero(q + rnd(n) * MEM_STEP, 128));
                memset(q, (int)(0x80u + id), n * MEM_STEP);
                for (uint32_t i = 0; i < n; i++) evicted += m[(uint32_t)want_at + i] != 0;
                memset(m + want_at, (int)id, n);
                got_n++;
            } else full++;
        } else if (what < 60) {                  /* a cache looks, uses, is done */
            id = 5u + rnd(2);
            if (in_use[id] && rnd(3)) { mem_done(&p, id); in_use[id] = 0; }
            else {
                for (uint32_t i = rnd(N), t = 0; t < N && m[at] != id; t++) at = (i + t) % N;
                n = 1u + rnd(3);
                uint32_t i = 0;
                while (i < n && at + i < N && m[at + i] == id) i++;
                int kept = in_use[id];           /* or a claimer waits for a step of its */
                for (uint32_t j = 0; j < cn; j++) kept |= cid != id && m[ca + j] == id;
                int ok = mem_use(&p, id, R + at * MEM_STEP, n * MEM_STEP);
                CHECK(ok == (i == n && !kept));
                if (ok) { uses++; in_use[id] = 1; CHECK(R[at * MEM_STEP] == 0x80u + id); } else gone++;
            }
        } else if (what < 85) {
            uint32_t i = 0;
            if (m[at] && rnd(8)) id = m[at];
            while (i < n && at + i < N && m[at + i] == id) i++;
            int ok = i == n;
            if (ok) CHECK(R[at * MEM_STEP] == 0x80u + id && R[(at + n) * MEM_STEP - 1u] == 0x80u + id);   /* untouched by others */
            CHECK((mem_put(&p, id, R + at * MEM_STEP, n * MEM_STEP) == 0) == ok);
            if (ok) memset(m + at, 0, n);
        } else if (what < 90) {
            mem_drop(&p, id);
            for (uint32_t i = 0; i < N; i++) if (m[i] == id) m[i] = 0;
            in_use[id] = 0;
            if (cid == id) cn = 0;
        } else {
            int in = at + n <= N, r = mem_claim(&p, id, R + at * MEM_STEP, n * MEM_STEP);
            if (!in || cn) CHECK(r == -1);
            else {
                claims++;
                ca = at; cn = n; cid = id; g0 = gots[cid];
                now_free = 1;
                for (uint32_t i = 0; i < n; i++) now_free &= !m[at + i] || m[at + i] == id || loose_m(m, at + i, in_use);
                CHECK(r == now_free);
                if (r == 1) { memset(m + at, (int)id, n); memset(R + at * MEM_STEP, (int)(0x80u + id), n * MEM_STEP); cn = 0; }
            }
        }
        if (cn) {
            now_free = 1;
            for (uint32_t i = 0; i < cn; i++) now_free &= !m[ca + i] || m[ca + i] == cid || loose_m(m, ca + i, in_use);
            if (now_free) {
                memset(m + ca, (int)cid, cn);
                memset(R + ca * MEM_STEP, (int)(0x80u + cid), cn * MEM_STEP);
                cn = 0;
                CHECK(gots[cid] == g0 + 1);
            } else CHECK(gots[cid] == g0);
        }
        CHECK(!memcmp(m, own, N) && !crit && !p.scribbles);
    }
    printf("%u pieces, %u times no room, %u claims, %u KiB taken from caches, %u uses, %u refused\n", got_n, full, claims, evicted, uses, gone);
    CHECK(evicted > 1000u && uses > 1000u && gone > 1000u);
    CHECK(got_n > 20000u && full > 5000u && claims > 1000u);
}

int main(void)
{
    rules();
    caches();
    model();
    CHECK(ram[N * MEM_STEP / 4u] == 0x5A5A5A5Au);
    printf("%s %d checks\n", bad ? "FAIL" : "PASS", checks);
    return bad != 0;
}
