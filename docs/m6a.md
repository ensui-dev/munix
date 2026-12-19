<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M6a: storage, read-only (T4, part 1)

M6a is the first MUNIX image that talks to the flash. It identifies the internal chip and the microSD card,
reads the parts of the flash that loader mode cannot reach, and measures read speed. It answers specs
test_images.md ST-1 (is the internal chip SD or MMC?), ST-3 / AU-A9 (throughput, PIO) and ST-5 (content of
physical sectors 0..0x3F and 0x1C00..0x1FFF). M6b adds the partition map, FAT32 / exFAT and file lists.

## Safety: why it cannot write
* **No write path.** The driver (`soc/rknanod/mshc`) has no write function. Every command passes one encoder that
  accepts only CMD0, 1, 2, 3, 6 (SD only), 7, 8, 9, 10, 12, 13, 16, 17, 18, 55 and ACMD6, 13, 41, 51. Everything else
  is refused and counted (REFUSED on screen; it must stay 0): write (CMD24/25), program CSD (27), write protect
  (28/29), erase (32/33/38), lock (42), CMD56, and SWITCH on an MMC card. The CMD register's write-direction bit
  is never set; the compiler proved it constant-zero on every path.
* **Build check.** `mkimage --storage-in mshc_` fails the build if an SD/eMMC controller address appears outside
  the driver's own `mshc_*` functions, or in initialised data.
* The card is put back into the idle state (CMD0: 1-bit, default speed) at the end. Leave with the 8 s wheel hold
  with the cable in (a power cut), as test_images.md § T4 asks; the loader then finds the card in its power-on
  state.

## What it does (about 30 s, no input needed)
1. Snapshot of the EMMC host as the loader left it (CTRL, CLKDIV, CTYPE, STATUS, ...; page 1).
2. **Internal flash, 400 kHz 1-bit:** CMD0, CMD8, CMD55 probe → SD (ACMD41, CID, RCA, CSD, SCR, SD status) or MMC
   (CMD1, CID, CSD, EXT_CSD read). Content check: `RKnanoFW` in the FW1 header (physical 0x2000) and the IDB magic,
   "NANO" and the system-zone size in IDB copy 0 (physical 64-65).
3. Benchmark at 400 kHz 1-bit, then (SD only) 4-bit 24 MHz, then High Speed 48 MHz: CMD17 mean time, CMD18 of
   8 / 64 / 256 / 1024 sectors (PIO, polled).
4. **ST-5:** CRC32 per 8 sectors of physical 0..0x3F, per 128 sectors of 0x1C00..0x1FFF, zero / FF sector counts.
5. **Integrity:** CRC32 (zlib) of the FW2 slot (physical 0x11000, 0xE000 sectors = 28 MiB) and of our own image
   in FW1 (physical 0x2000, 0x800 sectors).
6. **microSD** (if a card is in): the same identification and benchmark, and its MBR partition table.

## Screen
Pages, Left / Right (or Up / Down) to move: 1 summary and log, 2 internal registers (CID, CSD, decoded MID / OID
/ PNM / PRV / PSN / MDT, SCR, SD status), 3 microSD registers and MBR, 4 ST-5, 5 benchmark internal, 6 benchmark
microSD, 7 CRCs.

## Procedure
1. A microSD card in the slot (any card; nothing on it is written).
2. Loader mode, write M6A to FW1, `rk reset` (as usual).
3. Wait until page 1 says DONE (about 30 s). Photograph all 7 pages (Left / Right).
4. Leave with the 8 s wheel hold, cable in, D-pad Right held → loader mode; restore FW1.

## Pass criteria
* REFUSED 0; no reset (PREV 00).
* Internal flash identified, FW1 HDR OK and IDB MAGIC OK (proves the addressing).
* CRC page: FW2 = the CRC32 of the first 0xE000 sectors of the official image in FW2 (V1.8.3: `9F2ADBFA`); FW1 =
  the CRC32 of the first 1 MiB of M6A.IMG (`CF766295` for the image in this commit).
* A throughput table per mode for the internal flash (and the card).

## If it fails
* **IDENT TIMEOUT / CRC:** the log line shows the command and the raw interrupt status; nothing else is tried on
  that card. Leave with the long press.
* **Watchdog reset (PREV 10):** PH on page 1 says in which step (0x1x internal, 0x2x microSD).

## Emulator pre-check
ap30emu (`--headless --strict --stop-on-reset --microsd`, 40 s): no hardware warning, no reset, all steps done,
63 331 internal and 2 849 card sectors read, nothing written. The emulator's register values and speeds are its
own model. (Since 2026-12-19 its internal flash answers as measured in R1: SD 2.0 standard capacity with byte
addressing, the same OCR, CSD, CID fields and SCR, so page 2 matches the device apart from the serial number; it
was modelled as SDHC with block addressing when this pre-check ran.)

## Runs
### 2026-11-30, R1: pass (`tests/results/2026-11-30-m6a-ap30.toml`)
* Image `8d3d5962…`. REFUSED 0, no reset; FW2 CRC `9F2ADBFA` and FW1 `CF766295` as expected.
* **ST-1:** the internal chip is an **SD 2.0 standard-capacity card (byte addressing)**, 480 MiB, CID PNM "APPSD"
  MID 0xC8; 4-bit and High Speed accepted. The loader drives it at 24 MHz, 1-bit.
* **ST-5:** physical 0..0x3F and 0x1C00..0x1FFF hold only empty sectors (all zero / all 0xFF).
* **ST-3:** PIO reads top out at about 10.6 MB/s (internal) and 8.9 MB/s (microSD) at a 48 MHz core, the same at
  24 and 48 MHz card clock: the CPU is the limit; DMA (M6b) or a faster core will show the card's own limit.

