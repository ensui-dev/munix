/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * A small WebAssembly interpreter (M11b, the interpreted tier; specs architecture.md § 5.6, D-008), written from the
 * WebAssembly Core Specification 1.0 (W3C Recommendation, 2019-12-05): the binary format (chapter 5) and the
 * execution rules (chapter 4) for the integer subset: i32 / i64 values, all integer instructions, control flow,
 * calls (direct and through the table), globals, one linear memory, data and element segments, imports of host
 * functions. Floating-point types and instructions are refused at load time.
 *
 * Isolation without a validator: a module is not validated ahead of time. Instead every access the interpreter
 * makes on the module's behalf is checked when it happens: linear memory bounds, the value, label and call stacks,
 * local, global, table and function indices, branch depths, call_indirect signatures. A malformed or hostile module
 * can therefore produce wrong results or a trap, but it can never make the interpreter read or write outside the
 * module's own memory and the interpreter's own arrays. No recursion in the interpreter itself: calls use an
 * explicit frame stack.
 *
 * Portable C (host-tested: tools/tests/test_wasm_host.py), no allocation: all state lives in a caller-given buffer.
 */
#ifndef MUNIX_WASM_H
#define MUNIX_WASM_H

#include <stdint.h>

#define WASM_PAGE 65536u

enum wasm_err {
    WASM_OK = 0,
    /* loading */
    WASM_EMAGIC = -1,       /* not a WebAssembly 1.0 binary */
    WASM_EMALFORMED = -2,   /* a section or an immediate runs past its end, a bad count */
    WASM_EUNSUPPORTED = -3, /* floats, several memories, a feature beyond the subset */
    WASM_ELIMIT = -4,       /* more types / functions / ... than this interpreter holds, or no room */
    WASM_EIMPORT = -5,      /* an import the host does not provide, or with another signature */
    WASM_ENOEXPORT = -6,    /* the function to run is not exported */
    /* running (traps) */
    WASM_TRAP_UNREACHABLE = -20,
    WASM_TRAP_MEMORY = -21,         /* out-of-bounds load or store */
    WASM_TRAP_DIV = -22,            /* integer division by zero */
    WASM_TRAP_OVERFLOW = -23,       /* signed division overflow */
    WASM_TRAP_STACK = -24,          /* value, label or call stack exhausted (deep recursion) */
    WASM_TRAP_TABLE = -25,          /* call_indirect: index outside the table, or an empty entry */
    WASM_TRAP_SIGNATURE = -26,      /* call_indirect: the function's type differs */
    WASM_TRAP_BAD_CODE = -27,       /* an opcode or operand the subset does not know, a branch to no label */
    WASM_TRAP_HOST = -28,           /* a host function refused (its own error) */
    WASM_EXIT = -29,                /* the module asked to stop (exit host call); wasm_vm.exit_code */
    WASM_TRAP_FUEL = -30,           /* the instruction budget (wasm_vm.fuel) ran out */
};

#define WASM_MAX_TYPES    64u
#define WASM_MAX_FUNCS    512u
#define WASM_MAX_IMPORTS  32u
#define WASM_MAX_GLOBALS  32u
#define WASM_MAX_TABLE    256u
#define WASM_MAX_PARAMS   16u
#define WASM_MAX_LOCALS   256u      /* params + locals of one function */
#define WASM_STACK        2048u     /* value stack entries (64-bit), locals included: at most, and at least */
#define WASM_STACK_MIN    512u
#define WASM_LABELS       256u
#define WASM_FRAMES       128u      /* call depth */

struct wasm_vm;
/* a host function: args[0..n) in, *ret out (when the type has a result); WASM_OK or a trap / WASM_EXIT */
typedef int (*wasm_host_fn)(struct wasm_vm *vm, const uint64_t *args, uint64_t *ret);
struct wasm_host {
    const char *name;           /* import name in module "munix" */
    const char *sig;            /* params then ':' then result, e.g. "iiiii:i", ":i", "ii:" ('i' = i32, 'I' = i64) */
    wasm_host_fn fn;
};

struct wasm_type { uint8_t np, nr, rt; uint8_t p[WASM_MAX_PARAMS]; };    /* 0x7F i32, 0x7E i64 */
struct wasm_func { uint16_t type; uint16_t import; const uint8_t *code, *end; uint16_t nlocals; uint32_t ctl0, nctl; };
struct wasm_ctl { uint32_t at, end, els; };     /* block / loop / if at code offset `at`: its end and else */

/* a piece the host lent: the module reaches it at `at`, an address behind everything its own memory can have; n 0 = none */
#define WASM_LOANS 8u
struct wasm_loan { uint32_t at, n; uint8_t *p; };

struct wasm_vm {
    /* the module */
    const uint8_t *bin;
    uint32_t len;
    struct wasm_type types[WASM_MAX_TYPES];
    uint32_t ntypes;
    struct wasm_func *funcs;                    /* in the work area, as are ctl and stack */
    uint32_t nfuncs, nimports;
    const struct wasm_host *host[WASM_MAX_IMPORTS];
    uint64_t globals[WASM_MAX_GLOBALS];
    uint8_t gtype[WASM_MAX_GLOBALS], gmut[WASM_MAX_GLOBALS];
    uint32_t nglobals;
    int32_t table[WASM_MAX_TABLE];              /* function index, -1 = empty */
    uint32_t ntable;
    struct wasm_ctl *ctl;                       /* control side table (block ends) */
    uint32_t nctl, ctl_cap;
    /* linear memory */
    uint8_t *mem;
    uint32_t mem_size, mem_max;                 /* bytes it can use; what memory.grow may reach */
    uint32_t pages;                             /* what memory.size says: more than mem_size when only a part is there */
    struct wasm_loan loan[WASM_LOANS];          /* memory beside its own, which can go back (WebAssembly's only grows) */
    /* running */
    uint64_t *stack;
    uint32_t nstack;                            /* its entries; 0 until the module is loaded */
    uint32_t steps_hi;                          /* executed instructions / 2^20 (statistics) */
    uint32_t steps;
    uint64_t fuel;                              /* instructions left for this call, 0 = no limit (the kernel
                                                   pre-empts the VM anyway; tests set one) */
    int32_t exit_code;
    void *user;                                 /* the host's context */
};

/* Load: parse the binary (kept by reference: it must stay), resolve imports against hosts[0..nhosts), apply the
   data and element segments into mem (mem_bytes long). The module gets its pages, as far as mem_bytes has whole ones; with
   less than its first pages it loads when `least` bytes are there, and what lies behind mem_bytes is out of bounds: a page
   is 64 KiB, and few modules use all of it. work (8-byte aligned) holds what depends on the module, one behind the other: a
   record per function, one per block, loop and if, and the value stack in the rest. Both
   must stay; WASM_ELIMIT when WASM_STACK_MIN entries don't fit any more. */
int wasm_load(struct wasm_vm *vm, const uint8_t *bin, uint32_t len, const struct wasm_host *hosts, unsigned nhosts,
              uint8_t *mem, uint32_t mem_bytes, uint32_t least, void *work, uint32_t work_bytes);
/* call the exported function `name` with args; *ret gets its result (if any) */
int wasm_call(struct wasm_vm *vm, const char *name, const uint64_t *args, unsigned nargs, uint64_t *ret);
/* the exported global `name` (an i32), or -1 */
int64_t wasm_global(const struct wasm_vm *vm, const char *name);
/* [off, off + n) inside the module's memory: its address, else NULL */
void *wasm_mem(struct wasm_vm *vm, uint32_t off, uint32_t n);
const char *wasm_error(int e);

#endif
