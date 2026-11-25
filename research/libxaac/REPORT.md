<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) the MUNIX contributors -->
# libxaac on core B: feasibility study

Question (decision D-013, option G): can **libxaac** (Ittiam / AOSP, Apache-2.0) serve as the interim AAC decoder in
a MUNIX core-B codec module (Cortex-M3, Thumb-2, no FPU, a few hundred KiB of HIGHRAM), until our own decoder exists?
Study 2026-11-24, measurements re-run 2026-11-25. **Measured** values come from the builds in this directory.
**Estimates** are marked as such and stay estimates until the patch series exists and runs on the device.

## Summary

| Item | Value | Kind |
|---|---|---|
| Full decoder as shipped (all profiles, DRC, MPEG-H/USAC paths), code + tables | **1,058,045 B** (text 449,748 + rodata 561,576 + data/bss 496) | measured |
| Per-instance RAM as shipped (sum of its own allocations) | **12,822,451 B** (12.2 MiB) | measured (compile-time constants) |
| AAC-LC only, upstream sources **unmodified**, `-Os` | **131,492 B** code + tables (text 70,332 + rodata 61,160), data/bss 268 B | measured |
| Same at `-O2` | 221,716 B code + tables (text 159,996 + rodata 61,720) | measured |
| faad2 2.11.4, LC only, fixed point, `-Os` (comparison) | 53,916 B code + tables (text 21,560 + rodata 32,356), data/bss 1,812 B | measured |
| AAC-LC after the planned patch series | ~60-68 KB code + tables, ~45-55 KB RAM | **estimate** |
| CPU for AAC-LC 44.1 kHz stereo on core B | ~12-20 MHz typical | **estimate** |

**Verdict:** feasible as an interim module, but **not as shipped**. Unmodified, even the LC-only build is 2.4× faad2's
size and the stock memory model asks for ~12 MiB. It fits the module budget only after the patch series (strip non-LC
state and tables, size the buffers for LC stereo, remove the float paths). The result would be a "wide" module
occupying both slots. faad2 stays the fallback (D-013): smaller out of the box, but GPL-2.0-or-later.

## Method

* Upstream: `third_party/libxaac/upstream`, tag `v0.1.14`, commit `2fbadd57`, vendored unmodified (tree checksum
  and licence review in `third_party/libxaac/UPSTREAM.md`).
* Toolchain flags (`Makefile`): `arm-none-eabi-gcc -mcpu=cortex-m3 -mthumb -mfloat-abi=soft -Os` (or `-O2`),
  `-ffunction-sections -fdata-sections`, `--gc-sections`, linked at core B's code address (`drv/core_b.ld`). The
  generic C paths are used (no armv7 / NEON assembly).
* **Nothing from upstream is executed.** The link test keeps the decode path alive with a minimal caller
  (`drv/lc_driver.c`: size query, memtabs, init, execute) and stubs everything outside the LC object set
  (`lc_objs.txt`, `tools/mkstubs.py`). RAM figures come from `probe/*.c`: they include the upstream sizing code, are
  compiled for the target ABI, and every term folds to a constant that is read from the generated assembly.

## Code size by part (unmodified, `-Os`)

From `build/sizes.tsv` (per object, before linking):

| Group | Objects | text | rodata | Note |
|---|---|---|---|---|
| LC core | 25 | 77,018 | 252 | bitstream, Huffman, spectrum, TNS, PNS / joint stereo, IMDCT, overlap-add, API |
| LC tables (ROM objects) | 4 | 0 | 154,676 | shared with SBR / USAC; LC uses only part of them (see the link result) |
| Error concealment | 2 | 2,054 | 112 | frame repeat / fade for corrupt frames |
| SBR / PS (HE-AAC v1/v2) | 14 | 65,262 | 40,904 | not needed for LC |
| All objects | 148 | 492,324 | 603,228 | the full decoder before `--gc-sections` |

After linking the LC set, `--gc-sections` keeps 61,160 B of tables. The largest LC pieces: IMDCT 17.8 KB of code,
the API layer 14.9 KB, the AAC table object 53 KB.

**Floating point:** the LC path is fixed point except for a few soft-float calls in the API layer (`api.o`: float
multiply, divide, compares, int↔float conversions) and one multiply in `basic_ops.o`; on core B each would be a
library call. DRC and the USAC eSBR FFT use float heavily (DRC also double), so they are excluded from the LC build.

## RAM (as shipped)

Largest terms of the per-instance allocation (compile-time constants for the target ABI):

| Term | Bytes | Needed for LC stereo? |
|---|---|---|
| MPS (MPEG Surround) persistent state | 3,435,928 | no |
| Persistent buffers, 2 channels | 3,425,136 | partly (overlap, channel info) |
| Decoder state struct | 2,279,256 | partly |
| API struct | 1,807,544 | partly |
| Decoder data struct (USAC data inside: 1,068,352) | 1,168,568 | mostly no |
| Scratch (largest case; LC base scratch is 16,384) | 599,512 | 16 KB + small extras |
| Output buffer | 98,304 | sized for 7.1 / 2048; LC stereo needs ~8 KB |
| Input buffer | 8,203 | yes |

For LC stereo the real working set is small: overlap buffers 16,384 B, channel info ~9 KB per channel, base scratch
16 KB, input ~8 KB, output ~8 KB. That is the basis of the ~45-55 KB estimate. Getting there means changing the
structure definitions so that the non-LC members disappear (patch series), not just choosing smaller allocations.

## The patch series (planned, not written)

All changes go into `third_party/libxaac/patches/` as a recorded series on top of the pinned upstream (D-012 / D-013
rules). In outline:

1. **LC-only build switch:** compile out SBR, PS, USAC, MPS, DRC, LD / ELD and the multichannel paths.
2. **Structures:** remove the non-LC members, size the arrays for 2 channels and 1024-sample frames.
3. **Tables:** keep only the LC tables, in flash-friendly `const` sections the module loader can place.
4. **Buffers:** output and scratch sized for LC stereo; caller-provided memory from the module's data slot.
5. **No floating point:** replace the few float operations in the API layer with fixed point.
6. **Core-B glue:** the module ABI (M3) and the file-service interface instead of the upstream memtab and I/O model.

Each step is checked against upstream behaviour with the conformance vectors (bit-exact or within the standard's
tolerance), plus our own tests and parser fuzzing (D-013 test bar), and timed on the device after M8 (first playback).

## Comparison with faad2

faad2 (fixed point, LC only, SBR disabled, same flags) is **53,916 B** of code and tables without any patching, less
than half of unmodified libxaac LC. It is GPL-2.0-or-later, so it can only be a separately built module, shipped with
source (D-003, licence matrix in `tools/gen.py`). Its build stays in `research/faad2-size/` and is never committed.

## Conclusions for D-013

* libxaac is usable as the interim AAC decoder **only with the patch series**; the decision stands with that
  condition.
* faad2 remains the fallback if the patched libxaac misses the slot budget or the CPU budget on the device.
* Before any public release with AAC: check the patent status of AAC-LC / HE-AAC [?] (D-013).

## Reproduce

```sh
cd research/libxaac
make objs sizes          # per-object table -> build/sizes.tsv
make link                # LC-only link at -Os -> build/lc.elf, build/lc.map
make link B=build-O2 OPT=-O2
make full                # full decoder -> build/full.elf
arm-none-eabi-size -A build/lc.elf
```

RAM terms: compile `probe/probe_api.c`, `probe_sbr.c` and `probe_sub.c` with the `Makefile` flags plus `-O2 -S` and read
each `probe_*` function's return constant from the assembly.
