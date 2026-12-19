/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B executive, M3 skeleton (specs architecture.md § 3.3-3.4).
 *
 * Runs on core B from HIGHRAM0, thread mode on the main stack, no kernel.
 * Start-up: zero bss, probe the core, check the ABI word core A wrote, start
 * the SysTick heartbeat (1 ms), enable the A->B doorbell (mailbox ch0, IRQ 9),
 * post READY. Then it serves the command ring until core A stops it.
 *
 * Any fault or unexpected exception writes the fault record, rings the urgent
 * doorbell (B->A ch2) and spins: recovery is core A's job (reset core B).
 *
 * Writes nothing outside HIGHRAM and the mailbox, except the test words core A
 * names for COREB_R_TEST_STORE (range-checked).
 *
 * ABI 1.1 test commands (test images M3b and later): COREB_R_NVIC reads / clears
 * core B's NVIC pending bits and drives spare mailbox channels for the IRQ-routing
 * probe (test_images.md T1 step 5); COREB_R_LOAD runs a read-modify-write loop over
 * a window of HIGHRAM1 between command checks, as bus load for the DMA tests (step 6).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/grf.h"
#include "rknanod/mailbox.h"
#include "munix/coreb_proto.h"

#define CTRL ((struct coreb_ctrl *)COREB_CTRL_ADDR)
#define IRQ_DOORBELL MBOX_IRQ(COREB_DB_CTRL)

extern uint32_t __bss_start[], __bss_end[];

void exec_reset(void);
void exec_main(void);
void exec_fault(void);
void exec_systick(void);
void exec_doorbell(void);

/* Core B's reset table (read at address 0 = HIGHRAM0). The reset entry uses
 * the low alias, as the stock core-B modules do; exec_reset then jumps to the
 * linked (0x0100xxxx) address, so all code runs there: relative branches would
 * otherwise stay in the alias, and fault PCs would not match the slot. */
#define V(f) ((uint32_t)(uintptr_t)&(f))
__attribute__((section(".vectors"), used))
const uint32_t exec_vectors[16 + 41] = {
    [0] = COREB_STACK_TOP,
    [1] = V(exec_reset) - COREB_EXEC_ADDR,
    [2 ... 14] = V(exec_fault),
    [15] = V(exec_systick),
    [16 ... 16 + IRQ_DOORBELL - 1] = V(exec_fault),
    [16 + IRQ_DOORBELL] = V(exec_doorbell),
    [16 + IRQ_DOORBELL + 1 ... 16 + 40] = V(exec_fault),
};

static uint32_t evt_seq;
static volatile uint32_t *load_p, *load_end, *load_start;   /* active memory load, 0 = none */

static void ring_core_a(unsigned ch)
{
    cpu_dsb();                                  /* ring and record stores first */
    MBOX_REG(MBOX_B2A_CMD(ch)) = ch;
    MBOX_REG(MBOX_B2A_DAT(ch)) = ++evt_seq;
}

static void post(uint32_t type, uint32_t seq, const uint32_t *w)
{
    struct coreb_rec r = { type, seq, { 0 } };
    for (unsigned i = 0; i < 6u; i++)
        r.w[i] = w ? w[i] : 0u;
    if (coreb_ring_push(&CTRL->evt, &r) != 0)
        CTRL->evt_dropped++;
    ring_core_a(COREB_DB_CTRL);
}

static int test_addr_ok(uint32_t a)
{
    if (a & 3u)
        return 0;
    if (a >= 0x03000000u && a < 0x030A0000u)                    /* SYSRAM0/1, PMU-SRAM */
        return 1;
    return a >= COREB_CTRL_ADDR && a < COREB_CTRL_ADDR + 0x1000u; /* control block */
}

static void handle(const struct coreb_rec *r)
{
    uint32_t w[6] = { 0 };
    switch (r->type) {
    case COREB_R_ECHO:
        for (unsigned i = 0; i < 6u; i++)
            w[i] = r->w[i] + 1u;
        post(COREB_R_ECHO, r->seq, w);
        return;
    case COREB_R_FAULT_TEST:
        __asm volatile("udf #0x4d");            /* UsageFault (undefined instruction) */
        return;
    case COREB_R_TEST_STORE:
        if (r->w[0] < COREB_TEST_WORDS && test_addr_ok(CTRL->test_addr[r->w[0]])) {
            REG32(CTRL->test_addr[r->w[0]]) = r->w[1];
            cpu_dsb();
            w[0] = r->w[0];
            post(COREB_R_TEST_STORE, r->seq, w);
            return;
        }
        break;
    case COREB_R_NVIC:
        switch (r->w[0]) {
        case COREB_NVIC_CLEAR:
            w[0] = REG32(NVIC_ISPR(0));
            w[1] = REG32(NVIC_ISPR(1));
            REG32(NVIC_ICPR(0)) = 0xFFFFFFFFu;
            REG32(NVIC_ICPR(1)) = 0xFFFFFFFFu;
            cpu_dsb();
            post(COREB_R_NVIC, r->seq, w);
            return;
        case COREB_NVIC_READ:
            w[0] = REG32(NVIC_ISPR(0));
            w[1] = REG32(NVIC_ISPR(1));
            w[2] = REG32(NVIC_ISER(0));
            w[3] = REG32(NVIC_ISER(1));
            w[4] = MBOX_REG(MBOX_A2B_STATUS);
            post(COREB_R_NVIC, r->seq, w);
            return;
        case COREB_NVIC_A2B_INTEN: {
            uint32_t m = (r->w[1] & 0xFu) | (1u << COREB_DB_CTRL);
            MBOX_REG(MBOX_A2B_STATUS) = 0xFu & ~(1u << COREB_DB_CTRL);
            MBOX_REG(MBOX_A2B_INTEN) = m;
            cpu_dsb();
            w[0] = MBOX_REG(MBOX_A2B_INTEN);
            post(COREB_R_NVIC, r->seq, w);
            return;
        }
        case COREB_NVIC_B2A_RING:
            if (r->w[1] < 4u && r->w[1] != COREB_DB_CTRL && r->w[1] != COREB_DB_URGENT) {
                cpu_dsb();
                MBOX_REG(MBOX_B2A_CMD(r->w[1])) = r->w[1];
                MBOX_REG(MBOX_B2A_DAT(r->w[1])) = ++evt_seq;
                w[0] = r->w[1];
                post(COREB_R_NVIC, r->seq, w);
                return;
            }
            break;
        default:
            break;
        }
        break;
    case COREB_R_LOAD: {
        uint32_t a = r->w[0], n = r->w[1];
        if (!n) {
            load_p = load_end = load_start = 0;
            post(COREB_R_LOAD, r->seq, w);
            return;
        }
        if (!(a & 3u) && !(n & 3u) && a >= COREB_LOAD_MIN && n <= COREB_LOAD_END - a) {
            load_start = load_p = (volatile uint32_t *)(uintptr_t)a;
            load_end = (volatile uint32_t *)(uintptr_t)(a + n);
            w[0] = a;
            w[1] = n;
            post(COREB_R_LOAD, r->seq, w);
            return;
        }
        break;
    }
    default:
        break;
    }
    w[0] = r->type;
    post(COREB_R_ERROR, r->seq, w);
}

__attribute__((naked, used)) void exec_reset(void)
{
    __asm volatile("ldr r0, =exec_main\n\tbx r0\n\t.ltorg\n");
}

void __attribute__((noreturn, used)) exec_main(void)
{
    struct coreb_ctrl *c = CTRL;
    for (uint32_t *p = __bss_start; p < __bss_end; p++)
        *p = 0;
    REG32(SCB_VTOR) = COREB_EXEC_ADDR;
    REG32(SCB_SHCSR) = SHCSR_MEMFAULTENA | SHCSR_BUSFAULTENA | SHCSR_USGFAULTENA;
    cpu_dsb();
    cpu_isb();

    c->probe_cpuid = REG32(SCB_CPUID);
    c->probe_mpu_type = REG32(MPU_TYPE);
    c->probe_ictr = REG32(SCS_ICTR);
    c->probe_cpu_id = GRF_REG(GRF_CPU_ID);

    if (c->magic != COREB_MAGIC || (c->abi >> 16) != (COREB_ABI >> 16)) {
        c->state = COREB_ST_BAD_ABI;
        ring_core_a(COREB_DB_URGENT);
        for (;;)
            __asm volatile("wfi");
    }

    /* heartbeat: 1 ms SysTick from the processor clock core A reported */
    uint32_t reload = c->core_b_hz / 1000u;
    if (reload >= 2u && reload <= 0x01000000u) {
        REG32(SYST_RVR) = reload - 1u;
        REG32(SYST_CVR) = 0;
        REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
    }

    /* doorbell from core A: core B owns A2B_INTEN (core A owns B2A_INTEN) */
    MBOX_REG(MBOX_A2B_STATUS) = 1u << COREB_DB_CTRL;
    MBOX_REG(MBOX_A2B_INTEN) |= 1u << COREB_DB_CTRL;
    REG32(NVIC_ICPR(0)) = 1u << IRQ_DOORBELL;
    REG32(NVIC_ISER(0)) = 1u << IRQ_DOORBELL;

    c->state = COREB_ST_READY;
    uint32_t w[6] = { COREB_ABI, c->probe_cpuid, c->probe_mpu_type, c->probe_ictr,
                      c->probe_cpu_id, 0 };
    post(COREB_R_READY, 0, w);

    for (;;) {
        struct coreb_rec r;
        int n;
        while ((n = coreb_ring_pop(&c->cmd, &r)) == 1)
            handle(&r);
        if (n < 0) {                            /* core A's index is corrupt */
            c->fault_valid = 2;
            c->state = COREB_ST_FAULT;
            ring_core_a(COREB_DB_URGENT);
            for (;;)
                __asm volatile("wfi");
        }
        if (load_p) {                           /* memory load: 1 KiB, then look at the ring again */
            volatile uint32_t *p = load_p, *e = p + 256;
            if (e > load_end)
                e = load_end;
            for (; p < e; p++)
                *p = *p + 1u;
            if (p >= load_end) {
                p = load_start;
                c->load_passes++;
            }
            load_p = p;
            continue;
        }
        /* sleep only if still empty; a doorbell between the check and WFI
         * pends the IRQ, which wakes WFI even with PRIMASK set */
        __asm volatile("cpsid i" ::: "memory");
        if (c->cmd.head == c->cmd.tail)
            __asm volatile("wfi");
        __asm volatile("cpsie i" ::: "memory");
    }
}

void __attribute__((used)) exec_systick(void)
{
    CTRL->heartbeat++;
}

void __attribute__((used)) exec_doorbell(void)
{
    /* level IRQ: clear the status bit; the main loop re-reads the ring */
    MBOX_REG(MBOX_A2B_STATUS) = 1u << COREB_DB_CTRL;
    cpu_dsb();
}

/* Faults and unexpected exceptions. The executive runs on MSP only. */
__attribute__((naked)) void exec_fault(void)
{
    __asm volatile("mrs r0, msp\n\tb exec_fault_c\n");
}

void __attribute__((noreturn, used)) exec_fault_c(const uint32_t *frame)
{
    struct coreb_ctrl *c = CTRL;
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    uintptr_t f = (uintptr_t)frame;
    int frame_ok = f >= COREB_STACK_TOP - 0x1000u && f + 32u <= COREB_STACK_TOP && !(f & 3u);
    c->fault_ipsr = ipsr & 0x1FFu;
    c->fault_pc = frame_ok ? frame[6] : 0u;
    c->fault_lr = frame_ok ? frame[5] : 0u;
    c->fault_cfsr = REG32(SCB_CFSR);
    c->fault_hfsr = REG32(SCB_HFSR);
    c->fault_valid = 1;
    c->state = COREB_ST_FAULT;
    ring_core_a(COREB_DB_URGENT);
    for (;;) {
    }
}
