/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Proof: every instruction appcheck() lets through is harmless. safe32()/safe16() are written from the decode trees of DDI 0403E
   A5.2 and A5.3, not from the table, and say which registers an instruction writes and what memory it reaches. */
#include <stdint.h>
#include "../../kernel/confine/src/appcheck.c"
uint32_t nondet_u32(void); uint16_t nondet_u16(void); uint8_t nondet_u8(void);
#define F(hi, lo) (w >> (lo) & ((1u << ((hi) - (lo) + 1)) - 1u))
static _Bool wr(uint32_t r) { return r <= 9u || r == 12u; }                     /* may be written freely */
static _Bool rdok(uint32_t r) { return r != 13u && r != 15u; }
static _Bool inwin(uint32_t off, uint32_t n, const struct appcheck *a) { return off + n <= a->slop; }   /* r11 < 2^k: it ends in the slop */
static _Bool alu(uint32_t op, uint32_t s, uint32_t n, uint32_t d)
{
    _Bool cmp = s && d == 15u && (op == 0 || op == 4 || op == 8 || op == 13);
    _Bool mov = n == 15u && (op == 2 || op == 3);
    _Bool known = op <= 4 || op == 8 || op == 10 || op == 11 || op == 13 || op == 14;
    return known && (mov || rdok(n)) && (cmp || wr(d));
}
static _Bool safe32(uint32_t w, const struct appcheck *a)
{
    uint32_t n = F(19, 16), t = F(15, 12), d = F(11, 8), m = F(3, 0), sh = F(14, 12) << 2 | F(7, 6);
    switch (F(28, 27)) {
    case 1:
        if (F(26, 26)) return 0;                                                /* coprocessor */
        if (F(25, 25)) return !F(15, 15) && alu(F(24, 21), F(20, 20), n, d) && rdok(m);
        if (!F(22, 22)) {                                                       /* LDM STM */
            uint32_t l = F(15, 0), cnt = 0;
            for (int i = 0; i < 16; i++) cnt += l >> i & 1u;
            if (F(24, 23) != 1u || F(21, 21) || n != 11u || cnt < 2u || !inwin(0, 4u * cnt, a)) return 0;
            return F(20, 20) ? !(l & ~0x13FFu) : !(l & 0xA000u);
        }
        if (!F(24, 24) || !F(23, 23) || F(21, 21) || n != 11u || !inwin(F(7, 0) * 4u, 8u, a)) return 0;     /* LDRD STRD [r11, #+] only */
        return F(20, 20) ? wr(t) && wr(d) && t != d : rdok(t) && rdok(d);
    case 2:
        if (!F(15, 15)) {
            if (!F(25, 25)) {
                uint32_t i12 = F(26, 26) << 11 | F(14, 12) << 8 | F(7, 0);
                return alu(F(24, 21), F(20, 20), n, d) && !(i12 >> 10 == 0 && (i12 >> 8 & 3u) && !(i12 & 0xFFu));
            }
            switch (F(24, 20)) {
            case 0: case 10: return wr(d) && rdok(n);
            case 4: case 12: return wr(d);
            case 16: case 24: return wr(d) && rdok(n) && !F(26, 26) && !F(5, 5);
            case 18: case 26: return wr(d) && rdok(n) && sh && !F(26, 26) && !F(5, 5);
            case 20: case 28: return wr(d) && rdok(n) && sh + F(4, 0) <= 31u && !F(26, 26) && !F(5, 5);
            case 22:
                if (F(26, 26) || F(5, 5) || F(4, 0) < sh) return 0;
                if (n == 15u) return wr(d);
                if (!rdok(n)) return 0;
                if (d == 11u) return sh == 0 && F(4, 0) + 1u == a->k;            /* all bits below 2^k, none above */
                if (d == 10u) return sh == 4u && F(4, 0) + 1u == a->c;           /* bits 0-3 stay 0001 */
                return wr(d);
            default: return 0;
            }
        }
        if (F(12, 12)) return 1;                                                /* B T4, BL: their targets are checked apart */
        if (F(14, 14)) return 0;
        return F(25, 23) != 7u || w == 0xF3AF8000u;                             /* B<c>; of MSR MRS hints barriers only NOP */
    case 3:
        if (F(26, 26)) return 0;
        if (!F(25, 25)) {
            if (F(22, 21) == 3u || !F(23, 23) || n != 11u || !inwin(F(11, 0), 1u << F(22, 21), a)) return 0;
            if (!F(20, 20)) return !F(24, 24) && rdok(t);
            return wr(t) && !(F(24, 24) && F(22, 21) == 2u);
        }
        if (!F(24, 24)) {
            if (t != 15u || !wr(d) || !rdok(m)) return 0;
            if (!F(23, 23)) return F(7, 4) == 0 ? rdok(n) : F(7, 6) == 2u && n == 15u && !F(21, 21);
            return n == m && ((F(22, 20) == 1u && F(7, 6) == 2u) || (F(22, 20) == 3u && F(7, 4) == 8u));
        }
        if (!rdok(n) || !rdok(m) || !wr(d)) return 0;
        if (!F(23, 23)) return !F(22, 20) && (F(7, 4) == 0 ? t != 13u : F(7, 4) == 1u && rdok(t));
        if (F(22, 20) == 1u || F(22, 20) == 3u) return F(7, 4) == 15u && t == 15u;
        return !F(20, 20) && F(7, 4) == 0 && wr(t) && t != d;
    default: return 0;
    }
}
static _Bool safe16(uint32_t w)
{
    uint32_t d = F(7, 7) << 3 | F(2, 0), m = F(6, 3);
    if (F(15, 14) == 0) return 1;
    if (F(15, 10) == 16u) return 1;
    if (F(15, 10) == 17u) {
        if (F(9, 8) == 1u) return rdok(d) && rdok(m) && (d > 7u || m > 7u);
        if (F(9, 8) != 3u) return wr(d) && rdok(m);
        return !F(2, 0) && (m == 10u || (m == 14u && !F(7, 7)));                /* BX BLX through r10, BX lr */
    }
    if (F(15, 12) == 11u) {
        if (F(8, 8) && !F(10, 10)) return 1;                                    /* CBZ CBNZ */
        if (F(11, 8) == 2u) return 1;                                           /* extends */
        if (F(11, 8) == 10u) return F(7, 6) != 2u;                              /* REV REV16 REVSH */
        if (F(11, 8) != 15u) return 0;
        if (!F(3, 0)) return !F(7, 4);                                          /* NOP alone */
        return F(7, 4) < 14u || (F(7, 4) == 14u && F(3, 0) == 8u);              /* IT */
    }
    if (F(15, 12) == 13u) return F(11, 8) != 15u || !F(7, 0);                   /* B<c>, UDF; SVC 0 only */
    return F(15, 11) == 28u;
}
static int32_t sx(uint32_t v, int n) { return v >> (n - 1) & 1u ? (int32_t)(v | ~((1u << n) - 1u)) : (int32_t)v; }
int main(void)
{
    struct appcheck a = { nondet_u8(), nondet_u8(), nondet_u16(), 0 };
    __CPROVER_assume(a.c >= 5 && a.c <= 16 && a.k >= 5 && a.k <= 20 && a.slop >= 64 && a.slop <= 4096);
    int32_t to = 1;
#ifdef NARROW
    uint32_t w = nondet_u16(); __CPROVER_assume(w < 0xE800u);
    int k = look_narrow(w, &to);
    __CPROVER_assert(k < 0 || safe16(w), "16 bits: what is let through is harmless");
    if (k >= 0) {
        int32_t want = F(15, 12) == 13u && F(11, 8) < 14u ? sx(F(7, 0) << 1, 9) + 4 : F(15, 11) == 28u ? sx(F(10, 0) << 1, 12) + 4
                     : F(15, 12) == 11u && F(8, 8) && !F(10, 10) ? (int32_t)(F(9, 9) << 6 | F(7, 3) << 1) + 4 : 1;
        __CPROVER_assert(to == want, "16 bits: a branch's target is the real one, and every branch has one");
        __CPROVER_assert((k == EXIT) == (w == 0x4770u || w == 0x4750u) && (k == JUMP16) == (F(15, 11) == 28u) && (k == ITB) == (F(15, 8) == 0xBFu && F(3, 0)) &&
                         (k == TRAP) == (F(15, 8) == 0xDEu) && (k == CALL) == (w == 0x47D0u), "16 bits: the kinds the flow rules use are right");
    }
#else
    uint32_t w = nondet_u32(); __CPROVER_assume(w >= 0xE8000000u);
    int k = look_wide(w, &a, &to);
    __CPROVER_assert(k < 0 || safe32(w, &a), "32 bits: what is let through is harmless");
    if (k >= 0) {
        _Bool br = F(28, 27) == 2u && F(15, 15) && w != 0xF3AF8000u;
        uint32_t s = F(26, 26), i1 = !(F(13, 13) ^ s), i2 = !(F(11, 11) ^ s);
        int32_t want = !br ? 1 : F(12, 12) ? sx(s << 24 | i1 << 23 | i2 << 22 | F(25, 16) << 12 | F(10, 0) << 1, 25) + 4
                     : sx(s << 20 | F(11, 11) << 19 | F(13, 13) << 18 | F(21, 16) << 12 | F(10, 0) << 1, 21) + 4;
        __CPROVER_assert(to == want, "32 bits: a branch's target is the real one, and every branch has one");
        __CPROVER_assert((k == JUMP) == (br && F(12, 12) && !F(14, 14)) && (k == CALL) == (br && F(12, 12) && F(14, 14)) && (k == COND) == (br && !F(12, 12)),
                         "32 bits: the kinds the flow rules use are right");
    }
#endif
#ifdef REACH
    __CPROVER_assert(k < 0, "REACH: something is let through");
#endif
}
