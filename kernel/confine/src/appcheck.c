/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* See munix/appcheck.h. Encodings: ARMv7-M Architecture Reference Manual, DDI 0403E, chapters A5 and A7. */
#include "munix/appcheck.h"

/* where a 32-bit instruction names registers: N = bits 16-19, T = 12-15, D = 8-11, M = 0-3 */
#define N 8u
#define T 4u
#define D 2u
#define M 1u
#define RW(w, r) (uint8_t)((w) << 4 | (r))        /* written, read */

enum { ANY, IMM, SAT, BITS, INS, REV2, TWO, MEM1, MEM2, MEM4, DUAL, LIST, COND, JUMP, CALL,       /* 32 bits */
       MOVS0, HI_ADD, HI_CMP, HI_MOV, CB, ITB, COND16, JUMP16, EXIT, TRAP };                      /* 16 bits */
struct wide { uint32_t mask, value; uint8_t regs, kind; };
struct narrow { uint16_t mask, value; uint8_t kind; };

/* an instruction is allowed when one line fits it whole: its bits, its registers and what its kind asks for */
static const struct wide wide[] = {
    /* data, modified immediate: 11110 i 0 op S n | 0 imm3 d imm8 */
#define DPI(op) { 0xFBE08000u, 0xF0000000u | (op) << 21, RW(D, N), IMM }
#define CPI(op) { 0xFBF08F00u, 0xF0100F00u | (op) << 21, RW(0, N), IMM }
    DPI(0u), DPI(1u), DPI(2u), DPI(3u), DPI(4u), DPI(8u), DPI(10u), DPI(11u), DPI(13u), DPI(14u),   /* AND BIC ORR ORN EOR ADD ADC SBC SUB RSB */
    CPI(0u), CPI(4u), CPI(8u), CPI(13u),                                                            /* TST TEQ CMN CMP */
    { 0xFBEF8000u, 0xF04F0000u, RW(D, 0), IMM }, { 0xFBEF8000u, 0xF06F0000u, RW(D, 0), IMM },       /* MOV MVN */
    /* data, plain immediate */
    { 0xFBF08000u, 0xF2000000u, RW(D, N), ANY }, { 0xFBF08000u, 0xF2A00000u, RW(D, N), ANY },       /* ADDW SUBW */
    { 0xFBF08000u, 0xF2400000u, RW(D, 0), ANY }, { 0xFBF08000u, 0xF2C00000u, RW(D, 0), ANY },       /* MOVW MOVT */
    { 0xFFD08020u, 0xF3000000u, RW(D, N), SAT }, { 0xFFD08020u, 0xF3800000u, RW(D, N), SAT },       /* SSAT USAT */
    { 0xFFF08020u, 0xF3400000u, RW(D, N), BITS }, { 0xFFF08020u, 0xF3C00000u, RW(D, N), BITS },     /* SBFX UBFX */
    { 0xFFF08020u, 0xF3600000u, RW(0, N), INS }, { 0xFFFF8020u, 0xF36F0000u, RW(D, 0), INS },       /* BFI (d: see INS), BFC */
    /* data, shifted register: 1110101 op S n | 0 imm3 d imm2 type m */
#define DPR(op) { 0xFFE08000u, 0xEA000000u | (op) << 21, RW(D, N | M), ANY }
#define CPR(op) { 0xFFF08F00u, 0xEA100F00u | (op) << 21, RW(0, N | M), ANY }
    DPR(0u), DPR(1u), DPR(2u), DPR(3u), DPR(4u), DPR(8u), DPR(10u), DPR(11u), DPR(13u), DPR(14u),
    CPR(0u), CPR(4u), CPR(8u), CPR(13u),
    { 0xFFEF8000u, 0xEA4F0000u, RW(D, M), ANY }, { 0xFFEF8000u, 0xEA6F0000u, RW(D, M), ANY },       /* MOV and shifts, MVN */
    /* data, register */
    { 0xFF80F0F0u, 0xFA00F000u, RW(D, N | M), ANY },                                                /* LSL LSR ASR ROR */
    { 0xFFAFF0C0u, 0xFA0FF080u, RW(D, M), ANY },                                                    /* SXTH SXTB UXTH UXTB, turned */
    { 0xFFF0F0C0u, 0xFA90F080u, RW(D, M), REV2 }, { 0xFFF0F0F0u, 0xFAB0F080u, RW(D, M), REV2 },     /* REV REV16 RBIT REVSH, CLZ */
    { 0xFFF000E0u, 0xFB000000u, RW(D, N | T | M), ANY }, { 0xFFF0F0F0u, 0xFB00F000u, RW(D, N | M), ANY },     /* MLA MLS, MUL */
    { 0xFFD000F0u, 0xFB800000u, RW(T | D, N | M), TWO }, { 0xFFD000F0u, 0xFBC00000u, RW(T | D, N | M), TWO }, /* xMULL, xMLAL */
    { 0xFFD0F0F0u, 0xFB90F0F0u, RW(D, N | M), ANY },                                                /* SDIV UDIV */
    /* memory, all [r11, #...] */
    { 0xFFFF0000u, 0xF88B0000u, RW(0, T), MEM1 }, { 0xFFFF0000u, 0xF8AB0000u, RW(0, T), MEM2 }, { 0xFFFF0000u, 0xF8CB0000u, RW(0, T), MEM4 },
    { 0xFEFF0000u, 0xF89B0000u, RW(T, 0), MEM1 }, { 0xFEFF0000u, 0xF8BB0000u, RW(T, 0), MEM2 }, { 0xFFFF0000u, 0xF8DB0000u, RW(T, 0), MEM4 },
    { 0xFFFF0000u, 0xE9CB0000u, RW(0, T | D), DUAL }, { 0xFFFF0000u, 0xE9DB0000u, RW(T | D, 0), DUAL },       /* STRD LDRD */
    { 0xFFFFA000u, 0xE88B0000u, 0, LIST }, { 0xFFFFEC00u, 0xE89B0000u, 0, LIST },                   /* STMIA (LR too), LDMIA (not r10, r11, LR, PC) */
    { 0xF800D000u, 0xF0008000u, 0, COND }, { 0xF800D000u, 0xF0009000u, 0, JUMP }, { 0xF800D000u, 0xF000D000u, 0, CALL },
    { 0xFFFFFFFFu, 0xF3AF8000u, 0, ANY },                                                           /* NOP */
};
static const struct narrow narrow[] = {
    { 0xFFC0u, 0x0000u, MOVS0 },                 /* MOVS d, m: not in an IT block */
    { 0xC000u, 0x0000u, ANY },                   /* shifts, ADD SUB MOV CMP: r0-r7 and immediates */
    { 0xFC00u, 0x4000u, ANY },                   /* the sixteen of r0-r7 */
    { 0xFF00u, 0x4400u, HI_ADD }, { 0xFF00u, 0x4500u, HI_CMP }, { 0xFF00u, 0x4600u, HI_MOV },
    { 0xFFFFu, 0x4770u, EXIT }, { 0xFFFFu, 0x4750u, EXIT }, { 0xFFFFu, 0x47D0u, CALL },             /* BX lr, BX r10, BLX r10 */
    { 0xF500u, 0xB100u, CB },
    { 0xFF00u, 0xB200u, ANY },                   /* SXTH SXTB UXTH UXTB */
    { 0xFF80u, 0xBA00u, ANY }, { 0xFFC0u, 0xBAC0u, ANY },                                           /* REV REV16, REVSH */
    { 0xFFFFu, 0xBF00u, ANY }, { 0xFF00u, 0xBF00u, ITB },
    { 0xFF00u, 0xDE00u, TRAP }, { 0xFFFFu, 0xDF00u, ANY },                                          /* UDF, SVC #0 */
    { 0xF000u, 0xD000u, COND16 }, { 0xF800u, 0xE000u, JUMP16 },
};

#define WRITES 0x13FFu                           /* r0-r9, r12 */
#define READS  0x5FFFu                           /* all but SP and PC */
static int bit(uint32_t set, uint32_t n) { return (set >> (n & 15u)) & 1u; }
static int32_t sext(uint32_t v, unsigned bits) { return (int32_t)(v << (32u - bits)) >> (32u - bits); }

/* a kind (ANY..TRAP), or -1. *to: a direct branch's way from its own address, else 1 */
static int look_wide(uint32_t w, const struct appcheck *a, int32_t *to)
{
    for (unsigned i = 0; i < sizeof wide / sizeof *wide; i++) {
        const struct wide *r = &wide[i];
        if ((w & r->mask) != r->value) continue;
        uint32_t n = w >> 16 & 15u, t = w >> 12 & 15u, d = w >> 8 & 15u, m = w & 15u;
        uint32_t wr = r->regs >> 4, rd = r->regs;
        if (((wr & T) && !bit(WRITES, t)) || ((wr & D) && !bit(WRITES, d)) || ((rd & N) && !bit(READS, n)) || ((rd & T) && !bit(READS, t)) ||
            ((rd & D) && !bit(READS, d)) || ((rd & M) && !bit(READS, m)))
            continue;
        *to = 1;
        uint32_t lsb = (w >> 10 & 0x1Cu) | (w >> 6 & 3u), low = w & 31u, off = w & 0xFFFu, s = w >> 26 & 1u, ok = 1;
        switch (r->kind) {
        case IMM: ok = (w & 0x04004000u) || !(w & 0x3000u) || (w & 0xFFu); break;     /* a zero spread over the word */
        case SAT: ok = !(w & 1u << 21) || lsb; break;
        case BITS: ok = lsb + low < 32u; break;
        case INS:
            ok = low >= lsb;
            if (!(r->regs & N)) break;
            if (d == 11u) ok = lsb == 0 && low == a->k - 1u;
            else if (d == 10u) ok = lsb == 4u && low == a->c - 1u;
            else ok = ok && bit(WRITES, d);
            break;
        case REV2: ok = n == m; break;
        case TWO: ok = t != d; break;
        case MEM1: ok = off + 1u <= a->slop; break;
        case MEM2: ok = off + 2u <= a->slop; break;
        case MEM4: ok = off + 4u <= a->slop; break;
        case DUAL: ok = (w & 0xFFu) * 4u + 8u <= a->slop && (!wr || t != d); break;
        case LIST: ok = (w & 0xFFFFu & ((w & 0xFFFFu) - 1u)) != 0; break;             /* two or more; fifteen are 60 bytes */
        case COND:
            ok = (w >> 23 & 7u) != 7u;
            *to = sext(s << 20 | (w >> 11 & 1u) << 19 | (w >> 13 & 1u) << 18 | (w >> 16 & 0x3Fu) << 12 | (w & 0x7FFu) << 1, 21) + 4;
            break;
        case JUMP: case CALL:
            *to = sext(s << 24 | ((w >> 13 ^ s ^ 1u) & 1u) << 23 | ((w >> 11 ^ s ^ 1u) & 1u) << 22 | (w >> 16 & 0x3FFu) << 12 | (w & 0x7FFu) << 1, 25) + 4;
            break;
        default: break;
        }
        if (ok) return r->kind;
    }
    return -1;
}

static int look_narrow(uint32_t h, int32_t *to)
{
    for (unsigned i = 0; i < sizeof narrow / sizeof *narrow; i++) {
        if ((h & narrow[i].mask) != narrow[i].value) continue;
        uint32_t d = (h & 7u) | (h >> 4 & 8u), m = h >> 3 & 15u, ok = 1;
        switch (narrow[i].kind) {
        case HI_ADD: case HI_MOV: ok = bit(WRITES, d) && bit(READS, m); break;
        case HI_CMP: ok = bit(READS, d) && bit(READS, m) && ((d | m) & 8u); break;
        case CB: *to = (int32_t)((h >> 3 & 0x40u) | (h >> 2 & 0x3Eu)) + 4; break;
        case ITB: ok = (h & 15u) && (h >> 4 & 15u) != 15u && ((h >> 4 & 15u) != 14u || (h & 15u) == 8u); break;
        case COND16: ok = (h >> 9 & 7u) != 7u; *to = sext(h & 0xFFu, 8) * 2 + 4; break;
        case JUMP16: *to = sext(h & 0x7FFu, 11) * 2 + 4; break;
        default: break;
        }
        return ok ? narrow[i].kind : -1;          /* the first line that fits decides */
    }
    return -1;
}

int appcheck(const uint16_t *code, uint32_t size, const struct appcheck *a, uint32_t *at)
{
    *at = 0;
    if (a->c < 5u || a->c > 16u || a->k < 5u || a->k > 20u || a->slop < 64u || a->slop > 4096u || !size || (size & 15u) || size > 1u << a->c)
        return APPCHECK_SIZE;
    for (uint32_t i = 0; i < (size + 63u) / 64u; i++) a->map[i] = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t it = 0, len;                    /* instructions left in the IT block */
        int ends = 0;
        for (uint32_t p = 0; p < size; p += len) {
            uint32_t h = code[p / 2u];
            int32_t to = 1;
            int kind;
            *at = p;
            len = h >= 0xE800u ? 4u : 2u;
            if ((p & 15u) + len > 16u) return APPCHECK_CROSS;
            kind = len == 4u ? look_wide(h << 16 | code[p / 2u + 1u], a, &to) : look_narrow(h, &to);
            if (kind < 0) return APPCHECK_CODE;
            if (pass && to != 1) {
                uint32_t q = p + (uint32_t)to;   /* before the code: a very large number */
                if (q >= size || !(a->map[q / 64u] >> (q / 2u % 32u) & 1u)) return APPCHECK_TARGET;
            }
            ends = !it && (kind == JUMP || kind == JUMP16 || kind == EXIT || kind == TRAP);
            if (it) {
                if (kind == MOVS0 || kind == CB || kind == ITB || kind == COND || kind == COND16 || kind == TRAP) return APPCHECK_IT;
                if (it > 1u && (kind == JUMP || kind == JUMP16 || kind == CALL || kind == EXIT)) return APPCHECK_IT;
                it--;
            } else {
                a->map[p / 64u] |= 1u << (p / 2u % 32u);
                if (kind == ITB) it = h & 1u ? 4u : h & 2u ? 3u : h & 4u ? 2u : 1u;
            }
            if (it && !((p + len) & 15u)) return APPCHECK_CROSS;
        }
        if (!ends) return APPCHECK_END;
    }
    return APPCHECK_OK;
}
