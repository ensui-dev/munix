/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T0 "hello": shared declarations. Spec: MUNIX specs test_images.md § T0. */
#ifndef T0_H
#define T0_H

#include <stdint.h>
#include "config.h"
#include "rknanod/rknanod.h"
#include "rknanod/entry.h"

/* ---- PMU-SRAM persistence block (0x03090000, 256 bytes) ------------------ */
#define T0_MAGIC        0x4D543030u /* "MT00" */
#define T0_REG0_TAG     0x4D550000u /* REG0 = tag | last action code */
#define T0_REG1_PAT     0x4D553031u
#define T0_REG2_PAT     (~T0_REG1_PAT)
#define T0_PATTERN_WORDS 32u
#define T0_CRU_MARK     0x15u       /* CRU_CLKSEL11[4:0] (test-out divider) */
#define T0_GRF_MARK_BIT 7u          /* GRF_GPIO1D_PULL bit 7: GPIO1_D7, not bonded on LFBGA121 */

struct t0_persist {
    uint32_t magic;         /* 0x00 */
    uint32_t boots;         /* 0x04 boot counter */
    uint32_t last_action;   /* 0x08 enum t0_action, written before the action */
    uint32_t last_step;     /* 0x0C sub-step (action B), 0xFF = completed */
    uint32_t wdt_ticks;     /* 0x10 TIMER ticks from WDT enable, updated in a tight loop */
    uint32_t probe_faults;  /* 0x14 faults absorbed by probe_read */
    uint32_t fault_count;   /* 0x18 unexpected faults (cumulative) */
    uint32_t fault_pc;      /* 0x1C last unexpected fault */
    uint32_t fault_lr;
    uint32_t fault_cfsr;
    uint32_t fault_hfsr;
    uint32_t fault_bfar;    /* 0x2C */
    uint32_t fault_ipsr;    /* 0x30 */
    uint32_t b_active;      /* 0x34 action B running: fault handler stays silent */
    uint32_t rsv0[2];
    uint32_t b_result[8];   /* 0x40 per iram gate bit: fault|diff<<10|lost<<20|done<<31 */
    uint32_t rsv1[8];
    uint32_t pattern[T0_PATTERN_WORDS]; /* 0x80..0xFF */
};
_Static_assert(sizeof(struct t0_persist) == 0x100, "persist block is 256 bytes");
_Static_assert(CFG_BUF_T0_PERSIST_SIZE >= sizeof(struct t0_persist), "buffer too small");

#define T0P ((volatile struct t0_persist *)CFG_BUF_T0_PERSIST_BASE)
#define T0_B_STACK_TOP (CFG_BUF_T0_B_STACK_BASE + CFG_BUF_T0_B_STACK_SIZE)

enum t0_action {
    ACT_NONE = 0,
    ACT_SYSRESETREQ = 1,    /* key UP */
    ACT_WDT_RESET = 2,      /* key DOWN */
    ACT_GLB_SRST = 3,       /* key LEFT */
    ACT_SYSRAM0_GATING = 4, /* key B */
    ACT_LOADER_REBOOT = 5,  /* key A, only if CFG_T0_LOADER_REBOOT */
    ACT_BITBAND = 6,        /* key SELECT */
    ACT_ROM_DUMP = 7,       /* key START */
    ACT_POWER_OFF = 8,      /* Power held 2 s */
};

static inline uint32_t t0_pattern_word(unsigned i)
{
    return (0x9E3779B9u * (i + 1u)) ^ 0x4D554E58u;
}

/* ---- timebase.c: TIMER ch1 on the 24 MHz crystal ------------------------- */
#define TICKS_PER_US 24u
#define TICKS_PER_MS 24000u
void tb_init(void);
uint32_t tb_now(void);             /* free-running up-count, 24 MHz, wraps ~179 s */
void tb_delay_us(uint32_t us);
uint32_t tb_uptime_ms(void);       /* since tb_init, 64-bit-safe accumulation */

/* ---- console.c ------------------------------------------------------------- */
void con_init(void);
int con_enabled(void);
void con_poll(void);               /* move ring bytes into the UART FIFO */
void con_flush(uint32_t timeout_ms);
int con_ring_empty(void);
void con_kv(const char *key, uint32_t val);       /* "T0 KEY=0x%08X" */
void con_kv_idx(const char *key, unsigned idx, uint32_t val); /* "T0 KEYn=..." */
void con_kv_str(const char *key, const char *val);
void con_line(const char *s);
unsigned con_lines(void);
void con_reset_lines(void);
void uart_raw_puts(const char *s);  /* blocking, no globals: for fault paths */
void uart_raw_hex(const char *key, uint32_t val);

/* ---- blink.c ----------------------------------------------------------------- */
struct blink_value { uint32_t value; uint8_t nibbles; };
void blink_init(const struct blink_value *list, unsigned n);
void blink_poll(void);
void backlight(int on);

/* ---- keys.c ------------------------------------------------------------------ */
int adc_sample(unsigned ch, uint32_t *out);
void keys_init(void);
void keys_poll(void);              /* call every 10 ms */
int keys_adc_ok(void);
void power_off(void);

/* ---- probes.c ---------------------------------------------------------------- */
void probes_snapshot(const struct rk_entry_state *st); /* reads only: first thing */
void probes_persistence(void);     /* report previous boot, then write fresh state */
void probes_cpu(void);
void probes_clocks(void);
void probes_dump(void);            /* the full report, one value per line */
unsigned probes_verdicts(struct blink_value *out, unsigned max);
void probes_bitband(void);         /* MM-7, key-triggered */

/* ---- actions.c --------------------------------------------------------------- */
void action_run(int key);          /* enum board_key */

/* ---- fault.c ----------------------------------------------------------------- */
void __attribute__((noreturn)) t0_fatal(void);

#endif
