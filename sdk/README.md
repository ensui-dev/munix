<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) the MUNIX contributors -->
# sdk/

The MUNIX app SDK (milestone **M10**; specs architecture.md § 5). Everything under `sdk/` is **MIT-licensed** so
that apps of any licence can use it; files here never include GPL-2.0-only kernel or generated headers.

| Part | What |
|---|---|
| `include/munix/sysno.h` | syscall numbers, app ABI 1.5 (append-only) |
| `include/munix/sys.h` | libsys: inline `SVC #0` wrappers (exit, yield, sleep, time, wait, IPC call, log, memory) |
| `include/munix/app.h` | the start block `app_main()` gets, capability slots, display and input protocols |
| `include/munix/svc_*.h` | the services an app may be given (ABI 1.3): player, browser, settings and others |
| `include/munix/mapp.h` | the `.mapp` container (header, relocation words) |
| `src/crt0.c` | `_start`: calls `app_main()`, exits with its return value |
| `src/libc.c` | memset, memcpy, memmove, memcmp (what the compiler may call by itself) |
| `app.ld` | link script: code + read-only data at 0, data + bss at 0x40000000 |
| `tools/mkapp.py` | app ELF (linked with `--emit-relocs`) → `.mapp` |

An app is a component with `layer = "app"` and an `[app]` table (see `apps/hello/component.toml`). It lists its own files only; the
start code and the linker script come by themselves, and `parts = ["ui/core", …]` adds whole parts of MUNIX or of your firmware.
Listed in a
product, it is built to `build/<product>/apps/<file>.mapp`. Copy that to the microSD, to the top or into any folder there. Apps link no C
library and no libgcc: no 64-bit division (use `sys_time_ms()`), no floating point helpers.

**Its version.** `version = "1.2.0"` in `[app]`: [SemVer](https://semver.org) is recommended, a third number that isn't there is 0, and
dates and large numbers are fine. The whole rule is in [new-firmware.md](../docs/new-firmware.md#version-numbers). Files made before
MUNIX kept versions as text (container version 1) have to be built again.

**Apps from a card: checked, or in the VM.** This chip has no memory protection unit. A firmware therefore starts an app from
a card only if it can't leave its own memory, in one of two ways:

| `[app]` | What it is | Speed |
|---|---|---|
| `confined = true` | native code that keeps to its own memory by construction. The kernel reads all of it before every start and refuses what doesn't | its own work takes about one and a half times as long as plain native code |
| `vm = "wasm"` | a WebAssembly module in the VM app | its own work takes about 75 times as long as plain native code ([T47](../docs/t47.md), on the AP30); enough for a game like Snake |

Plain native apps are for those built into an image, and for test images. Whoever builds the image trusts them.

A confined app is ordinary C against the same `munix/app.h`; `apps/snake_safe` is Snake's own source. What differs:

* It has two windows, one for code and one for data and its stack: 32 KiB each, or 4, 8, 16, 32 or 64 with `code_kib` and
  `data_kib`. Smaller ones find a place more easily.
* The code comes out larger, often twice the size or more.
* No assembly of its own, no `pool`, no `vm`, no `service`, no linker script. As everywhere in the SDK no libgcc, so no
  64-bit division.
* A wrong pointer doesn't crash it: the address is folded back into the app's own data. It then reads or spoils its own memory.
* The tool (`sdk/tools/confine.py`) isn't trusted. A mistake there gives an app that is refused or works wrongly, not one that
  gets out.

What the check doesn't do: it says nothing about what an app shows. An app can draw a screen that looks like the system's. What
tells them apart is the Function key: the firmware takes it before any app from a card sees it, and ends the app, also one that hangs.

**Something to keep (ABI 1.5).** With `"data"` among its `perms` an app keeps one record of up to 4,096 bytes on the card: `app_data_load()` at
the start, `app_data_save()` when something worth keeping has happened (`munix/svc_data.h`). The record belongs to the app's `id` and to this
very file: another file with the same `id`, a newer version too, gets `APP_DATA_EOTHER` until the firmware has asked the user, which none does
yet. A power cut leaves the old record or the new one. While music plays, a record of up to 1,024 bytes waits in memory until it pauses (`APP_DATA_HELD`), a
larger one is refused (`APP_DATA_ELATER`). Saving can fail at any time: no card, a full one, a card
that wasn't ejected from a computer. So an app goes on without, and tries again at the next occasion. `apps/snake` keeps its best score.

**Memory that goes back (ABI 1.4).** With `pool = true` in its `[app]` table an app starts with what it declares and no more. It
gets the rest in pieces with `sys_mem_get()`, gives them back with `sys_mem_put()`, and hears by `APP_EV_MEMORY` when somebody
else needs room; `sys_mem_info()` says how much. A piece can be refused at any time, and a firmware may have none to give, so keep
in it only what the app can do without or make again: caches, decoded pictures. Ask for a piece that goes back soon with
`SYS_MEM_BRIEF`: it comes from the other end, so pieces kept longer lie together and what is free stays in one piece. `apps/memory` shows all of it. An app without
`pool` has the rest as its heap, as before.
