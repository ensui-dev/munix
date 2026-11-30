<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M6b: storage read-only, part 2: partitions, file systems, DMA (T4)

M6b closes M6 ("file list of the microSD and the user volume on screen; throughput table"). It builds the
internal flash's partition map with the write guard, mounts the internal user volume and the microSD volume
(FAT32 and exFAT), lists their root directories, reads the largest root file through its cluster runs and shows
its CRC32, and compares DMA with PIO reads. Like M6a it **cannot write**: same read-only driver, same allow-list,
same `--storage-in mshc_` build check.

## New parts
* `soc/rknanod/dmac`: peripheral-to-memory transfers (`rk_dma_p2m_start`).
* `soc/rknanod/mshc`: data reads through DMAC1 (host CTRL bit 5, burst 16 words = the FIFO threshold, DMAC1
  request 12 SDMMC / 13 EMMC, LLI chains up to 256 sectors). If a DMA read fails, the image falls back to PIO for
  that card and says so.
* `services/storage`: `part` (the int0 map from IDB copy 0, validated by brick rule 5: magic, "NANO", system zone
  exactly 60 MiB; the write guard; the sd0 MBR / superfloppy map) and `fs` (FAT32 + exFAT read: mount, directory
  listing with long names, cluster runs per file, exFAT NoFatChain). Host-tested with AddressSanitizer:
  `tools/tests/test_storage_host.py` (FAT32 images from mkfs.fat checked by fsck.fat, exFAT images from our own
  generator, a fragmented file on each, an extent limit, a volume behind an MBR, garbage rejected).

## Screen (Left / Right)
1 log; 2 partition map + the write guard's answers for sample ranges (answers only: there is no write path);
3 internal user volume root; 4 microSD root; 5 PIO vs DMA (2 MiB each) and the largest root file (<= 64 MiB) per
volume: name, size, runs, CRC32, read speed.

## Procedure
1. microSD card in (the exFAT card from M6a is fine). Loader mode, write M6B to FW1, `rk reset`.
2. Wait for DONE on page 1 (about 30-60 s, longer with a big file). If the root holds only folders, the file is taken from the first folder. Photograph all 5 pages.
3. Leave with the 8 s wheel hold, cable in, D-pad Right held; restore FW1.
4. On the PC, CRC32 of the microSD file named on page 5:
   `python3 -c "import zlib,sys;print('%08X' % zlib.crc32(open(sys.argv[1],'rb').read()))" FILE`

## Pass criteria
* REFUSED 0, no reset.
* Page 2: map OK (FW1 0x2000, FW2 0x11000, CFG 0x20000, USER 0x84000); the guard denies everything below 0x2000
  (also with UPDATE), the firmware slots without UPDATE, and allows CFG / USER.
* Internal user volume mounted (FAT32) and listed; microSD mounted (exFAT here) and listed.
* The microSD file's CRC32 equals the PC's.
* DMA works (no "DMA FAILED"), with its KB/s next to PIO's.

## Emulator pre-check
Without `--strict` at first: ap30emu did not model the hosts' DMA requests yet (it warned, and the image fell back
to PIO). Everything else passed: map and guard answers, the internal volume (MBR + FAT32) mounted, a FAT32 card from
a host folder listed with long names, a 3 MB file's CRC equal to the host's. The display DMA (M4D) still runs clean
with `--strict` after the DMAC change. Later on 2026-11-30, with ap30emu's model of the hosts' DMA handshake, M6b
runs clean with `--strict`: DONE, no DMA fallback, the file CRC equal to the host's. The emulated DMA rate is about
13-18 % above the device's, because the card model has no read latency between blocks.

## Runs
R1, 2026-11-30, **pass** (`tests/results/2026-11-30-m6b-ap30.toml`). REFUSED 0. Map and every guard answer as
expected. Internal user volume FAT32 (MBR P1 type 0x0B at physical 0x84040, 512 B clusters) mounted, root =
"System Volume Information"; microSD exFAT (256 KiB clusters) mounted, 16 root entries. microSD root text file
(33121 B, name not recorded) CRC32 A96FD3D1 on the player and on the PC. 2 MiB reads: internal PIO 10635 / DMA
19756 KB/s, microSD PIO 8523 / DMA 18929 KB/s.
