<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# T0: implementation notes, spec ambiguities and deviations

Spec: ap30-re `docs/specs/test_images.md` § Common design and § T0 (as of 2026-11-23, incl.
the coordinator's corrections of that day). Where the spec was ambiguous the safest
option was taken; each choice is listed here.

## Deviations from the spec (deliberate)
| # | Spec says | T0 does | Why |
|---|---|---|---|
| D1 | Step 6: bit-band alias probe (MM-7) in the default boot path | runs only on key **Select** | a bus hang or fault on an unknown alias at boot would hang (or reset-loop) every boot; the spec's own rule is "risky probes only on a key press" |
| D2 | SYSRESETREQ via AIRCR = 0x05FA0007 | AIRCR = 0x05FA0004 \| PRIGROUP | VECTRESET and VECTCLRACTIVE are debug-state bits; writing them outside Debug state is UNPREDICTABLE in ARMv7-M |
| D3 | PMU-SRAM block 0x03090000-0x030900FF with a 64-word pattern | 32-word pattern (0x80-0xFF) | a 64-word pattern alone would fill the whole 256-byte block; the header (magic, counter, last action, fault record, B results) needs the first half |
| D4 | Down: TIMER count saved "every 1 ms" | saved in a tight loop | finer resolution for the pclk estimate (PW-4); same mechanism |
| D5 | B: "write a pattern to every 32 KiB block" | 3 pattern words per block (offsets 0x100, 0x4000, 0x7F00) | enough to attribute a block to a gate bit and to see retention, far fewer accesses to a possibly stalling bus |
| D6 | B: ends unspecified | always ends in SYSRESETREQ; results reported on the next boot | the test overwrites SYSRAM0 (our .data/.bss) and the DesignWare watchdog cannot be stopped once enabled |
| D7 | Keys: "poll the keys every 10 ms" | plus arming rules: actions only after 3 s uptime **and** 1 s of continuous "released"; 300 ms hold; one action per press | a stuck or misread ADC can never fire a reset action at boot, so a reset action can never become a reboot loop |
| D8 | Power 2 s = power off | Power arms after 5 s uptime and 200 ms released; after power-off, if still running (VBUS), T0 restores POWERHOLD and continues | stock ignores Power for 5 s after VBUS insertion (PLAYON may read high when USB is plugged); keeps the session usable with USB in |
| D9 | Handoff dump of full ranges (CRU 0x00-0xF8, GRF 0x00-0xFC, PMU 0x00-0x4C) | only the registers the TRM documents in those ranges | reads of undocumented offsets are not known to be safe |
| D10 | Dump GPIO0/1/2, ADC, WDT | each block read only when its bus clock gate is open; otherwise `GATED` | a read of a gated APB block is not documented to be safe |
| D11 | Use the HIFIYF18 header as the template for `build_image` | header built from scratch from docs/formats.md: vendor "MUNIX", model "MUNIX t0", version 0.0.1, BCD date, stage count 4 (stage[0-2] = offset 0x200 size 0), all other group counts 0 except unk = 1 entry (0, 0) | clean-room rule (no firmware image read); the loader reads only magic, size, the copy and stage[3] |

## Ambiguities resolved (safest option)
| # | Question | Choice |
|---|---|---|
| A1 | Addresses for the zero-size stage3 records 1 and 2 | `*_va` = end of stage3 (a valid file position), `*_pa` = 0x03040000 for code, data and bss: unused SYSRAM0, outside the loader areas and beyond our bss, so even a loader that touched one sector for a zero size could not hit the image or itself |
| A2 | Alignment of section blobs inside stage3 | code right after the 0x68-byte record table (va 0x03050068, as the spec states), data aligned to 16 bytes |
| A3 | PMU_SYS_REG0-2 write semantics (REG3 is used with a 31:16 mask by the loader; the TRM shows plain 32-bit RW) | plain 32-bit writes; T0 reads them back once and reports `REGn_READBACK`, which settles it |
| A4 | PMU_SYS_REG use | REG0 = 0x4D55xxxx (tag + last action code), REG1 = pattern 0x4D553031 (during action B: progress 0x4D42xxxx), REG2 = ~REG1. **REG3 is never written** except by key A, which is compiled out by default (`t0.loader_reboot = false`) |
| A5 | "Harmless" CRU field and GRF pull bit for reset markers | CRU_CLKSEL11 bits 4:0 (test-out divider; the test clock gate and pin routing are not touched) = 0x15; GRF_GPIO1D_PULL bit 7 (GPIO1_D7 is not bonded on LFBGA121 per datasheet V1.8). Both are reset to their TRM reset values right after the boot report |
| A6 | Backlight polarity | high = lit (spec assumption, DI-6 open). If the screen stays dark but the UART runs, polarity is inverted: flip `active` for `backlight` in boards/ap30/board.toml |
| A7 | Pin mux of the pins T0 drives | GPIO2_A4 (backlight), A5 (Power), A7 (BT power) set to GPIO (TRM value 0); GPIO2_A6 (POWERHOLD) mux not touched, DR/DDR re-asserted high/output |
| A8 | SAR-ADC conversion | TRM layout (bits 2:0 channel, 3 power-up, 4 start): power down with channel selected, then power-up + start, wait, poll STAS with a 1 ms timeout; 10 consecutive timeouts disable the keys (reported) |
| A9 | Interrupts | none: PRIMASK stays set for the whole run, everything is polled. SHCSR is cleared at entry, so every fault escalates to HardFault, handled by one handler |
| A10 | Fault on a probe read (gated RAM, boot ROM, alias) | `probe_read` is one 16-bit LDR; the fault handler recognises its PC, returns 0xFA17FA17 and skips it. Any other fault is recorded in PMU-SRAM, printed (raw UART), then a fast blink; Power 2 s still powers off |
| A11 | PMU-SRAM clock gates at entry | read the block only if `pmu_ram` interface + bank 0 gates are open; otherwise report `PERSIST_READABLE_AT_ENTRY=0` and ungate before writing |
| A12 | Boot ROM word 0x8C | read only when `hclk_bootrom` is ungated and the ROM is out of reset, through `probe_read` |
| A13 | Optional 16 KiB ROM dump | on key Start, UART only (option `t0.rom_dump`, default on). It is vendor code: the capture belongs under ap30-re `backups/`, never in git |
| A14 | SysTick measurement window | 50 ms against TIMER ch1 (fits the 24-bit counter up to ~330 MHz; wraps are counted anyway) |
| A15 | TIMER ch1 reads (counter clock asynchronous to the bus) | two consecutive reads must be within 4096 ticks, else retry |
| A16 | Watchdog period in action B | TORR = 8 (2^24 pclk, ~0.7 s at 24 MHz, longer at slower pclk), kicked after every phase |
| A17 | UART not clocked or stuck | console disabled if UART1 gates/reset are not as the loader leaves them, or after 500 ms without FIFO progress; blink codes still work |
| A18 | `--forbid-storage` check | scans word-aligned words of section 0 code for 0x60020000-0x6003FFFF; with `--elf` (as `make` runs it) only words inside `$d` literal/rodata ranges count, so instruction pairs that happen to look like an address are not false alarms; without the ELF a hit is a note. MOVW/MOVT-built addresses are not detected (none in T0: no storage code is compiled in) |

## Expected first-boot results (from the spec, to compare)
CPUID part 0xC23; ICTR = 1, 41 implemented lines; IPR = 0xF8; MPU_TYPE 0 or 0x800; REG3 low
half 0x18DF; PLL 48 MHz, APB /2; ROM word 0 = 0x30.
