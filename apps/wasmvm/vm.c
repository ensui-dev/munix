/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The VM (M11b, the interpreted tier; specs architecture.md § 5.6, D-008): a native app that runs a WebAssembly
 * module (wasm.c). The system starts it with the module in its launch data (app_start.arg / arg_len) and with the
 * module's own permissions. The module sees the same API as a native app (munix/sys.h, munix/app.h built for
 * __wasm__), as imports of module "munix"; every pointer it passes is checked against its own memory here, and
 * again by the kernel and the services when the VM passes the call on. Functions of permissions the module was not
 * granted are not offered: a module that imports one does not load.
 *
 * Exit codes: the module's own (return value of app_main or exit()); 100 + n for trap n (wasm.h, e.g. 121 = out of
 * bounds, 124 = stack exhausted); 1 no module, 2 the module does not load.
 */
#include "munix/app.h"
#include "wasm.h"

static struct wasm_vm vm;
#define CTL_MAX 1024u
static struct wasm_ctl ctl[CTL_MAX];

static void log_s(const char *s) { uint32_t n = 0; while (s[n]) n++; (void)sys_log(s, n); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* ---- the module's functions ---------------------------------------------------------------------------- */
static int h_abi(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; *r = sys_abi(); return WASM_OK; }
static int h_exit(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)r; v->exit_code = (int32_t)a[0]; return WASM_EXIT; }
static int h_yield(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; (void)r; sys_yield(); return WASM_OK; }
static int h_sleep(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)r; sys_sleep((uint32_t)a[0]); return WASM_OK; }
static int h_time_us(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; *r = sys_time_us(); return WASM_OK; }
static int h_time_ms(struct wasm_vm *v, const uint64_t *a, uint64_t *r) { (void)v; (void)a; *r = sys_time_ms(); return WASM_OK; }
static int h_wait(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    uint8_t *got = wasm_mem(v, (uint32_t)a[2], 4);
    if (!got) { *r = (uint32_t)SYS_EFAULT; return WASM_OK; }
    uint32_t g = 0;
    *r = (uint32_t)sys_wait((uint32_t)a[0], (uint32_t)a[1], &g);
    put32(got, g);
    return WASM_OK;
}
static int h_log(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    uint32_t n = (uint32_t)a[1];
    const char *p = wasm_mem(v, (uint32_t)a[0], n);
    *r = (uint32_t)(p ? sys_log(p, n) : SYS_EFAULT);
    return WASM_OK;
}
static int h_gfx_info(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    uint8_t *pw = wasm_mem(v, (uint32_t)a[0], 4), *ph = wasm_mem(v, (uint32_t)a[1], 4);
    int w = 0, h = 0;
    if (!pw || !ph) { *r = (uint32_t)SYS_EFAULT; return WASM_OK; }
    int32_t e = app_gfx_info(&w, &h);
    put32(pw, (uint32_t)w);
    put32(ph, (uint32_t)h);
    *r = (uint32_t)e;
    return WASM_OK;
}
static int h_gfx_fill(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    (void)v;
    *r = (uint32_t)app_gfx_fill((int)(int32_t)a[0], (int)(int32_t)a[1], (int)(int32_t)a[2], (int)(int32_t)a[3],
                                (uint16_t)a[4]);
    return WASM_OK;
}
static int h_gfx_text(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    uint32_t n = (uint32_t)a[3];
    const char *p = wasm_mem(v, (uint32_t)a[2], n);
    *r = (uint32_t)(p ? app_gfx_text_n((int)(int32_t)a[0], (int)(int32_t)a[1], p, n, (uint32_t)a[4], (int)(int32_t)a[5])
                      : SYS_EFAULT);
    return WASM_OK;
}
static int h_gfx_blit(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    int32_t w = (int32_t)a[2], h = (int32_t)a[3];
    const void *p = w > 0 && h > 0 && w <= 296 && h <= 240 ? wasm_mem(v, (uint32_t)a[4], (uint32_t)(w * h * 2)) : 0;
    if (!p || ((uintptr_t)p & 1u)) { *r = (uint32_t)SYS_EFAULT; return WASM_OK; }
    *r = (uint32_t)app_gfx_blit((int)(int32_t)a[0], (int)(int32_t)a[1], w, h, (const uint16_t *)p);
    return WASM_OK;
}
static int h_input_get(struct wasm_vm *v, const uint64_t *a, uint64_t *r)
{
    uint8_t *p = wasm_mem(v, (uint32_t)a[0], 8);
    if (!p) { *r = (uint32_t)SYS_EFAULT; return WASM_OK; }
    struct app_event e;
    int32_t n = app_input_get(&e);
    p[0] = e.key;
    p[1] = e.type;
    put32(p + 4, e.t_ms);
    *r = (uint32_t)n;
    return WASM_OK;
}

static const struct wasm_host base_fns[] = {
    { "abi", ":i", h_abi }, { "exit", "i:", h_exit }, { "yield", ":", h_yield }, { "sleep", "i:", h_sleep },
    { "time_us", ":I", h_time_us }, { "time_ms", ":i", h_time_ms }, { "wait", "iii:i", h_wait },
    { "log", "ii:i", h_log },
};
static const struct wasm_host display_fns[] = {
    { "gfx_info", "ii:i", h_gfx_info }, { "gfx_fill", "iiiii:i", h_gfx_fill }, { "gfx_text", "iiiiii:i", h_gfx_text },
    { "gfx_blit", "iiiii:i", h_gfx_blit },
};
static const struct wasm_host input_fns[] = { { "input_get", "i:i", h_input_get } };

static void log_err(const char *what, int e)
{
    char b[64];
    uint32_t n = 0;
    for (const char *s = what; *s && n < 30; s++) b[n++] = *s;
    for (const char *s = wasm_error(e); *s && n < 63; s++) b[n++] = *s;
    (void)sys_log(b, n);
}

int app_main(const struct app_start *st)
{
    if (!st->arg || !st->arg_len) { log_s("VM: NO MODULE"); return 1; }
    /* the host functions this module may import: its permissions decide */
    static struct wasm_host fns[16];
    unsigned nf = 0;
    for (unsigned i = 0; i < sizeof base_fns / sizeof base_fns[0]; i++) fns[nf++] = base_fns[i];
    if (st->perms & MAPP_P_DISPLAY)
        for (unsigned i = 0; i < sizeof display_fns / sizeof display_fns[0]; i++) fns[nf++] = display_fns[i];
    if (st->perms & MAPP_P_INPUT)
        fns[nf++] = input_fns[0];
    /* the module's memory: whole pages of the heap */
    uintptr_t base = (st->heap_base + 7u) & ~(uintptr_t)7u;
    uint32_t avail = st->heap_size - (uint32_t)(base - st->heap_base);
    uint32_t mem_bytes = (avail / WASM_PAGE) * WASM_PAGE;
    int e = wasm_load(&vm, (const uint8_t *)st->arg, st->arg_len, fns, nf, (uint8_t *)base, mem_bytes, ctl, CTL_MAX);
    if (e) { log_err("VM: LOAD ", e); return 2; }
    /* the module's start block, at its __heap_base (wasm-ld exports it with --export=__heap_base) */
    int64_t hb = wasm_global(&vm, "__heap_base");
    uint32_t sb = hb > 0 ? ((uint32_t)hb + 7u) & ~7u : 1024u;
    uint8_t *p = wasm_mem(&vm, sb, 40);
    if (!p) { log_s("VM: NO ROOM FOR THE START BLOCK"); return 2; }
    uint32_t heap = sb + 40u;
    put32(p + 0, st->abi);
    put32(p + 4, st->perms);
    put32(p + 8, heap);
    put32(p + 12, vm.mem_size > heap ? vm.mem_size - heap : 0);
    put32(p + 16, (uint32_t)st->win_w | (uint32_t)st->win_h << 16);
    put32(p + 20, 0);
    put32(p + 24, vm.mem_size);
    put32(p + 28, 0);
    put32(p + 32, 0);
    uint64_t arg = sb, ret = 0;
    e = wasm_call(&vm, "app_main", &arg, 1, &ret);
    if (e == WASM_OK) return (int32_t)(uint32_t)ret;
    if (e == WASM_EXIT) return vm.exit_code;
    log_err("WASM ", e);
    return 100 - e;
}
