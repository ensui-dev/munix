/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 *
 * Minimal freestanding runtime for the link test (size stand-ins for what the core-B executive would provide). */
#include <stddef.h>

void *memcpy(void *d, const void *s, size_t n) { char *a = d; const char *b = s; while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, size_t n)
{
    char *a = d; const char *b = s;
    if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, size_t n) { char *a = d; while (n--) *a++ = (char)c; return d; }
void __assert_func(const char *f, int l, const char *fn, const char *e) { (void)f; (void)l; (void)fn; (void)e; for (;;) ; }

/* setjmp/longjmp for ARMv7-M: r4-r11, sp, lr (40 bytes of jmp_buf). */
__attribute__((naked)) int setjmp(void *env)
{
    __asm volatile("mov r12, sp\n stmia r0!, {r4-r11, r12, lr}\n movs r0, #0\n bx lr\n");
}
__attribute__((naked, noreturn)) void longjmp(void *env, int val)
{
    __asm volatile("ldmia r0!, {r4-r11, r12, lr}\n mov sp, r12\n movs r0, r1\n it eq\n moveq r0, #1\n bx lr\n");
}

unsigned char lc_api_obj[16] __attribute__((aligned(8)));
unsigned char lc_memtabs[16] __attribute__((aligned(8)));
void *lc_mem[4];
