/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ARMv7-M core registers (System Control Space) and intrinsics.
 *
 * Written from the ARMv7-M Architecture Reference Manual register
 * descriptions (System Control Space, B3.2-B3.4). Only what MUNIX uses.
 * The SCS is private to each core: on a dual-core SoC every core sees its
 * own NVIC, SysTick and SCB at these addresses.
 */
#ifndef MUNIX_ARCH_ARMV7M_H
#define MUNIX_ARCH_ARMV7M_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define REG8(addr)  (*(volatile uint8_t *)(uintptr_t)(addr))

/* ---- System control block -------------------------------------------- */
#define SCS_ICTR        0xE000E004u /* interrupt controller type */
#define SCS_ACTLR       0xE000E008u /* auxiliary control */
#define SCB_CPUID       0xE000ED00u
#define SCB_ICSR        0xE000ED04u
#define SCB_VTOR        0xE000ED08u
#define SCB_AIRCR       0xE000ED0Cu
#define SCB_SCR         0xE000ED10u
#define SCB_CCR         0xE000ED14u
#define SCB_SHPR1       0xE000ED18u
#define SCB_SHPR2       0xE000ED1Cu
#define SCB_SHPR3       0xE000ED20u
#define SCB_SHCSR       0xE000ED24u
#define SCB_CFSR        0xE000ED28u /* MMFSR | BFSR << 8 | UFSR << 16 */
#define SCB_HFSR        0xE000ED2Cu
#define SCB_DFSR        0xE000ED30u
#define SCB_MMFAR       0xE000ED34u
#define SCB_BFAR        0xE000ED38u
#define SCB_AFSR        0xE000ED3Cu

#define AIRCR_VECTKEY       (0x05FAu << 16)
#define AIRCR_SYSRESETREQ   (1u << 2)
#define AIRCR_PRIGROUP_MASK (7u << 8)

#define SHCSR_MEMFAULTENA   (1u << 16)
#define SHCSR_BUSFAULTENA   (1u << 17)
#define SHCSR_USGFAULTENA   (1u << 18)
#define SHCSR_BUSFAULTPENDED (1u << 14)
#define SHCSR_SVCALLPENDED  (1u << 15)

#define CFSR_BFSR_IBUSERR    (1u << 8)
#define CFSR_BFSR_PRECISERR  (1u << 9)
#define CFSR_BFSR_IMPRECISERR (1u << 10)
#define CFSR_BFSR_BFARVALID  (1u << 15)
#define HFSR_FORCED          (1u << 30)

/* ---- MPU (registers exist only if implemented; TYPE reads 0 otherwise) -- */
#define MPU_TYPE        0xE000ED90u /* DREGION = bits 15:8 */
#define MPU_CTRL        0xE000ED94u

/* ---- Debug unit: data watchpoints (DWT) and the DebugMonitor exception ----- */
#define SCB_DHCSR       0xE000EDF0u
#define SCB_DEMCR       0xE000EDFCu
#define DHCSR_C_DEBUGEN     (1u << 0) /* a debugger is attached: a watchpoint halts the core */
#define DEMCR_MON_EN        (1u << 16)
#define DEMCR_MON_PEND      (1u << 17)
#define DEMCR_TRCENA        (1u << 24) /* the DWT's own enable */
#define DFSR_DWTTRAP        (1u << 2) /* write 1 to clear */
#define FP_CTRL         0xE0002000u /* flash patch and breakpoints; a write counts only with KEY set */
#define FP_CTRL_KEY         (1u << 1)
#define DWT_CTRL        0xE0001000u /* number of comparators = bits 31:28 */
#define DWT_COMP(n)     (0xE0001020u + 16u * (n))
#define DWT_MASK(n)     (0xE0001024u + 16u * (n)) /* how many low address bits are left out of the comparison */
#define DWT_FUNCTION(n) (0xE0001028u + 16u * (n))
#define DWT_FN_OFF          0u
#define DWT_FN_WRITE        6u
#define DWT_FN_RW           7u
#define DWT_FN_MATCHED      (1u << 24) /* cleared by reading */

/* ---- SysTick ------------------------------------------------------------ */
#define SYST_CSR        0xE000E010u
#define SYST_RVR        0xE000E014u
#define SYST_CVR        0xE000E018u
#define SYST_CALIB      0xE000E01Cu

#define SYST_CSR_ENABLE     (1u << 0)
#define SYST_CSR_TICKINT    (1u << 1)
#define SYST_CSR_CLKSOURCE  (1u << 2) /* 1 = processor clock */
#define SYST_CSR_COUNTFLAG  (1u << 16)

/* ---- NVIC (n = register index, 32 lines each) ---------------------------- */
#define NVIC_ISER(n)    (0xE000E100u + 4u * (n))
#define NVIC_ICER(n)    (0xE000E180u + 4u * (n))
#define NVIC_ISPR(n)    (0xE000E200u + 4u * (n))
#define NVIC_ICPR(n)    (0xE000E280u + 4u * (n))
#define NVIC_IABR(n)    (0xE000E300u + 4u * (n))
#define NVIC_IPR_BYTE(irq) (0xE000E400u + (irq))
#define NVIC_REG_COUNT  8u /* ARMv7-M allows up to 16; 8 covers 256 lines */

/* ---- Exception stack frame (basic, no FP on Cortex-M3) -------------------- */
enum { FRAME_R0, FRAME_R1, FRAME_R2, FRAME_R3, FRAME_R12, FRAME_LR, FRAME_PC, FRAME_XPSR };

/* ---- Intrinsics ------------------------------------------------------------ */
static inline void cpu_irq_disable(void) { __asm volatile("cpsid i" ::: "memory"); }
static inline void cpu_fault_disable(void) { __asm volatile("cpsid f" ::: "memory"); }
static inline void cpu_dsb(void) { __asm volatile("dsb" ::: "memory"); }
static inline void cpu_isb(void) { __asm volatile("isb" ::: "memory"); }
static inline void cpu_dmb(void) { __asm volatile("dmb" ::: "memory"); }
static inline void cpu_nop(void) { __asm volatile("nop"); }

static inline uint32_t cpu_get_primask(void)
{ uint32_t v; __asm volatile("mrs %0, primask" : "=r"(v)); return v; }
static inline uint32_t cpu_get_faultmask(void)
{ uint32_t v; __asm volatile("mrs %0, faultmask" : "=r"(v)); return v; }
static inline uint32_t cpu_get_basepri(void)
{ uint32_t v; __asm volatile("mrs %0, basepri" : "=r"(v)); return v; }
static inline uint32_t cpu_get_control(void)
{ uint32_t v; __asm volatile("mrs %0, control" : "=r"(v)); return v; }
static inline uint32_t cpu_get_msp(void)
{ uint32_t v; __asm volatile("mrs %0, msp" : "=r"(v)); return v; }

/* SYSRESETREQ only. VECTRESET and VECTCLRACTIVE are debug-state bits whose
 * effect outside Debug state is UNPREDICTABLE in ARMv7-M, so they are never
 * set. PRIGROUP is preserved. */
static inline __attribute__((noreturn)) void cpu_system_reset(void)
{
    cpu_dsb();
    REG32(SCB_AIRCR) = AIRCR_VECTKEY | (REG32(SCB_AIRCR) & AIRCR_PRIGROUP_MASK) |
                       AIRCR_SYSRESETREQ;
    cpu_dsb();
    for (;;)
        cpu_nop();
}

#endif /* MUNIX_ARCH_ARMV7M_H */
