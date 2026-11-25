/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Fault handling for T0 (ARMv7-M exception model).
 *  - A fault on probe_read's single load is absorbed: r0 = RK_PROBE_FAULT,
 *    PC skips the 2-byte instruction. Used to probe gated RAM, the bit-band
 *    alias and the boot ROM without hanging the image on a bus error.
 *  - Anything else is recorded in the PMU-SRAM block (survives a soft reset),
 *    printed with the raw UART writer, then the image waits in a fast blink:
 *    Power held 2 s still powers off, otherwise the 8 s reset or loader mode.
 * No .data/.bss is used here: action B runs with SYSRAM0 disturbed.
 */
#include "t0.h"

/* PMU-SRAM may still be gated very early (before probes_persistence): a write
 * to it from a fault handler must not raise a second fault. */
static int persist_ok(void)
{
    return !cru_gated(CLK_PMU_RAM_IF) && !cru_gated(CLK_PMU_RAM0);
}

void __attribute__((noreturn)) t0_fatal(void)
{
    uint32_t t = tb_now(), held = 0;
    int on = 0;
    for (;;) {
        if (tb_now() - t >= 100u * TICKS_PER_MS) {
            t = tb_now();
            on = !on;
            backlight(on);
            if (gpio_read(BOARD_PIN_POWER_KEY) == BOARD_POWER_KEY_ACTIVE_HIGH) {
                if (++held >= 20u) {                /* 2 s */
                    backlight(0);
                    gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
                }
            } else {
                held = 0;
            }
        }
    }
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return;
    uint32_t cfsr = REG32(SCB_CFSR), hfsr = REG32(SCB_HFSR);
    uint32_t pc = frame[FRAME_PC];
    if ((pc & ~1u) == ((uint32_t)(uintptr_t)probe_read_insn & ~1u)) {
        frame[FRAME_R0] = RK_PROBE_FAULT;
        frame[FRAME_PC] = pc + 2u;
        if (persist_ok())
            T0P->probe_faults++;
        REG32(SCB_CFSR) = cfsr;                     /* write-one-to-clear */
        REG32(SCB_HFSR) = hfsr;
        return;
    }
    volatile struct t0_persist *p = T0P;
    if (!persist_ok()) {
        uart_raw_hex("FAULT_PC_EARLY", pc);
        t0_fatal();
    }
    p->fault_count++;
    p->fault_pc = pc;
    p->fault_lr = frame[FRAME_LR];
    p->fault_cfsr = cfsr;
    p->fault_hfsr = hfsr;
    p->fault_bfar = REG32(SCB_BFAR);
    p->fault_ipsr = ipsr;
    if (!p->b_active) {
        uart_raw_puts("\nT0 FAULT=1\n");
        uart_raw_hex("FAULT_IPSR", ipsr);
        uart_raw_hex("FAULT_PC", pc);
        uart_raw_hex("FAULT_LR", frame[FRAME_LR]);
        uart_raw_hex("FAULT_CFSR", cfsr);
        uart_raw_hex("FAULT_HFSR", hfsr);
        uart_raw_hex("FAULT_BFAR", REG32(SCB_BFAR));
        uart_raw_hex("FAULT_MMFAR", REG32(SCB_MMFAR));
    }
    t0_fatal();
}

void irq_unexpected(uint32_t ipsr)
{
    /* PRIMASK stays set for the whole run, so this should never happen. */
    if (!persist_ok()) {
        uart_raw_hex("UNEXPECTED_EXCEPTION_EARLY", ipsr);
        t0_fatal();
    }
    T0P->fault_count++;
    T0P->fault_ipsr = ipsr | 0x80000000u;
    if (!T0P->b_active)
        uart_raw_hex("UNEXPECTED_EXCEPTION", ipsr);
    t0_fatal();
}
