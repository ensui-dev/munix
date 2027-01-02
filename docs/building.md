<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Building MUNIX

How to write a firmware of your own: [new-firmware.md](new-firmware.md).

## Requirements
* `arm-none-eabi-gcc` (tested with 16.2, and with the 13.2 of Ubuntu 24.04), GNU make.
* Python >= 3.11 (standard library only: `tomllib`, `unittest`).
* To run images without a device: ap30emu v0.4.0 or later. Older versions don't know a register that MUNIX clears at every start, and
  restart the image over and over.

## Commands
| Command | Result |
|---|---|
| `make` | builds the default product `tests/images/t0/image.toml` into `build/t0/` |
| `make PRODUCT=<path>/image.toml` | builds another product |
| `make SPARE=256 …` | fails if fewer than 256 bytes of the code's room are left. GitHub builds like this: compilers differ by about 1 KB for the player |
| `make test` | host unit tests (`tools/tests/`, `builder/tests/`) |
| `make check-fwtool FWTOOL=<path>/fwtool.py` | optional black-box cross-check with an external RKnanoFW parser |
| `make clean` | removes `build/` |

For reproducible header dates set `SOURCE_DATE_EPOCH` (otherwise the image header carries
today's date; the boot loader ignores it).

## What happens
```
products/…/image.toml ─┐
boards/<b>/board.toml ─┤
soc/<s>/soc.toml ──────┼─ tools/gen.py ──> build/<p>/gen/{config.h, image.ld, sources.mk,
*/component.toml ──────┤  (resource and            memory.txt, licences.txt}
third_party/APPROVED ──┤   provenance checks)      build/<p>/NOTICE.generated
NOTICE ────────────────┘
third_party/<n>/ + patches/ ── gen.py --apply-vendor ──> build/<p>/vendor/<n>/
sources (from components) ── arm-none-eabi-gcc ──> build/<p>/<p>.elf (+ .map, .lst)
<p>.map ── tools/linkcheck.py (post-link provenance check)
<p>.elf ── tools/mkimage.py build ──> build/<p>/<IMAGE>.IMG ── mkimage.py info (pre-flight)
```
With another compiler or other flags everything is compiled again (`build/<p>/compiler.txt`).
Compiler flags: `-mcpu=cortex-m3 -mthumb -Os -ffreestanding -nostdlib -fno-delete-null-pointer-checks
-freorder-blocks-algorithm=stc`, `-Wall -Wextra -Werror`, garbage-collected sections; linked with `-nostdlib -nostartfiles` and **no libraries at all**: no libgcc, no libc. The
few helpers the compiler may call (`memset`, `memcpy`, `__aeabi_uldivmod`) are our own, in
`soc/rknanod/src/` (D-012: kernel-side code is 100 % our own).

### One object for what is always there
Each C file is compiled alone, so the compiler can't see that a function has one caller, or that two files hold the same one.
With `[product] joined = ["<part>", …]` the C files below `services/` and `products/` of those parts, and of everything they
require, are compiled together as well, into one object, `build/<p>/joined/joined.o`. The player gets 2.7 KB smaller.
* **Name only parts that the firmware always has.** The object then comes out with the same code whatever else is chosen, and it
  can be linked like any other, without a compiler. It holds no data of the compiler's own.
* The kernel and the hardware's parts aren't in it: they hold code that has to stay as it is written.
* `tools/joined.py` finds the names that somebody outside uses by looking through the sources. The build stops when another object
  asks for a name that it missed, weakly too, or brings one of its own by that name.
* Each file is still compiled alone first, with all warnings. The names of the group's own functions can change in the list
  (`.lst`), such as `entry.lto_priv.0`.

## Manifests
* **`soc/<soc>/soc.toml`**: IRQ line count, RAM blocks, the **loader-owned RAM**
  (0x0304A000-0x0304FFFF and 0x03088000-0x0308FFFF) and forbidden ranges, the fixed image
  layout (code at 0x03050000, data starting with the vector table at 0x03004000), DMA
  controllers.
* **`boards/<board>/board.toml`**: bonded pins, **never-touch pins** (GPIO0_14, GPIO1_0 on the
  AP30), board pin roles (`powerhold`, `backlight`, …), ADC channels, key ladder.
* **`component.toml`** (one per directory): name, layer, `origin` (`"own"` or
  `"third-party"`), SPDX licence, sources, include dirs, `requires`/`provides`, board roles it `uses` (exclusive) or
  `parks` (board components only: put in a safe state at start, before their user runs), raw `[[pin]]`, `[[irq]]`,
  `[[dma]]` claims, `[[buffer]]` placements (`load = false` = NOLOAD), typed `[options.*]`.
  An option with `test_only = true` can only be on in an image of `tests/` that says `[product] test = true`.
  Optional `helper = true`: of no use by itself (e.g. shared memory for others); the builder leaves it out together with
  the last part that requires it. A product's own list stays as it is written.
  Optional `[about]`: `title` (at most 40 characters) and `text`, one or two plain sentences on what somebody gets or
  loses with it, for people who choose parts; nothing of it goes into the image.
  Optional `[without]`: what a product changes besides its component list when it leaves this component out:
  `stored`, files of the image's store that nobody reads then, and `ui`, `[ui]` keys. The builder ([builder.md](builder.md)) applies it.
  Optional `[in_app]`: the `sources` and `include` an app gets that names this part. Optional `[on_pc]`: those a test on the PC
  gets ([tools/host_test.py](../tools/host_test.py)). Without them it is all of the part's.
  Optional `fast`: those of its sources that an app with `lto = true` compiles with all
  the compiler's passes for speed. The rest of that app goes without those that make code larger (`APP_ROOM` in the Makefile).
  An **app** (`layer = "app"`) names whole parts in `[app] parts = ["ui/core", …]`, by folder. The SDK's start and memory
  functions and its linker script come by themselves.
  A **piece** (`[piece]` with `name` and `entries`, its functions; layer `service`, C files only) is code of the system that is needed now
  and then: it is kept in the resource store ([[resource]] `piece = "<name>"`) and read into lent memory with `piece_load()`
  (`munix/piece.h`). Its headers are there for everybody, its functions aren't in the image. It has no variables and calls nothing by name that isn't its own, and the build
  stops when it does (`tools/mkpiece.py`). What the compiler calls by itself (`memcpy`, 64-bit division) comes with each piece: the `helpers` among the
  `sources` of the chip's start.
  A **core-B component** (`core = "b"`, layer `coreb-exec`, `ldscript = "<file>"`) is compiled
  with `-DMUNIX_CORE_B` and linked into its own ELF (`build/<product>/coreb/coreb_exec.elf`,
  same post-link check). Its binary `coreb_exec.bin` is embedded in the core-A image by an
  `.incbin` (`soc/rknanod/coreb/exec_blob.S`). Pin, IRQ, DMA, buffer and option claims are
  not supported for core B yet.
* **product `image.toml`**: board, component list, output image name, mkimage flags,
  option overrides (`"t0.loader_reboot" = true`), optional shrinking of `[image]` limits. An option is a `bool`, an
  `int` or a `str`; a `str` may have a `pattern`, and `form` says it in words for the message when a value doesn't fit.
  `[product] title` is the firmware's own name as its screens write it (up to 15 characters; `MUNIX_PRODUCT_TITLE`), and
  `version` its version: MUNIX and `kernel/VERSION` are the kernel's.
  A product with a `first_stage` may also start its code higher (`code_base`, 256-byte aligned): `mkimage.py`
  writes the address into reserved word 7 of the main image's vector table, where the first stage reads it.
  `munix = "<version>"` is the oldest MUNIX it works with, and `main = "<part>"` the part that is its own program: the build
  stops when either isn't so.
  `[product] joined = ["<part>", …]`: see [One object for what is always there](#one-object-for-what-is-always-there).
  The room below goes to a NOLOAD buffer marked `across = true`, which may run on into the next memory.
  `[product] variant_of = "<another image.toml>"` makes a second image out of the same firmware, such as one with more languages: the file says only
  what is different. Its components and `[[resource]]` entries are added to the other's; anything else it states is added or takes the place of the other's. It
  needs a folder, a `name` and an `image` of its own, should say what it is in `variation = "Japanese"` (as `title`; Settings > About can show it), and can't be made from another variant. Nothing can be taken away: start from the smaller one.
  Two variants of the same image that need the same part name it by the same folder, so that the builder can put both into one image.
  A helper that only the variant's parts need belongs in the variant's list too: in the other's, that image's notices would name a part it doesn't use.

## A firmware in its own folder
[new-firmware.md](new-firmware.md) says how to make one. For the build there are then two folders: the firmware's, where make
runs, and MUNIX's (`$(M)` in the Makefile). Every name in what `gen.py` writes is the same as it would be in MUNIX's own folder:
`kernel/…` and never `munix/kernel/…`. So the same parts give the same image wherever they lie, except for the firmware's name in
its header. Make looks for a name in the firmware's folder first and then in MUNIX's. A data file that a manifest names, such as a
font's drawing, is looked up the same way; when both have it, the firmware's is taken and the build says so.

## The folder on the card
A firmware keeps its fonts, themes, apps and the library's index in one folder in the root of the card and of the internal
volume. It is hidden (its name starts with a dot, and it has the hidden attribute for Windows), so nobody comes into it
by accident, and a visible folder of the same name is somebody's own. The name is `.munix`; a firmware chooses another in
its `image.toml`:
```toml
[options]
"storage.folder" = ".myplayer"      # a dot and 1 to 12 small letters, digits, _ or -
```
Firmwares with the same name share the folder: the fonts are there once, and a card's index is not made again. With a
name of its own a firmware has its own. After a change the old folder stays on the card, unused. In code it is `FS_HOME`
([munix/fs.h](../services/storage/include/munix/fs.h)); don't write the name out.

## Checks done by `gen.py` (build fails on any)
* a pin claimed twice (by two components, or a component and a board role), a pin that is
  never-touch, unbonded on the package, or badly named; a board pin with two roles;
* a board role used by two components, or an unknown role;
* an IRQ line claimed twice or out of range; a DMA channel or request claimed twice, out
  of range, or on an unknown controller;
* a loaded image range or loaded buffer overlapping loader-owned RAM; a product trying to
  raise `data_limit`/`code_limit`; any buffer in a forbidden range, outside its region,
  overlapping another buffer or the image ranges; a region over budget;
* a missing provider, an unknown option override, a component without licence;
* any provenance or licence violation (next section).

## Provenance and licences (D-003, D-003a, D-012, D-013)
Layers are `hal`, `kernel`, `soc-driver`, `device-driver`, `board`, `service`, `coreb-exec`,
`app-runtime`, `test`, `product` (**kernel side**: linked into a device image or the core-B executive),
`codec-module`, `dsp-module` (built and loaded separately), `app`, `sdk`, `data` (a file in the image's store, never code). The classes and the licence matrix
are one table each in `tools/gen.py` (`LAYER_CLASS`, `LICENCE_MATRIX`).

| Layer class | own code | third-party code |
|---|---|---|
| kernel side | GPL-2.0-only | MIT, BSD-2-Clause, BSD-3-Clause, ISC, Zlib, 0BSD, MIT-0 |
| codec-module, app | GPL-2.0-only, Apache-2.0 or MIT | the above + Apache-2.0, GPL-2.0-only, GPL-2.0-or-later, GPL-3.0-*, LGPL-2.1-*, LGPL-3.0-* |
| sdk | MIT | MIT |
| data | GPL-2.0-only or MIT | the permissive ones + CC-BY-SA-4.0 |

Own code is GPL-2.0-only with the MUNIX module exception (D-003, `COPYING`). Kernel-side
third-party code must be permissive and GPL-2.0-compatible: third-party GPL code would not
carry our exception. **Per-unit compatibility:** all kernel-side components form one unit
(the kernel image); a module or app is its own unit, or the one named by `unit = "<name>"`
in its manifest. A unit must not mix GPL-2.0-only with Apache-2.0, GPL-3.0-* or LGPL-3.0-*.
The deprecated id `GPL-2.0` is rejected everywhere; unknown SPDX ids are rejected; `A OR B` picks the first allowed alternative (shown in `licences.txt`), `A AND B`
needs both; parentheses and `WITH` are not supported.

**Data (D-053):** a component of the layer `data` only has `[[generated]]` rules, whose files the product names as
`[[resource]]`: each is a file of its own in the image's store, read when it's needed. It has no sources, includes or
claims on the hardware, is in no linked unit, and no other component's rule may read its folder. That is why a licence
for texts and tables, CC BY-SA, is allowed there and nowhere else. What isn't checked: a source that pulls the made file
in by itself (`.incbin`). Data that the product doesn't store is refused, so `NOTICE.generated` never names it for nothing.

A third-party component also declares `upstream` (URL), `version` (tag or commit),
`licence`, `decision` (e.g. `"D-013"`), `tests` (repo path of the test-evidence notes) and
`vendor_dir` (`third_party/<name>`). `gen.py` then requires:
* an entry for it in **`third_party/APPROVED.toml`** with the same `decision` and `version`,
  its layer in `layers`, and `sha256` equal to the hash of the vendored tree. For a kernel-side
  layer this entry *is* the D-012 exception; without it the build fails;
* all its sources and include dirs inside `vendor_dir`; own components have none inside
  `third_party/`;
* the test-evidence notes file to exist.

**Tree hash** (`python3 -I tools/gen.py --hash-vendor third_party/<name>`): sha256 over the
magic `munix-vendor-tree-v1\0`, then for each regular file in byte order of its relative
POSIX path: `path NUL length NUL contents`. Modes, mtimes and walk order do not matter;
symlinks are errors. The only exclusions are the shell-style patterns in an optional
`third_party/<name>/.vendorignore` (`*` also matches `/`; a pattern matching a directory
excludes everything below it); `.vendorignore` itself and `patches/` are always hashed.

**Local changes** live only as a patch series in `third_party/<name>/patches/*.patch`
(`patch -p1`, applied in name order). The build copies the tree to `build/<p>/vendor/<name>/`,
applies the series there and compiles from the copy; editing the vendored files in place
changes the hash and fails the build.

**SDK purity (D-003a):** an `sdk` component may not have an include dir inside a non-MIT
component, `requires` something a non-MIT component provides, or `#include` a header that
resolves into a non-MIT component, `arch/armv7m/include` or the generated `config.h`.

**Notices** (for a firmware outside MUNIX see [new-firmware.md](new-firmware.md), "Whose work it is")**:** `licences.txt` lists every component with origin, layer, licence and provenance;
`build/<p>/NOTICE.generated` holds the own copyright and, per third-party component, upstream,
version, licence, patch count and its upstream `NOTICE` verbatim. The build also fails if the
repo `NOTICE` lacks the own copyright line or the full name of a licence used by an own
component.

## Check done by `tools/linkcheck.py` (after every link)
Every input named in the GNU ld map (archive members, `LOAD` lines, input sections) must be
one of the objects built from declared component sources. An archive (libgcc, libc, …), a
startup file (`crt0.o`) or any other object fails the build and the ELF is deleted. Only ld's
own `linker stubs` are allowed.

## Checks done by `mkimage.py info` (also run at the end of `build`)
* magic `RKnanoFW` at +0x1F8; `header.size` 8 KiB aligned; header copy at `header.size`
  byte-identical; file length = `((size + 0x104000) & ~0xFFFFF) + 4`; RKCRC32 correct;
  image no larger than one 28 MiB slot;
* stage group count ≥ 4, stage[3] inside the body; stage3 with ≥ 3 records; every record's
  file range inside stage3;
* every loaded byte (code, data, zeroed bss of records 0-2) inside one RAM block and
  **outside the loader-owned RAM**; no two loaded ranges overlap;
* section 0 code at 0x03050000 (a main image behind a first stage: where its vector word 7
  says), section 0 data at 0x03004000 = vector table; initial SP
  8-byte aligned inside RAM; reset vector odd (Thumb) and inside section 0 code;
* with `--forbid-storage`: no SD/eMMC controller base address (0x60020000-0x6003FFFF) as a
  literal-pool or rodata word in section 0 code. Exact when `--elf` is given (the ELF's `$d`
  mapping symbols separate literal data from instructions; `make` does this); without the
  ELF, word-aligned hits are only reported as a heuristic note. MOVW/MOVT-built addresses
  are not detected.
