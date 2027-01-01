/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer target for the WebAssembly interpreter (apps/wasmvm/wasm.c): the input is a module; it is loaded with a
 * small host table and, if it loads, its first exports are run with an instruction budget. ASan / UBSan watch that
 * nothing the module does reaches outside the interpreter's own arrays and the module's memory.
 * Build: clang -fsanitize=fuzzer,address,undefined (tools/fuzz_apps.sh).
 */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include "wasm.h"

static struct wasm_vm vm;
static uint8_t mem[2 * WASM_PAGE];

static int h_log(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { *r = wasm_mem(v, (uint32_t)a[0], (uint32_t)a[1]) != 0; return WASM_OK; }
static int h_exit(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)r; v->exit_code = (int32_t)a[0]; return WASM_EXIT; }
static const struct wasm_host hosts[] = { { "log", "ii:i", h_log }, { "exit", "i:", h_exit } };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 65536)
        return 0;
    /* the work area in blocks of their own, a large and a small one: the sanitizer sees a write behind either */
    static uint64_t *area[2];
    static const uint32_t bytes[2] = { 65536u, WASM_STACK_MIN * 8u + 600u };
    unsigned which = size & 1u;
    if (!area[which] && !(area[which] = malloc(bytes[which]))) return 0;
    if (wasm_load(&vm, data, (uint32_t)size, hosts, 2, mem, sizeof mem, sizeof mem, area[which], bytes[which]) != WASM_OK)
        return 0;
    static const char *const names[] = { "app_main", "fib", "mem", "loops", "indirect", "f", "g" };
    uint64_t args[4] = { 3, 9, 27, 81 }, r;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        vm.fuel = 100000;
        for (unsigned n = 0; n <= 2; n++)
            (void)wasm_call(&vm, names[i], args, n, &r);
    }
    return 0;
}
