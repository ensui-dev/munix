#pragma GCC optimize("O2,no-tree-loop-distribute-patterns")
/* SPDX-License-Identifier: MIT */
#include "munix/app.h"
static char out[40];
static uint32_t sum;
#define ADD(v) (sum = sum * 31u + (v))
static void say(const char *w, uint32_t v)
{
    char *p = out, b[10]; int k = 0;
    for (const char *s = "BENCH "; *s;) *p++ = *s++;
    while (*w) *p++ = *w++;
    *p++ = ' ';
    do { b[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) *p++ = b[--k];
    *p = 0;
    static int y = 40;
    app_gfx_text(20, y, out, APP_RGB(255, 255, 255), 0, 1);
    y += 14;
}
static uint8_t a[4096], b2[4096];
static uint32_t fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
/* the same work as packed code would do it: app addresses are offsets, each access checked */
static uint8_t area[8192];
static __attribute__((noinline, noreturn)) void trap(void) { sys_exit(99); }
static __attribute__((noinline)) uint32_t bytes_limit(uint8_t *base, uint32_t size)
{
    for (uint32_t r = 0; r < 5; r++) for (uint32_t i = 0; i < 4096; i++) {
        uint32_t x = 4095u - i, y = 4096u + i;
        __asm volatile("" : "+r"(x), "+r"(y));   /* nothing is known about an address: every check stays */
        if (x >= size || y >= size) trap();
        base[y] = (uint8_t)(base[x] + base[y] + r);
    }
    return base[4096 + 77];
}
static __attribute__((noinline)) uint32_t bytes_mask(uint8_t *base)
{
    for (uint32_t r = 0; r < 5; r++) for (uint32_t i = 0; i < 4096; i++) {
        uint32_t x = 4095u - i, y = 4096u + i, z = y;
        __asm volatile("" : "+r"(x), "+r"(y), "+r"(z));
        base[z & 8191u] = (uint8_t)(base[x & 8191u] + base[y & 8191u] + r);
    }
    return base[4096 + 77];
}
static uint32_t depth = 1000;
static __attribute__((noinline)) uint32_t fib2(uint32_t n)
{
    if (!--depth) trap();
    uint32_t v = n < 2 ? n : fib2(n - 1) + fib2(n - 2);
    depth++;
    return v;
}
int app_main(const struct app_start *st)
{
    (void)st;
    app_gfx_fill(0, 0, 296, 240, 0);
    uint64_t t = sys_time_us();
    volatile uint32_t seed = 12345; uint32_t x = seed;
    for (int i = 0; i < 20000; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; }
    seed = x; ADD(x);
    say("MIX", (uint32_t)(sys_time_us() - t)); t = sys_time_us();
    say("CALLS", (seed = fib(18), ADD(seed), (uint32_t)(sys_time_us() - t))); t = sys_time_us();
    for (int r = 0; r < 5; r++) for (int i = 0; i < 4096; i++) b2[i] = (uint8_t)(a[4095 - i] + b2[i] + r);
    seed = b2[77];
    say("BYTES", (uint32_t)(sys_time_us() - t)); for (int i = 0; i < 4096; i++) ADD(b2[i]); t = sys_time_us();
    for (int i = 0; i < 20; i++) app_gfx_fill(180, 130, 100, 100, (uint16_t)i);
    say("FILLS", (uint32_t)(sys_time_us() - t));
    volatile uint32_t sz = sizeof area; t = sys_time_us();
    seed = bytes_limit(area, sz); say("BYTES LIMIT", (uint32_t)(sys_time_us() - t)); for (int i = 0; i < 8192; i++) ADD(area[i]); t = sys_time_us();
    seed = bytes_mask(area); say("BYTES MASK", (uint32_t)(sys_time_us() - t)); for (int i = 0; i < 8192; i++) ADD(area[i]); t = sys_time_us();
    seed = fib2(18); say("CALLS DEPTH", (uint32_t)(sys_time_us() - t)); ADD(seed); say("CHECK SUM", sum);
    for (;;) { struct app_event e; (void)sys_wait(APP_EV_INPUT, SYS_FOREVER, 0); while (app_input_get(&e) == 1) if (e.key == APP_KEY_B) return 0; }
}
