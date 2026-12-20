/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* Test functions for the WebAssembly interpreter (tools/tests/test_wasm_host.py): built both natively and for
   wasm32; every exported function must give the same result in both. */
#include <stdint.h>

#ifdef __wasm__
#define EXPORT(n) __attribute__((export_name(n)))
#else
#define EXPORT(n)
#endif

EXPORT("fib") int32_t fib(int32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
EXPORT("mul64") int64_t mul64(int64_t a, int64_t b) { return a * b + (a >> 3) - (b << 5); }
EXPORT("div64") int64_t div64(int64_t a, int64_t b) { return b ? a / b + a % b : 0; }
EXPORT("udiv32") uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b * 3u + a % b : 7u; }
EXPORT("bits") uint32_t bits(uint32_t x)
{
    return (uint32_t)__builtin_clz(x | 1u) + 7u * (uint32_t)__builtin_ctz(x | 0x80000000u) +
           31u * (uint32_t)__builtin_popcount(x) + ((x << 7) | (x >> 25));
}
EXPORT("bits64") uint64_t bits64(uint64_t x)
{
    return (uint64_t)__builtin_clzll(x | 1u) + 7u * (uint64_t)__builtin_ctzll(x | (1ull << 63)) +
           31u * (uint64_t)__builtin_popcountll(x) + ((x << 13) | (x >> 51));
}
EXPORT("sext") int32_t sext(int32_t x) { return (int8_t)x + (int16_t)(x >> 3) * 3; }
EXPORT("sw") int32_t sw(int32_t x)
{
    switch (x) {
    case 0: return 11; case 1: return 22; case 2: return 33; case 3: return 44; case 5: return 55;
    case 8: return 66; case 9: return 77; default: return -1;
    }
}
static int32_t arr[64];
static int64_t arr64[16];
EXPORT("mem") int32_t mem(int32_t n)
{
    int32_t s = 0;
    for (int32_t i = 0; i < 64; i++) arr[i] = i * n - (i ^ 5);
    for (int32_t i = 0; i < 16; i++) arr64[i] = (int64_t)i << 40 | (uint32_t)i;
    uint8_t *b = (uint8_t *)arr;
    for (int32_t i = 0; i < 256; i++) s += (int8_t)b[i] * (i & 7);
    for (int32_t i = 0; i < 16; i++) s ^= (int32_t)(arr64[i] >> 33);
    int16_t *h = (int16_t *)arr;
    for (int32_t i = 0; i < 128; i++) s += h[i] >> 2;
    return s;
}
static int32_t g_counter = 5;
EXPORT("glob") int32_t glob(int32_t d) { g_counter += d; return g_counter; }
typedef int32_t (*op_fn)(int32_t, int32_t);
static int32_t op_add(int32_t a, int32_t b) { return a + b; }
static int32_t op_sub(int32_t a, int32_t b) { return a - b; }
static int32_t op_mul(int32_t a, int32_t b) { return a * b; }
static volatile op_fn ops[3] = { op_add, op_sub, op_mul };
EXPORT("indirect") int32_t indirect(int32_t i, int32_t a) { return ops[(uint32_t)i % 3u](a, 7) + ops[((uint32_t)i + 1u) % 3u](a, 3); }
EXPORT("loops") int32_t loops(int32_t n)
{
    int32_t s = 0;
    for (int32_t i = 0; i < n; i++) {
        if (i % 3 == 0) continue;
        for (int32_t j = 0; j < i; j++) { if (j > 10) break; s += i * j; }
        s = s > 100000 ? s - 99991 : s;
    }
    return s;
}
EXPORT("pick") int32_t pick(int32_t a, int32_t b) { return a > b ? a - b : b - a; }
EXPORT("shifts64") int64_t shifts64(int64_t a, int32_t s) { return (a << (s & 63)) ^ (a >> (s & 63)) ^ (int64_t)((uint64_t)a >> (s & 63)); }
EXPORT("rot") uint32_t rot(uint32_t a, uint32_t s) { return (a << (s & 31)) | (a >> ((32 - s) & 31)); }

/* traps (wasm only) */
#ifdef __wasm__
EXPORT("t_div0") int32_t t_div0(int32_t a, int32_t b) { return a / b; }
EXPORT("t_ovf") int32_t t_ovf(int32_t a, int32_t b) { return a / b; }
EXPORT("t_oob") int32_t t_oob(int32_t p) { return *(volatile int32_t *)(uintptr_t)(uint32_t)p; }
EXPORT("t_oob_w") void t_oob_w(int32_t p) { *(volatile int32_t *)(uintptr_t)(uint32_t)p = 1; }
EXPORT("t_unreach") void t_unreach(void) { __builtin_trap(); }
EXPORT("t_deep") int32_t t_deep(int32_t n) { volatile int32_t x = n; return n ? t_deep(n + 1) + x : 0; }
static volatile op_fn bad_ops[2] = { op_add, 0 };
EXPORT("t_null") int32_t t_null(int32_t i) { return bad_ops[i & 1](1, 2); }
typedef int64_t (*op64_fn)(int64_t);
EXPORT("t_sig") int64_t t_sig(void) { op64_fn f = (op64_fn)(uintptr_t)(void *)ops[0]; return f(5); }
EXPORT("grow") int32_t grow(int32_t pages) { return __builtin_wasm_memory_grow(0, pages); }
EXPORT("size") int32_t size(void) { return __builtin_wasm_memory_size(0); }
#endif
