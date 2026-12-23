<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Contributing to MUNIX

## Sign your work: Developer Certificate of Origin 1.1
Every commit must carry a `Signed-off-by:` line with your real name or a stable
pseudonym and an e-mail address. It states that you agree to the DCO below. Add it with
```
git commit -s
```
There is no contributor licence agreement.

```
Developer Certificate of Origin
Version 1.1

Copyright (C) 2004, 2006 The Linux Foundation and its contributors.

Everyone is permitted to copy and distribute verbatim copies of this
license document, but changing it is not allowed.


Developer's Certificate of Origin 1.1

By making a contribution to this project, I certify that:

(a) The contribution was created in whole or in part by me and I
    have the right to submit it under the open source license
    indicated in the file; or

(b) The contribution is based upon previous work that, to the best
    of my knowledge, is covered under an appropriate open source
    license and I have the right under that license to submit that
    work with modifications, whether created in whole or in part
    by me, under the same open source license (unless I am
    permitted to submit under a different license), as indicated
    in the file; or

(c) The contribution was provided directly to me by some other
    person who certified (a), (b) or (c) and I have not modified
    it.

(d) I understand and agree that this project and the contribution
    are public and that a record of the contribution (including all
    personal information I submit with it, including my sign-off) is
    maintained indefinitely and may be redistributed consistent with
    this project or the open source license(s) involved.
```

## Licence headers
Start every new file with:
```
SPDX-License-Identifier: GPL-2.0-only   (kernel, SoC, drivers, boards, services, tools, docs)
SPDX-License-Identifier: MIT            (sdk/ only)
Copyright (c) the MUNIX contributors
```
in the comment syntax of the file. GPL-2.0-only files are covered by the MUNIX module and
application exception (COPYING); by contributing to them you agree that your contribution is
covered by it too. SDK files must not include GPL kernel headers.

## Clean-room rules
Do not copy or transliterate code from vendor firmware images, decompilations or the
Rockchip SDK. Work from the specifications, the TRM/datasheets and the Arm architecture
manuals, and cite the source of each hardware fact in a comment.

## Own code by default on the kernel side
Everything linked into the MUNIX image (kernel, SoC layer, drivers, board support, system
services), the core-B executive and the tools are written by MUNIX contributors by default.
Third-party code is allowed there only as an approved exception, when all of these hold:
1. the best solution to the problem is clear;
2. it is a long-term proven, solid open-source project under a permissive licence that can be
   combined with GPL-2.0-only (MIT, BSD, ISC, Zlib; not Apache-2.0, and not GPL code, which
   would not carry the module exception);
3. rigorous, extensive testing shows it doesn't break user space or cause other problems:
   upstream test suite, our unit/integration tests, user-space ABI regression tests, fuzzing for
   anything that parses untrusted input, timing/stack/RAM budgets on the device.

Each exception gets a decision record, and the code is vendored unmodified under
`third_party/<name>/` with its pinned version, licence and checksum (local changes only as
recorded patches). The build enforces this (see [docs/building.md](docs/building.md),
"Provenance and licences"): every `component.toml` states `origin = "own"` or
`"third-party"`; a third-party component also states `upstream`, `version`, `licence`,
`decision`, `tests` and `vendor_dir`, and needs an entry in `third_party/APPROVED.toml`
(decision, version, allowed layers, tree hash from `tools/gen.py --hash-vendor`). Local
changes go into `third_party/<name>/patches/`, never into the vendored files. After linking,
`tools/linkcheck.py` rejects any object or archive that no component built. Without an approved exception: no libgcc/compiler-rt, no libc, no CMSIS, no
code copied from other kernels. Compiler helpers (`memset`, `memcpy`, `__aeabi_uldivmod`, ...)
are our own. Codec modules and apps may use third-party code under their own licences.

## Optimize for the hardware
Everything in MUNIX carries hardware-level cost, not only the hot loops: code, data layouts, generated tables (fonts,
themes), tool output and protocols (decision D-030). On the RKNanoD:
* the image runs from the 1 MiB of SRAM that everything shares, so every byte counts;
* the cores are Cortex-M3s with no FPU and no cache, so cycles per item matter;
* memory order should follow the frame buffer and the DMA (the AP30's frame buffer keeps screen columns contiguous).

Measure the alternatives and take the one that is cheapest on the device. Generate data per board and per product
when that makes it fit the hardware better (e.g. MUNIX Sans: only the sizes a product's themes use, in its board's
frame-buffer order). Say what a change costs in bytes and cycles.

## Safety rules for device code
* Never write to the flash outside an explicit, reviewed updater path; never touch the
  IDB area (physical sectors 0x0000-0x1FFF).
* Never load code or data into the loader-owned RAM (0x0304A000-0x0304FFFF,
  0x03088000-0x0308FFFF); `tools/gen.py` and `tools/mkimage.py` enforce this.
* Never drive GPIO0_14 (USB switch) or GPIO1_0 (charge control); never make D-pad Right
  a boot-time action key (it is the loader key).

## Before sending a change
```
make test && make
```
