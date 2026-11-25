<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# MUNIX

A free, modular nanokernel and firmware for the Rockchip **RKNanoD** (dual Cortex-M3,
1 MiB SRAM). First board: the **Hidizs AP30** music player. The SoC layer is kept apart
from board support, so other RKNanoD boards (next: Snowsky Echo Mini) can follow.

Status: **M0 (build tooling), M1 (T0 test image), M2 (kernel core), M3 (core B: control, rings, executive)**.
T0 and M2 have passed on a device (records in [tests/results/](tests/results/)); M3 has not run on a device yet.
Nothing here plays music yet.

## Layout
```
arch/armv7m/        own ARMv7-M core-register header (no CMSIS); kernel CPU port (BASEPRI, PendSV switch)
soc/rknanod/        SoC layer: register headers (from the TRM), startup, vectors, linker fragment, soc.toml
boards/ap30/        board.toml: pin roles, never-touch pins, key ladder
kernel/             kernel core (M2): tasks, O(1) scheduler, notifications, endpoints with priority
                    inheritance, tickless timers, watchdog check-in (munix/kernel.h, munix/port.h)
soc/rknanod/kport/  RKNanoD kernel port: monotonic clock (TIMER ch1), deadline (TIMER ch0), watchdog
soc/rknanod/coreb/  core-B control from core A (M3): PD_HIGH power, load, start, kill switch, mailbox doorbell
coreb/              core-B executive (runs on core B, own ELF) and the shared protocol (munix/coreb_proto.h:
                    control block, SPSC rings)
sdk/                placeholder, MIT-licensed app SDK (M10)
tools/gen.py        TOML manifests -> config.h, linker script, memory/licence reports, NOTICE (+ conflict and provenance checks)
tools/linkcheck.py  post-link check: every linked input comes from a declared component
third_party/        vendored third-party trees; APPROVED.toml = registry of approved exceptions (empty)
tools/mkimage.py    RKnanoFW image builder and checker (`build`, `info`)
tools/tests/        host unit tests (python unittest)
tests/images/t0/    T0 "hello" image: CPU probes, loader handoff, reset behaviour
tests/images/m2/    M2 self-test image: IPC / notification / timer timings, watchdog test
tests/images/m3/    M3 self-test image: core B start, probes, echo, exclusives, fault and restart, PD_HIGH
tests/host/         kernel core unit tests on a fake port, core-B ring tests (run by `make test`)
tools/blinkdecode.py decodes a test image's backlight blink code from a phone video
docs/               building.md, t0.md, m2.md, m3.md
```

## Quick start
```
make            # builds build/t0/T0.IMG and checks it
make test       # host unit tests
```
See [docs/building.md](docs/building.md) and, before putting anything on a device,
[docs/t0.md](docs/t0.md).

## Licences
* Kernel, SoC layer, drivers, board support, services, tools: **GPL-2.0-only**
  ([LICENSES/GPL-2.0-only.txt](LICENSES/GPL-2.0-only.txt)), with the **MUNIX module and application exception**
  ([LICENSES/exceptions/MUNIX-module-exception.txt](LICENSES/exceptions/MUNIX-module-exception.txt), draft):
  changes to MUNIX and code linked into the kernel image stay open; separately built apps and codec modules
  that use only the documented module interface may carry any licence. Summary: [COPYING](COPYING).
* SDK (public app headers, libsys, app linker script, mkapp): **MIT** ([LICENSES/MIT.txt](LICENSES/MIT.txt)).
* `research/libxaac/`: Apache-2.0 (built with the Apache-2.0 libxaac sources; never part of an image).

Every source file states its licence in an `SPDX-License-Identifier` line.
Contributions: Developer Certificate of Origin, see [CONTRIBUTING.md](CONTRIBUTING.md).

## Clean-room note
MUNIX is written from behavioural specifications, the public Rockchip TRM and datasheets,
and Arm architecture documentation. It contains no code from vendor firmware or SDKs.
