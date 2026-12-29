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
static void want(void *c) { CHECK(!crit); wants[(uintptr_t)c]++; }
static void got(void *c) { CHECK(!crit); gots[(uintptr_t)c]++; }
static int zero(const uint8_t *a, uint32_t n) { while (n--) if (*a++) return 0; return 1; }

static void fresh(void)
{
    memset(ram, 0x5A, sizeof(ram));
    mem_pool_init(&p, (uintptr_t)R, N * MEM_STEP, own);
    for (unsigned i = 1; i < MEM_HOLDERS; i++) CHECK(!mem_holder(&p, i, &(struct mem_holder){ want, got, (void *)(uintptr_t)i }));
    memset(wants, 0, sizeof(wants));
    memset(gots, 0, sizeof(gots));
}

static void rules(void)
{
    uint32_t f, l;
    fresh();
    CHECK(mem_holder(&p, 0, &(struct mem_holder){ 0 }) < 0 && mem_holder(&p, MEM_HOLDERS, &(struct mem_holder){ 0 }) < 0);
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
    mem_ask(&p, 1);
    CHECK(wants[2] == 1 && !wants[1] && !wants[3]);
    /* a claim: only the area's holders are asked, nobody new gets in, it is settled by the last piece */
    CHECK(mem_claim(&p, 5, R + 60u * MEM_STEP, 4096) == 0 && wants[1] == 1 && wants[2] == 2 && !wants[3]);
    CHECK(mem_claim(&p, 6, R, 1024) < 0);        /* one at a time */
    uint8_t *c = mem_get(&p, 3, 1024, MEM_SPARE);
    CHECK(c == R + 59u * MEM_STEP);              /* below the area, though it has room */
    mem_put(&p, 1, a, 1024);
    CHECK(!gots[5]);
    mem_drop(&p, 2);                             /* gone without giving back */
    CHECK(gots[5] == 1 && mem_owns(&p, 5, (uintptr_t)R + 60u * MEM_STEP, 4096));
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

static uint32_t seed = 1;
static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

static void model(void)
{
    static uint8_t m[N];
    uint32_t got_n = 0, full = 0, claims = 0;
    fresh();
    memset(m, 0, sizeof(m));
    uint32_t ca = 0, cn = 0;
    unsigned cid = 0;
    for (uint32_t step = 0; step < 200000u; step++) {
        unsigned id = 1u + rnd(6);
        uint32_t n = 1u + rnd(rnd(4) ? 6u : 40u), at = rnd(N), what = rnd(100);
        int g0 = gots[cid], now_free;
        if (what < 45) {
            enum mem_kind kind = rnd(2) ? MEM_NEEDED : MEM_SPARE;
            int want_at = -1;
            for (uint32_t s = 0; s + n <= N && want_at < 0; s++) {
                uint32_t a = kind == MEM_NEEDED ? s : N - n - s, i = 0;
                while (i < n && !m[a + i] && (!cn || cid == id || a + i < ca || a + i >= ca + cn)) i++;
                if (i == n) want_at = (int)a;
            }
            uint8_t *q = mem_get(&p, id, n * MEM_STEP - rnd(MEM_STEP), kind);
            CHECK(q == (want_at < 0 ? 0 : R + (uint32_t)want_at * MEM_STEP));
            if (q) {
                CHECK(q[0] == 0 && zero(q + n * MEM_STEP - 64u, 64) && zero(q + rnd(n) * MEM_STEP, 128));
                memset(q, (int)(0x80u + id), n * MEM_STEP);
                memset(m + want_at, (int)id, n);
                got_n++;
            } else full++;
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
            if (cid == id) cn = 0;
        } else {
            int in = at + n <= N, r = mem_claim(&p, id, R + at * MEM_STEP, n * MEM_STEP);
            if (!in || cn) CHECK(r == -1);
            else {
                claims++;
                ca = at; cn = n; cid = id; g0 = gots[cid];
                now_free = 1;
                for (uint32_t i = 0; i < n; i++) now_free &= !m[at + i] || m[at + i] == id;
                CHECK(r == now_free);
                if (r == 1) { memset(m + at, (int)id, n); memset(R + at * MEM_STEP, (int)(0x80u + id), n * MEM_STEP); cn = 0; }
            }
        }
        if (cn) {
            now_free = 1;
            for (uint32_t i = 0; i < cn; i++) now_free &= !m[ca + i] || m[ca + i] == cid;
            if (now_free) {
                memset(m + ca, (int)cid, cn);
                memset(R + ca * MEM_STEP, (int)(0x80u + cid), cn * MEM_STEP);
                cn = 0;
                CHECK(gots[cid] == g0 + 1);
            } else CHECK(gots[cid] == g0);
        }
        CHECK(!memcmp(m, own, N) && !crit && !p.scribbles);
    }
    printf("%u pieces, %u times no room, %u claims\n", got_n, full, claims);
    CHECK(got_n > 20000u && full > 5000u && claims > 1000u);
}

int main(void)
{
    rules();
    model();
    CHECK(ram[N * MEM_STEP / 4u] == 0x5A5A5A5Au);
    printf("%s %d checks\n", bad ? "FAIL" : "PASS", checks);
    return bad != 0;
}
