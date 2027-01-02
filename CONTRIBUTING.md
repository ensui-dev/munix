<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Contributing to MUNIX

Contributions are welcome: code, tests, documentation, measurements, translations of a page into plainer words, bug reports. You don't need
to know embedded development to start, and for much of it you don't need a player.

* Conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md). Security problems: [SECURITY.md](SECURITY.md), not a public issue if you're unsure.
* Questions: open an issue. A question that the documentation should have answered is a bug in the documentation.

## Where to start
| You have | You could |
|---|---|
| a computer | fix a bug from [docs/bugs.md](docs/bugs.md) that is open; improve a page you stumbled over; add a case to a test in `tests/host/`; write an app |
| a computer and [ap30emu](https://github.com/ensui-dev/ap30emu) | try the player with damaged or unusual cards, report what goes wrong, with the input file |
| an AP30 | run a test image and send its log: [docs/device_queue.md](docs/device_queue.md) says which ones are waiting |
| another board with an RKNanoD | tell us about it in an issue first: [docs/new-firmware.md](docs/new-firmware.md) shows what a firmware needs |

Issues labelled `good first issue` are small and described in full. For anything bigger than a bug fix, **open an issue before you write
the code**: memory is scarce here, and it's a pity to turn down finished work for its size.

## Your first change
1. Fork the repository and make a branch.
2. Install what [docs/building.md](docs/building.md) lists. Linux is what we use; the automatic check runs on Ubuntu 24.04.
3. `make test` runs the tests on your computer, `make` builds an image. Both must work before you change anything.
4. Make the change, with a test that fails without it. A bug fix for a file format or a parser needs the input that showed it.
5. Try it in ap30emu if it changes what an image does.
6. `git commit -s` and open a pull request. Say what was wrong or missing, what you did, and how you tested it.

Installing an image on a player is at your own risk. Read [docs/t0.md](docs/t0.md) first and have a way back.

## What a pull request needs
* One subject. Unrelated clean-ups go into their own.
* `make test` passes, and every image still builds: the automatic check does both, with warnings as errors.
* What it costs, in bytes of the image and of memory, if it's part of the kernel, a driver or a service.
* A source for every hardware fact: a chapter of a manual, or a measurement with the log.
* The pages it makes wrong are corrected in the same pull request.
* No firmware images, flash dumps, music, serial numbers or other personal data, in the code, the logs or the text.

**A change that wasn't tried on a player is fine.** Say so. We run what needs a device before it goes into a release.

What happens next: somebody reads it, asks or suggests changes, and merges it or says why not. This is done in spare time. If you've heard
nothing for two weeks, a reminder in the pull request is welcome. Your name stays on your commits.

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
Start every new file with one of these, in the comment syntax of the file:
```
SPDX-License-Identifier: GPL-2.0-only   (kernel, SoC, drivers, boards, services, products, tools, tests, docs)
SPDX-License-Identifier: MIT            (sdk/, apps/, and the parts of ui/ an app builds on)
Copyright (c) the MUNIX contributors
```
A new file takes the licence of the files beside it. GPL-2.0-only files are covered by the MUNIX module and
application exception (COPYING); by contributing to them you agree that your contribution is
covered by it too. SDK files must not include GPL kernel headers.

## Version numbers
MUNIX and everything built on it should use [SemVer](https://semver.org), and a third number that isn't there counts as 0. How a
version is written, and what the build refuses: [new-firmware.md](docs/new-firmware.md#version-numbers).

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

Third-party data (a dictionary's readings, say) is a component of the layer `data`: a file of its own in the image, never
compiled or linked. Only there CC BY-SA 4.0 is allowed too. It needs the same entry in `third_party/APPROVED.toml`, a
`NOTICE` with the credit its makers ask for, and an `UPSTREAM.md` that says what was changed and how to bring it up to date.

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
* Never drive GPIO0_14 (USB switch) or GPIO1_0 (its role isn't settled; the charger may depend on it); never make D-pad Right
  a boot-time action key (it is the loader key).
