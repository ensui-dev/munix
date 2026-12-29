<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) the MUNIX contributors -->
# sdk/

The MUNIX app SDK (milestone **M10**; specs architecture.md § 5). Everything under `sdk/` is **MIT-licensed** so
that apps of any licence can use it; files here never include GPL-2.0-only kernel or generated headers.

| Part | What |
|---|---|
| `include/munix/sysno.h` | syscall numbers, app ABI 1.4 (append-only) |
| `include/munix/sys.h` | libsys: inline `SVC #0` wrappers (exit, yield, sleep, time, wait, IPC call, log, memory) |
| `include/munix/app.h` | the start block `app_main()` gets, capability slots, display and input protocols |
| `include/munix/svc_*.h` | the services an app may be given (ABI 1.3): player, browser, settings and others |
| `include/munix/mapp.h` | the `.mapp` container (header, relocation words) |
| `src/crt0.c` | `_start`: calls `app_main()`, exits with its return value |
| `src/libc.c` | memset, memcpy, memmove, memcmp (what the compiler may call by itself) |
| `app.ld` | link script: code + read-only data at 0, data + bss at 0x40000000 |
| `tools/mkapp.py` | app ELF (linked with `--emit-relocs`) → `.mapp` |

An app is a component with `layer = "app"` and an `[app]` table (see `apps/hello/component.toml`); listed in a
product, it is built to `build/<product>/apps/<file>.mapp`. Copy that to `.munix/apps/` on the microSD (a hidden folder). Apps link no C
library and no libgcc: no 64-bit division (use `sys_time_ms()`), no floating point helpers.

**Memory that goes back (ABI 1.4).** With `pool = true` in its `[app]` table an app starts with what it declares and no more. It
gets the rest in pieces with `sys_mem_get()`, gives them back with `sys_mem_put()`, and hears by `APP_EV_MEMORY` when somebody
else needs room; `sys_mem_info()` says how much. A piece can be refused at any time, and a firmware may have none to give, so keep
in it only what the app can do without or make again: caches, decoded pictures. Ask for a piece that goes back soon with
`SYS_MEM_BRIEF`: it comes from the other end, so pieces kept longer lie together and what is free stays in one piece. `apps/memory` shows all of it. An app without
`pool` has the rest as its heap, as before.
