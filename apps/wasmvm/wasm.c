/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * WebAssembly interpreter, integer subset: wasm.h. Written from the WebAssembly Core Specification 1.0: § 5 (binary
 * format: LEB128 integers, sections 0-11, instruction encodings) and § 4 (execution: labels, frames, traps).
 * Every operand the module supplies is checked where it is used (no ahead-of-time validation; wasm.h).
 */
#include "wasm.h"

/* ---- reading the binary ------------------------------------------------------------------------------------ */
struct rd { const uint8_t *p, *end; int err; };

static uint8_t u8(struct rd *r)
{
    if (r->p >= r->end) { r->err = WASM_EMALFORMED; return 0; }
    return *r->p++;
}
/* LEB128 as the WebAssembly spec has it (binary format, Integers): at most ceil(bits / 7) bytes; in the last byte the
   bits past `bits` must be zero (unsigned) or copies of the sign bit (signed). Anything else is malformed, and no
   shift ever reaches 64. */
static uint64_t uleb(struct rd *r, unsigned bits)
{
    uint64_t v = 0;
    for (unsigned shift = 0; shift < bits; shift += 7) {
        uint8_t b = u8(r);
        if (r->err) return 0;
        uint64_t d = b & 0x7Fu;
        if (shift + 7u > bits && (d >> (bits - shift))) break;      /* unused bits set in the last byte */
        v |= d << shift;
        if (!(b & 0x80u)) return v;
    }
    r->err = WASM_EMALFORMED;                    /* too long, or the last byte too big */
    return 0;
}
static int64_t sleb(struct rd *r, unsigned bits)
{
    uint64_t v = 0;
    unsigned shift = 0;
    uint8_t b;
    do {
        if (shift >= bits) { r->err = WASM_EMALFORMED; return 0; }   /* more than ceil(bits / 7) bytes */
        b = u8(r);
        if (r->err) return 0;
        uint64_t d = b & 0x7Fu;
        if (shift + 7u > bits) {                 /* the last byte: the sign bit and the unused bits above it agree */
            uint64_t top = d >> (bits - shift - 1u);
            if (top != 0u && top != (0x7Fu >> (bits - shift - 1u))) { r->err = WASM_EMALFORMED; return 0; }
        }
        v |= d << shift;
        shift += 7;
    } while (b & 0x80u);
    if (shift < 64u && (b & 0x40u))
        v |= ~(uint64_t)0 << shift;
    if (bits == 32u) return (int64_t)(int32_t)(uint32_t)v;
    return (int64_t)v;
}
static uint32_t u32(struct rd *r) { return (uint32_t)uleb(r, 32); }

static int name_eq(struct rd *r, const char *want)
{
    uint32_t n = u32(r);
    if (r->err || n > (uint32_t)(r->end - r->p)) { r->err = WASM_EMALFORMED; return 0; }
    const uint8_t *s = r->p;
    r->p += n;
    if (!want) return 0;
    uint32_t i = 0;
    for (; i < n; i++)
        if (!want[i] || (uint8_t)want[i] != s[i]) return 0;
    return want[i] == 0;
}

static int valtype(uint8_t t) { return t == 0x7F || t == 0x7E ? 0 : (t == 0x7D || t == 0x7C ? WASM_EUNSUPPORTED : WASM_EMALFORMED); }

/* a constant expression (globals, segment offsets): i32.const / i64.const / global.get, then end */
static uint64_t const_expr(struct wasm_vm *vm, struct rd *r)
{
    uint8_t op = u8(r);
    uint64_t v = 0;
    if (op == 0x41) v = (uint32_t)(int32_t)sleb(r, 32);
    else if (op == 0x42) v = (uint64_t)sleb(r, 64);
    else if (op == 0x23) { uint32_t g = u32(r); if (g < vm->nglobals) v = vm->globals[g]; else r->err = WASM_EMALFORMED; }
    else r->err = op == 0x43 || op == 0x44 ? WASM_EUNSUPPORTED : WASM_EMALFORMED;
    if (u8(r) != 0x0B && !r->err) r->err = WASM_EMALFORMED;
    return v;
}

/* skip one instruction's immediates; WASM_OK or the reason it is not in the subset */
static int skip_imm(uint8_t op, struct rd *r)
{
    switch (op) {
    case 0x02: case 0x03: case 0x04: {          /* block type: empty, i32, i64 */
        uint8_t bt = u8(r);
        if (bt != 0x40 && bt != 0x7F && bt != 0x7E) return bt == 0x7D || bt == 0x7C ? WASM_EUNSUPPORTED : WASM_EMALFORMED;
        return r->err;
    }
    case 0x0C: case 0x0D: case 0x10: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:
        (void)u32(r); return r->err;
    case 0x0E: {
        uint32_t n = u32(r);
        for (uint32_t i = 0; i <= n && !r->err; i++) (void)u32(r);
        return r->err;
    }
    case 0x11: (void)u32(r); if (u8(r) != 0) return WASM_EMALFORMED; return r->err;
    case 0x3F: case 0x40: if (u8(r) != 0) return WASM_EMALFORMED; return r->err;
    case 0x41: (void)sleb(r, 32); return r->err;
    case 0x42: (void)sleb(r, 64); return r->err;
    default: break;
    }
    if (op >= 0x28 && op <= 0x3E) {             /* loads and stores: align, offset */
        if (op == 0x2A || op == 0x2B || op == 0x38 || op == 0x39) return WASM_EUNSUPPORTED;
        (void)u32(r); (void)u32(r); return r->err;
    }
    if (op <= 0x01 || op == 0x05 || op == 0x0B || op == 0x0F || op == 0x1A || op == 0x1B) return WASM_OK;
    if ((op >= 0x45 && op <= 0x5A) || (op >= 0x67 && op <= 0x8A) || op == 0xA7 || op == 0xAC || op == 0xAD ||
        (op >= 0xC0 && op <= 0xC4))
        return WASM_OK;
    return op >= 0x43 && op <= 0xBF ? WASM_EUNSUPPORTED : WASM_EMALFORMED;
}

/* the control side table for one function body: where each block / loop / if ends and where its else is */
static int scan_body(struct wasm_vm *vm, struct wasm_func *f)
{
    uint32_t open[WASM_LABELS], nopen = 0;
    struct rd r = { f->code, f->end, 0 };
    f->ctl0 = vm->nctl;
    while (r.p < r.end) {
        uint32_t at = (uint32_t)(r.p - vm->bin);
        uint8_t op = u8(&r);
        if (op == 0x02 || op == 0x03 || op == 0x04) {
            if (vm->nctl >= vm->ctl_cap || nopen >= WASM_LABELS) return WASM_ELIMIT;
            vm->ctl[vm->nctl] = (struct wasm_ctl){ at, 0, 0 };
            open[nopen++] = vm->nctl++;
        } else if (op == 0x05) {
            if (!nopen) return WASM_EMALFORMED;
            vm->ctl[open[nopen - 1]].els = at;
        } else if (op == 0x0B) {
            if (nopen) vm->ctl[open[--nopen]].end = at;
            else if (r.p != r.end) return WASM_EMALFORMED;     /* the function's own end must be last */
        }
        int e = skip_imm(op, &r);
        if (e) return e;
    }
    if (nopen || r.err) return WASM_EMALFORMED;
    f->nctl = vm->nctl - f->ctl0;
    return WASM_OK;
}

static const struct wasm_ctl *ctl_at(const struct wasm_vm *vm, const struct wasm_func *f, uint32_t at)
{
    uint32_t lo = f->ctl0, hi = f->ctl0 + f->nctl;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2u;
        if (vm->ctl[mid].at < at) lo = mid + 1u; else hi = mid;
    }
    return lo < f->ctl0 + f->nctl && vm->ctl[lo].at == at ? &vm->ctl[lo] : 0;
}

static int sig_match(const struct wasm_type *t, const char *sig)
{
    unsigned i = 0;
    for (; sig[i] && sig[i] != ':'; i++)
        if (i >= t->np || t->p[i] != (sig[i] == 'I' ? 0x7E : 0x7F)) return 0;
    if (i != t->np || sig[i] != ':') return 0;
    const char *res = sig + i + 1;
    if (!*res) return t->nr == 0;
    return t->nr == 1 && !res[1] && t->rt == (res[0] == 'I' ? 0x7E : 0x7F);
}

static int run(struct wasm_vm *vm, uint32_t fidx, const uint64_t *args, unsigned nargs, uint64_t *ret);

/* n bytes at ea in one lent piece, or NULL */
static uint8_t *lent(const struct wasm_vm *vm, uint64_t ea, uint32_t n)
{
    for (const struct wasm_loan *l = vm->loan; l < vm->loan + WASM_LOANS; l++)
        if (l->n && ea >= l->at && ea + n <= (uint64_t)l->at + l->n) return l->p + (ea - l->at);
    return 0;
}

int wasm_load(struct wasm_vm *vm, const uint8_t *bin, uint32_t len, const struct wasm_host *hosts, unsigned nhosts,
              uint8_t *mem, uint32_t mem_bytes, uint32_t least, void *work, uint32_t work_bytes)
{
    uint8_t *const w = work;
    const uint32_t keep = WASM_STACK_MIN * 8u;
    if (((uintptr_t)w & 7u) || work_bytes < keep) return WASM_ELIMIT;
    uint32_t func_cap = (work_bytes - keep) / (uint32_t)sizeof(struct wasm_func);
    if (func_cap > WASM_MAX_FUNCS) func_cap = WASM_MAX_FUNCS;
    vm->bin = bin;
    vm->len = len;
    vm->ntypes = vm->nfuncs = vm->nimports = vm->nglobals = vm->ntable = vm->nctl = 0;
    vm->funcs = (struct wasm_func *)work;
    vm->ctl = 0;
    vm->ctl_cap = 0;
    vm->stack = 0;
    vm->nstack = 0;
    vm->mem = mem;
    vm->mem_size = vm->mem_max = vm->pages = 0;
    for (uint32_t i = 0; i < WASM_LOANS; i++) vm->loan[i].n = 0;
    vm->steps = vm->steps_hi = 0;
    vm->exit_code = 0;
    vm->fuel = 0;
    for (uint32_t i = 0; i < WASM_MAX_TABLE; i++) vm->table[i] = -1;
    for (uint32_t i = 0; i < mem_bytes; i++) mem[i] = 0;
    if (len < 8 || bin[0] != 0 || bin[1] != 'a' || bin[2] != 's' || bin[3] != 'm' || bin[4] != 1 || bin[5] || bin[6] || bin[7])
        return WASM_EMAGIC;
    struct rd r = { bin + 8, bin + len, 0 };
    uint32_t ndefined = 0;
    int have_code = 0;
    uint8_t last = 0;
    const uint8_t *data_sec = 0, *data_end = 0, *elem_sec = 0, *elem_end = 0;
    int64_t start = -1;
    while (r.p < r.end && !r.err) {
        uint8_t id = u8(&r);
        uint32_t size = u32(&r);
        if (r.err || size > (uint32_t)(r.end - r.p)) return WASM_EMALFORMED;
        struct rd s = { r.p, r.p + size, 0 };
        r.p += size;
        /* each section once, in the order of their numbers (Core Specification 1.0, § 5.5.2); custom ones anywhere. What a
           later section relies on can't change behind it (M-112) */
        if (id && id <= last) return WASM_EMALFORMED;
        if (id) last = id;
        switch (id) {
        case 0: break;                                          /* custom: skipped */
        case 1: {                                               /* types */
            uint32_t n = u32(&s);
            if (n > WASM_MAX_TYPES) return WASM_ELIMIT;
            for (uint32_t i = 0; i < n && !s.err; i++) {
                struct wasm_type *t = &vm->types[i];
                if (u8(&s) != 0x60) return WASM_EMALFORMED;
                uint32_t np = u32(&s);
                if (np > WASM_MAX_PARAMS) return WASM_ELIMIT;
                t->np = (uint8_t)np;
                for (uint32_t k = 0; k < np; k++) { t->p[k] = u8(&s); int e = valtype(t->p[k]); if (e && !s.err) return e; }
                uint32_t nr = u32(&s);
                if (nr > 1) return WASM_EUNSUPPORTED;
                t->nr = (uint8_t)nr;
                t->rt = nr ? u8(&s) : 0;
                if (nr) { int e = valtype(t->rt); if (e && !s.err) return e; }
            }
            vm->ntypes = n;
            break;
        }
        case 2: {                                               /* imports: host functions of module "munix" */
            uint32_t n = u32(&s);
            for (uint32_t i = 0; i < n && !s.err; i++) {
                int mod_ok = name_eq(&s, "munix");
                const uint8_t *nm = s.p;
                struct rd nr = s;
                (void)name_eq(&s, 0);
                uint8_t kind = u8(&s);
                if (kind != 0) return WASM_EUNSUPPORTED;        /* tables, memories, globals: not imported */
                uint32_t ti = u32(&s);
                if (s.err) return WASM_EMALFORMED;
                if (ti >= vm->ntypes || vm->nfuncs >= func_cap || vm->nimports >= WASM_MAX_IMPORTS) return WASM_ELIMIT;
                const struct wasm_host *h = 0;
                for (unsigned k = 0; mod_ok && k < nhosts && !h; k++) {
                    struct rd t = nr;
                    if (name_eq(&t, hosts[k].name)) h = &hosts[k];
                }
                (void)nm;
                if (!h || !sig_match(&vm->types[ti], h->sig)) return WASM_EIMPORT;
                vm->host[vm->nimports] = h;
                vm->funcs[vm->nfuncs++] = (struct wasm_func){ (uint16_t)ti, (uint16_t)(vm->nimports + 1u), 0, 0, 0, 0, 0 };
                vm->nimports++;
            }
            break;
        }
        case 3: {                                               /* functions: their types */
            uint32_t n = u32(&s);
            if (n > func_cap - vm->nfuncs) return WASM_ELIMIT;
            for (uint32_t i = 0; i < n && !s.err; i++) {
                uint32_t ti = u32(&s);
                if (ti >= vm->ntypes) return WASM_EMALFORMED;
                vm->funcs[vm->nfuncs + i] = (struct wasm_func){ (uint16_t)ti, 0, 0, 0, 0, 0, 0 };
            }
            ndefined = n;
            break;
        }
        case 4: {                                               /* table */
            uint32_t n = u32(&s);
            if (n > 1) return WASM_EUNSUPPORTED;
            if (n) {
                if (u8(&s) != 0x70) return WASM_EMALFORMED;
                uint8_t fl = u8(&s);
                uint32_t mn = u32(&s);
                if (fl & 1) (void)u32(&s);
                if (mn > WASM_MAX_TABLE) return WASM_ELIMIT;
                vm->ntable = mn;
            }
            break;
        }
        case 5: {                                               /* memory */
            uint32_t n = u32(&s);
            if (n > 1) return WASM_EUNSUPPORTED;
            if (n) {
                uint8_t fl = u8(&s);
                uint64_t mn = u32(&s), mx = (fl & 1) ? u32(&s) : 65536u;
                if (mn * WASM_PAGE > mem_bytes && (mn > 65536u || mem_bytes < least)) return WASM_ELIMIT;
                vm->pages = (uint32_t)mn;
                vm->mem_size = mn * WASM_PAGE < mem_bytes ? (uint32_t)(mn * WASM_PAGE) : mem_bytes;
                uint64_t cap = mx * WASM_PAGE < mem_bytes ? mx * WASM_PAGE : (mem_bytes / WASM_PAGE) * WASM_PAGE;
                vm->mem_max = (uint32_t)cap;
            }
            break;
        }
        case 6: {                                               /* globals */
            uint32_t n = u32(&s);
            if (n > WASM_MAX_GLOBALS) return WASM_ELIMIT;
            for (uint32_t i = 0; i < n && !s.err; i++) {
                uint8_t t = u8(&s);
                int e = valtype(t);
                if (e && !s.err) return e;
                vm->gtype[i] = t;
                vm->gmut[i] = u8(&s);
                vm->globals[i] = const_expr(vm, &s);
                vm->nglobals = i + 1u;
            }
            break;
        }
        case 7: break;                                          /* exports: looked up by name when needed */
        case 8: start = u32(&s); break;
        case 9: elem_sec = s.p; elem_end = s.end; break;        /* after the code: needs the function count only */
        case 10: {                                              /* code */
            uint32_t n = u32(&s);
            if (n != ndefined) return WASM_EMALFORMED;
            /* every function is counted by now (the order of the sections): the blocks go behind them */
            uint32_t at = (vm->nfuncs + n) * (uint32_t)sizeof(struct wasm_func);
            vm->ctl = (struct wasm_ctl *)(w + at);
            vm->ctl_cap = (work_bytes - keep - at) / (uint32_t)sizeof(struct wasm_ctl);
            for (uint32_t i = 0; i < n && !s.err; i++) {
                uint32_t sz = u32(&s);
                if (s.err || sz > (uint32_t)(s.end - s.p)) return WASM_EMALFORMED;
                struct rd b = { s.p, s.p + sz, 0 };
                s.p += sz;
                struct wasm_func *f = &vm->funcs[vm->nfuncs + i];
                uint32_t nloc = vm->types[f->type].np;
                uint32_t ngroups = u32(&b);
                for (uint32_t g = 0; g < ngroups && !b.err; g++) {
                    uint32_t c = u32(&b);
                    uint8_t t = u8(&b);
                    int e = valtype(t);
                    if (e && !b.err) return e;
                    if (c > WASM_MAX_LOCALS || nloc + c > WASM_MAX_LOCALS) return WASM_ELIMIT;
                    nloc += c;
                }
                if (b.err) return WASM_EMALFORMED;
                f->nlocals = (uint16_t)nloc;
                f->code = b.p;
                f->end = b.end;
                int e = scan_body(vm, f);
                if (e) return e;
            }
            vm->nfuncs += n;
            have_code = 1;
            break;
        }
        case 11: data_sec = s.p; data_end = s.end; break;
        default: return WASM_EMALFORMED;
        }
        if (s.err) return s.err;
    }
    if (r.err) return WASM_EMALFORMED;
    if (ndefined && !have_code) return WASM_EMALFORMED;
    uint32_t used = (vm->nfuncs * (uint32_t)sizeof(struct wasm_func) + vm->nctl * (uint32_t)sizeof(struct wasm_ctl) + 7u) & ~7u;
    uint32_t room = used <= work_bytes ? (work_bytes - used) / 8u : 0;
    if (room < WASM_STACK_MIN - 1u) return WASM_ELIMIT;         /* (- 1: what the alignment may take) */
    vm->stack = (uint64_t *)(void *)(w + used);
    vm->nstack = room < WASM_STACK ? room : WASM_STACK;
    if (elem_sec) {                                             /* element segments: table entries */
        struct rd s = { elem_sec, elem_end, 0 };
        uint32_t n = u32(&s);
        for (uint32_t i = 0; i < n && !s.err; i++) {
            if (u32(&s) != 0) return WASM_EUNSUPPORTED;
            uint32_t off = (uint32_t)const_expr(vm, &s);
            uint32_t k = u32(&s);
            for (uint32_t j = 0; j < k && !s.err; j++) {
                uint32_t fi = u32(&s);
                if ((uint64_t)off + j >= vm->ntable || fi >= vm->nfuncs) return WASM_EMALFORMED;
                vm->table[off + j] = (int32_t)fi;
            }
        }
        if (s.err) return WASM_EMALFORMED;
    }
    if (data_sec) {                                             /* data segments: the memory's initial bytes */
        struct rd s = { data_sec, data_end, 0 };
        uint32_t n = u32(&s);
        for (uint32_t i = 0; i < n && !s.err; i++) {
            if (u32(&s) != 0) return WASM_EUNSUPPORTED;
            uint32_t off = (uint32_t)const_expr(vm, &s);
            uint32_t k = u32(&s);
            if (s.err || k > (uint32_t)(s.end - s.p) || (uint64_t)off + k > vm->mem_size) return WASM_EMALFORMED;
            for (uint32_t j = 0; j < k; j++) mem[off + j] = s.p[j];
            s.p += k;
        }
        if (s.err) return WASM_EMALFORMED;
    }
    if (start >= 0) {
        if ((uint64_t)start >= vm->nfuncs) return WASM_EMALFORMED;
        uint64_t dummy;
        int e = run(vm, (uint32_t)start, 0, 0, &dummy);
        if (e) return e;
    }
    return WASM_OK;
}

/* the export section: kind 0 (function) or 3 (global) named `name`, its index or -1 */
static int64_t find_export(const struct wasm_vm *vm, const char *name, uint8_t want)
{
    struct rd r = { vm->bin + 8, vm->bin + vm->len, 0 };
    while (r.p < r.end && !r.err) {
        uint8_t id = u8(&r);
        uint32_t size = u32(&r);
        if (r.err || size > (uint32_t)(r.end - r.p)) return -1;
        struct rd s = { r.p, r.p + size, 0 };
        r.p += size;
        if (id != 7) continue;
        uint32_t n = u32(&s);
        for (uint32_t i = 0; i < n && !s.err; i++) {
            int hit = name_eq(&s, name);
            uint8_t kind = u8(&s);
            uint32_t idx = u32(&s);
            if (hit && kind == want && !s.err) return idx;
        }
    }
    return -1;
}

int64_t wasm_global(const struct wasm_vm *vm, const char *name)
{
    int64_t g = find_export(vm, name, 3);
    return g >= 0 && (uint64_t)g < vm->nglobals ? (int64_t)(uint32_t)vm->globals[g] : -1;
}

void *wasm_mem(struct wasm_vm *vm, uint32_t off, uint32_t n)
{
    return (uint64_t)off + n <= vm->mem_size ? vm->mem + off : lent(vm, off, n);
}

int wasm_call(struct wasm_vm *vm, const char *name, const uint64_t *args, unsigned nargs, uint64_t *ret)
{
    int64_t f = find_export(vm, name, 0);
    if (f < 0 || (uint64_t)f >= vm->nfuncs) return WASM_ENOEXPORT;
    return run(vm, (uint32_t)f, args, nargs, ret);
}

const char *wasm_error(int e)
{
    switch (e) {
    case WASM_OK: return "OK";
    case WASM_EMAGIC: return "NOT WEBASSEMBLY 1.0";
    case WASM_EMALFORMED: return "MALFORMED";
    case WASM_EUNSUPPORTED: return "UNSUPPORTED (FLOATS?)";
    case WASM_ELIMIT: return "TOO BIG";
    case WASM_EIMPORT: return "UNKNOWN IMPORT";
    case WASM_ENOEXPORT: return "NO SUCH EXPORT";
    case WASM_TRAP_UNREACHABLE: return "TRAP: UNREACHABLE";
    case WASM_TRAP_MEMORY: return "TRAP: OUT OF BOUNDS";
    case WASM_TRAP_DIV: return "TRAP: DIVIDE BY ZERO";
    case WASM_TRAP_OVERFLOW: return "TRAP: INTEGER OVERFLOW";
    case WASM_TRAP_STACK: return "TRAP: STACK EXHAUSTED";
    case WASM_TRAP_TABLE: return "TRAP: BAD TABLE ENTRY";
    case WASM_TRAP_SIGNATURE: return "TRAP: SIGNATURE MISMATCH";
    case WASM_TRAP_BAD_CODE: return "TRAP: BAD CODE";
    case WASM_TRAP_HOST: return "TRAP: HOST REFUSED";
    case WASM_EXIT: return "EXIT";
    case WASM_TRAP_FUEL: return "TRAP: OUT OF FUEL";
    default: return "?";
    }
}

/* ---- execution ---------------------------------------------------------------------------------------------- */
struct label { const uint8_t *cont; uint32_t sp; uint8_t arity, loop; };
struct frame { uint32_t func; const uint8_t *ret; uint32_t locals, labels; };

static int types_equal(const struct wasm_type *a, const struct wasm_type *b)
{
    if (a->np != b->np || a->nr != b->nr || (a->nr && a->rt != b->rt)) return 0;
    for (unsigned i = 0; i < a->np; i++) if (a->p[i] != b->p[i]) return 0;
    return 1;
}

static uint32_t clz32(uint32_t x) { uint32_t n = 0; if (!x) return 32; while (!(x & 0x80000000u)) { x <<= 1; n++; } return n; }
static uint32_t ctz32(uint32_t x) { uint32_t n = 0; if (!x) return 32; while (!(x & 1u)) { x >>= 1; n++; } return n; }
static uint32_t pop32(uint32_t x) { uint32_t n = 0; while (x) { n += x & 1u; x >>= 1; } return n; }
/* 64-bit counts from the 32-bit ones: an app links no libgcc (the compiler would call __ctzdi2 and the like) */
static uint64_t clz64(uint64_t x) { return (uint32_t)(x >> 32) ? clz32((uint32_t)(x >> 32)) : 32u + clz32((uint32_t)x); }
static uint64_t ctz64(uint64_t x) { return (uint32_t)x ? ctz32((uint32_t)x) : 32u + ctz32((uint32_t)(x >> 32)); }
static uint64_t pop64(uint64_t x) { return pop32((uint32_t)x) + pop32((uint32_t)(x >> 32)); }
/* 64-bit division without libgcc: 32-bit when both fit, else shift and subtract (d != 0) */
static uint64_t udivmod64(uint64_t n, uint64_t d, uint64_t *rem)
{
    if (!(n >> 32) && !(d >> 32)) {
        uint32_t q = (uint32_t)n / (uint32_t)d;
        *rem = (uint32_t)n - q * (uint32_t)d;
        return q;
    }
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        uint64_t top = r >> 63;
        r = r << 1 | ((n >> i) & 1u);
        if (top || r >= d) { r -= d; q |= 1ull << i; }
    }
    *rem = r;
    return q;
}
static uint64_t sdiv64(uint64_t a, uint64_t b, int want_rem)
{
    int na = (int64_t)a < 0, nb = (int64_t)b < 0;
    uint64_t r, q = udivmod64(na ? 0u - a : a, nb ? 0u - b : b, &r);
    if (want_rem) return na ? 0u - r : r;
    return na != nb ? 0u - q : q;
}
static uint32_t rotl32(uint32_t x, uint32_t k) { k &= 31u; return k ? x << k | x >> (32u - k) : x; }
static uint32_t rotr32(uint32_t x, uint32_t k) { k &= 31u; return k ? x >> k | x << (32u - k) : x; }
static uint64_t rotl64(uint64_t x, uint64_t k) { k &= 63u; return k ? x << k | x >> (64u - k) : x; }
static uint64_t rotr64(uint64_t x, uint64_t k) { k &= 63u; return k ? x >> k | x << (64u - k) : x; }

static int run(struct wasm_vm *vm, uint32_t fidx, const uint64_t *args, unsigned nargs, uint64_t *ret)
{
    static struct label labels[WASM_LABELS];
    static struct frame frames[WASM_FRAMES];
    uint64_t *const st = vm->stack;
    const uint32_t nst = vm->nstack;
    uint32_t sp = 0, nl = 0, nf = 0;

#define TRAP(e) do { err = (e); goto out; } while (0)
#define NEED(n) do { if (sp < (uint32_t)(n)) TRAP(WASM_TRAP_BAD_CODE); } while (0)
#define ROOM(n) do { if (sp + (uint32_t)(n) > nst) TRAP(WASM_TRAP_STACK); } while (0)
#define PUSH(v) do { ROOM(1); st[sp++] = (uint64_t)(v); } while (0)
#define POP() (st[--sp])
#define IMM32() ({ uint32_t v_ = u32(&r); if (r.err) TRAP(WASM_TRAP_BAD_CODE); v_; })

    int err = WASM_OK;
    struct rd r = { 0, 0, 0 };
    struct wasm_func *f;
    const struct wasm_type *ft;

    /* a call: arguments already on the stack (n = the type's params); locals zeroed after them */
#define ENTER(fi, retpc) do { \
        f = &vm->funcs[(fi)]; ft = &vm->types[f->type]; \
        if (nf >= WASM_FRAMES || nl >= WASM_LABELS) TRAP(WASM_TRAP_STACK); \
        NEED(ft->np); ROOM(f->nlocals - ft->np); \
        frames[nf++] = (struct frame){ (fi), (retpc), sp - ft->np, nl }; \
        for (uint32_t k_ = ft->np; k_ < f->nlocals; k_++) st[sp++] = 0; \
        labels[nl++] = (struct label){ 0, sp, ft->nr, 0 }; \
        r = (struct rd){ f->code, f->end, 0 }; \
    } while (0)

    if (fidx >= vm->nfuncs) return WASM_TRAP_BAD_CODE;
    f = &vm->funcs[fidx];
    ft = &vm->types[f->type];
    if (nargs != ft->np || nargs > nst) return WASM_TRAP_BAD_CODE;
    for (unsigned i = 0; i < nargs; i++) st[sp++] = args[i];
    if (f->import) {
        uint64_t v = 0;
        int e = vm->host[f->import - 1u]->fn(vm, st, &v);
        if (!e && ret && ft->nr) *ret = v;
        return e;
    }
    ENTER(fidx, 0);

    for (;;) {
        if (++vm->steps >= (1u << 20)) { vm->steps = 0; vm->steps_hi++; }
        if (vm->fuel && !--vm->fuel) TRAP(WASM_TRAP_FUEL);
        if (r.p >= r.end) TRAP(WASM_TRAP_BAD_CODE);
        const uint8_t *at = r.p;
        uint8_t op = *r.p++;
        switch (op) {
        case 0x00: TRAP(WASM_TRAP_UNREACHABLE);
        case 0x01: break;
        case 0x02: case 0x03: case 0x04: {
            uint8_t bt = u8(&r);
            const struct wasm_ctl *c = ctl_at(vm, f, (uint32_t)(at - vm->bin));
            if (!c || r.err) TRAP(WASM_TRAP_BAD_CODE);
            uint8_t arity = bt == 0x40 ? 0 : 1;
            if (op == 0x04) {
                NEED(1);
                uint32_t cond = (uint32_t)POP();
                if (!cond) {
                    if (!c->els) { r.p = vm->bin + c->end + 1; break; }
                    r.p = vm->bin + c->els + 1;
                }
            }
            if (nl >= WASM_LABELS) TRAP(WASM_TRAP_STACK);
            labels[nl++] = op == 0x03 ? (struct label){ r.p, sp, 0, 1 }
                                      : (struct label){ vm->bin + c->end + 1, sp, arity, 0 };
            break;
        }
        case 0x05:                              /* else, reached from the then-part: leave the if */
        case 0x0B: {                            /* end */
            struct frame *fr = &frames[nf - 1];
            if (nl <= fr->labels) TRAP(WASM_TRAP_BAD_CODE);
            struct label lb = labels[--nl];
            NEED(lb.arity);
            if (lb.arity) { uint64_t v = st[sp - 1]; sp = lb.sp; PUSH(v); } else sp = lb.sp;
            if (op == 0x05) {
                if (lb.loop || !lb.cont) TRAP(WASM_TRAP_BAD_CODE);
                r.p = lb.cont;
            } else if (nl == fr->labels) {
                goto do_return;                 /* the function's own end */
            }
            break;
        }
        case 0x0C: case 0x0D: case 0x0E: {
            uint32_t depth;
            if (op == 0x0E) {
                uint32_t n = IMM32();
                NEED(1);
                uint32_t i = (uint32_t)POP();
                depth = 0;
                for (uint32_t k = 0; k <= n; k++) {
                    uint32_t d = IMM32();
                    if (k == i || k == n) { depth = d; if (k == i) break; }
                }
            } else {
                depth = IMM32();
                if (op == 0x0D) {
                    NEED(1);
                    if (!(uint32_t)POP()) break;
                }
            }
            struct frame *fr = &frames[nf - 1];
            if (depth >= nl - fr->labels) TRAP(WASM_TRAP_BAD_CODE);
            if (depth == nl - fr->labels - 1u) goto do_return;
            struct label lb = labels[nl - 1u - depth];
            NEED(lb.arity);
            if (lb.arity) { uint64_t v = st[sp - 1]; sp = lb.sp; PUSH(v); } else sp = lb.sp;
            nl -= depth + (lb.loop ? 0u : 1u);
            r.p = lb.cont;
            break;
        }
        case 0x0F:
        do_return: {
            struct frame fr = frames[--nf];
            const struct wasm_type *t = &vm->types[vm->funcs[fr.func].type];
            NEED(t->nr);
            uint64_t v = t->nr ? st[sp - 1] : 0;
            sp = fr.locals;
            nl = fr.labels;
            if (!nf) { if (ret && t->nr) *ret = v; err = WASM_OK; goto out; }
            if (t->nr) PUSH(v);                 /* (its caller may have left no room: M-112) */
            f = &vm->funcs[frames[nf - 1].func];
            ft = &vm->types[f->type];
            r = (struct rd){ fr.ret, f->end, 0 };
            break;
        }
        case 0x10: case 0x11: {
            uint32_t fi;
            if (op == 0x10) {
                fi = IMM32();
                if (fi >= vm->nfuncs) TRAP(WASM_TRAP_BAD_CODE);
            } else {
                uint32_t ti = IMM32();
                if (u8(&r) != 0 || ti >= vm->ntypes) TRAP(WASM_TRAP_BAD_CODE);
                NEED(1);
                uint32_t i = (uint32_t)POP();
                if (i >= vm->ntable || vm->table[i] < 0) TRAP(WASM_TRAP_TABLE);
                fi = (uint32_t)vm->table[i];
                if (!types_equal(&vm->types[vm->funcs[fi].type], &vm->types[ti])) TRAP(WASM_TRAP_SIGNATURE);
            }
            struct wasm_func *g = &vm->funcs[fi];
            const struct wasm_type *gt = &vm->types[g->type];
            if (g->import) {
                NEED(gt->np);
                sp -= gt->np;
                uint64_t v = 0;
                int e = vm->host[g->import - 1u]->fn(vm, &st[sp], &v);
                if (e) TRAP(e);
                if (gt->nr) PUSH(gt->rt == 0x7F ? (uint32_t)v : v);
                break;
            }
            ENTER(fi, r.p);
            break;
        }
        case 0x1A: NEED(1); sp--; break;
        case 0x1B: { NEED(3); uint32_t c = (uint32_t)POP(); uint64_t b = POP(); uint64_t a = POP(); PUSH(c ? a : b); break; }
        case 0x20: case 0x21: case 0x22: {
            uint32_t i = IMM32();
            struct frame *fr = &frames[nf - 1];
            if (i >= f->nlocals) TRAP(WASM_TRAP_BAD_CODE);
            uint64_t *loc = &st[fr->locals + i];
            if (op == 0x20) PUSH(*loc);
            else { NEED(1); *loc = op == 0x21 ? POP() : st[sp - 1]; }
            break;
        }
        case 0x23: case 0x24: {
            uint32_t i = IMM32();
            if (i >= vm->nglobals) TRAP(WASM_TRAP_BAD_CODE);
            if (op == 0x23) PUSH(vm->globals[i]);
            else { NEED(1); if (!vm->gmut[i]) TRAP(WASM_TRAP_BAD_CODE); vm->globals[i] = POP(); }
            break;
        }
        case 0x3F: if (u8(&r) != 0) TRAP(WASM_TRAP_BAD_CODE); PUSH(vm->pages); break;
        case 0x40: {
            if (u8(&r) != 0) TRAP(WASM_TRAP_BAD_CODE);
            NEED(1);
            uint64_t d = (uint32_t)POP(), old = vm->pages;
            if (d && (old + d) * WASM_PAGE > vm->mem_max) { PUSH(0xFFFFFFFFu); break; }
            vm->pages += (uint32_t)d;
            if (d) vm->mem_size = vm->pages * WASM_PAGE;        /* zeroed at load */
            PUSH(old);
            break;
        }
        case 0x41: { int64_t v = sleb(&r, 32); if (r.err) TRAP(WASM_TRAP_BAD_CODE); PUSH((uint32_t)(int32_t)v); break; }
        case 0x42: { int64_t v = sleb(&r, 64); if (r.err) TRAP(WASM_TRAP_BAD_CODE); PUSH((uint64_t)v); break; }
        default:
            if (op >= 0x28 && op <= 0x3E) {     /* memory access */
                (void)IMM32();                  /* alignment: a hint only */
                uint32_t off = IMM32();
                static const uint8_t size[23] = { 4, 8, 0, 0, 1, 1, 2, 2, 1, 1, 2, 2, 4, 4, 4, 8, 0, 0, 1, 2, 1, 2, 4 };
                uint8_t n = size[op - 0x28];
                if (!n) TRAP(WASM_TRAP_BAD_CODE);
                uint64_t val = 0;
                if (op >= 0x36) { NEED(2); val = POP(); }
                else NEED(1);
                uint64_t ea = (uint64_t)(uint32_t)POP() + off;
                uint8_t *p = ea + n <= vm->mem_size ? vm->mem + ea : lent(vm, ea, n);
                if (!p) TRAP(WASM_TRAP_MEMORY);
                if (op >= 0x36) {
                    for (unsigned k = 0; k < n; k++) p[k] = (uint8_t)(val >> (8u * k));
                    break;
                }
                uint64_t v = 0;
                for (unsigned k = 0; k < n; k++) v |= (uint64_t)p[k] << (8u * k);
                switch (op) {
                case 0x2C: v = (uint32_t)(int32_t)(int8_t)v; break;
                case 0x2E: v = (uint32_t)(int32_t)(int16_t)v; break;
                case 0x30: v = (uint64_t)(int64_t)(int8_t)v; break;
                case 0x32: v = (uint64_t)(int64_t)(int16_t)v; break;
                case 0x34: v = (uint64_t)(int64_t)(int32_t)v; break;
                default: break;
                }
                PUSH(v);
                break;
            }
            if (op >= 0x45 && op <= 0x4F) {     /* i32 tests and comparisons */
                if (op == 0x45) { NEED(1); st[sp - 1] = (uint32_t)st[sp - 1] == 0; break; }
                NEED(2);
                uint32_t b = (uint32_t)POP(), a = (uint32_t)POP();
                int32_t sa = (int32_t)a, sb = (int32_t)b;
                uint32_t c = op == 0x46 ? a == b : op == 0x47 ? a != b : op == 0x48 ? sa < sb : op == 0x49 ? a < b :
                             op == 0x4A ? sa > sb : op == 0x4B ? a > b : op == 0x4C ? sa <= sb : op == 0x4D ? a <= b :
                             op == 0x4E ? sa >= sb : a >= b;
                PUSH(c);
                break;
            }
            if (op >= 0x50 && op <= 0x5A) {     /* i64 tests and comparisons */
                if (op == 0x50) { NEED(1); st[sp - 1] = st[sp - 1] == 0; break; }
                NEED(2);
                uint64_t b = POP(), a = POP();
                int64_t sa = (int64_t)a, sb = (int64_t)b;
                uint32_t c = op == 0x51 ? a == b : op == 0x52 ? a != b : op == 0x53 ? sa < sb : op == 0x54 ? a < b :
                             op == 0x55 ? sa > sb : op == 0x56 ? a > b : op == 0x57 ? sa <= sb : op == 0x58 ? a <= b :
                             op == 0x59 ? sa >= sb : a >= b;
                PUSH(c);
                break;
            }
            if (op >= 0x67 && op <= 0x69) {     /* i32 clz ctz popcnt */
                NEED(1);
                uint32_t a = (uint32_t)st[sp - 1];
                st[sp - 1] = op == 0x67 ? clz32(a) : op == 0x68 ? ctz32(a) : pop32(a);
                break;
            }
            if (op >= 0x6A && op <= 0x78) {     /* i32 binary */
                NEED(2);
                uint32_t b = (uint32_t)POP(), a = (uint32_t)POP(), v = 0;
                switch (op) {
                case 0x6A: v = a + b; break;
                case 0x6B: v = a - b; break;
                case 0x6C: v = a * b; break;
                case 0x6D: if (!b) TRAP(WASM_TRAP_DIV); if (a == 0x80000000u && b == 0xFFFFFFFFu) TRAP(WASM_TRAP_OVERFLOW);
                           v = (uint32_t)((int32_t)a / (int32_t)b); break;
                case 0x6E: if (!b) TRAP(WASM_TRAP_DIV); v = a / b; break;
                case 0x6F: if (!b) TRAP(WASM_TRAP_DIV); v = (a == 0x80000000u && b == 0xFFFFFFFFu) ? 0 : (uint32_t)((int32_t)a % (int32_t)b); break;
                case 0x70: if (!b) TRAP(WASM_TRAP_DIV); v = a % b; break;
                case 0x71: v = a & b; break;
                case 0x72: v = a | b; break;
                case 0x73: v = a ^ b; break;
                case 0x74: v = a << (b & 31u); break;
                case 0x75: v = (uint32_t)((int32_t)a >> (b & 31u)); break;
                case 0x76: v = a >> (b & 31u); break;
                case 0x77: v = rotl32(a, b); break;
                default: v = rotr32(a, b); break;
                }
                PUSH(v);
                break;
            }
            if (op >= 0x79 && op <= 0x7B) {     /* i64 clz ctz popcnt */
                NEED(1);
                uint64_t a = st[sp - 1];
                st[sp - 1] = op == 0x79 ? clz64(a) : op == 0x7A ? ctz64(a) : pop64(a);
                break;
            }
            if (op >= 0x7C && op <= 0x8A) {     /* i64 binary */
                NEED(2);
                uint64_t b = POP(), a = POP(), v = 0;
                const uint64_t MIN = 0x8000000000000000ull;
                switch (op) {
                case 0x7C: v = a + b; break;
                case 0x7D: v = a - b; break;
                case 0x7E: v = a * b; break;
                case 0x7F: if (!b) TRAP(WASM_TRAP_DIV); if (a == MIN && b == ~0ull) TRAP(WASM_TRAP_OVERFLOW);
                           v = sdiv64(a, b, 0); break;
                case 0x80: { uint64_t rr; if (!b) TRAP(WASM_TRAP_DIV); v = udivmod64(a, b, &rr); break; }
                case 0x81: if (!b) TRAP(WASM_TRAP_DIV); v = (a == MIN && b == ~0ull) ? 0 : sdiv64(a, b, 1); break;
                case 0x82: if (!b) TRAP(WASM_TRAP_DIV); (void)udivmod64(a, b, &v); break;
                case 0x83: v = a & b; break;
                case 0x84: v = a | b; break;
                case 0x85: v = a ^ b; break;
                case 0x86: v = a << (b & 63u); break;
                case 0x87: v = (uint64_t)((int64_t)a >> (b & 63u)); break;
                case 0x88: v = a >> (b & 63u); break;
                case 0x89: v = rotl64(a, b); break;
                default: v = rotr64(a, b); break;
                }
                PUSH(v);
                break;
            }
            NEED(1);
            switch (op) {                       /* conversions and sign extension */
            case 0xA7: st[sp - 1] = (uint32_t)st[sp - 1]; break;
            case 0xAC: st[sp - 1] = (uint64_t)(int64_t)(int32_t)(uint32_t)st[sp - 1]; break;
            case 0xAD: st[sp - 1] = (uint32_t)st[sp - 1]; break;
            case 0xC0: st[sp - 1] = (uint32_t)(int32_t)(int8_t)st[sp - 1]; break;
            case 0xC1: st[sp - 1] = (uint32_t)(int32_t)(int16_t)st[sp - 1]; break;
            case 0xC2: st[sp - 1] = (uint64_t)(int64_t)(int8_t)st[sp - 1]; break;
            case 0xC3: st[sp - 1] = (uint64_t)(int64_t)(int16_t)st[sp - 1]; break;
            case 0xC4: st[sp - 1] = (uint64_t)(int64_t)(int32_t)st[sp - 1]; break;
            default: TRAP(WASM_TRAP_BAD_CODE);
            }
            break;
        }
        if (r.err) TRAP(WASM_TRAP_BAD_CODE);
    }
out:
    return err;
#undef TRAP
#undef NEED
#undef ROOM
#undef PUSH
#undef POP
#undef IMM32
#undef ENTER
}
