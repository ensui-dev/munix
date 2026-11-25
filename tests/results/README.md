<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Device test records

One file per run of a test image on real hardware: `YYYY-MM-DD-<image>-<board>.toml`. A record says exactly what
was flashed, on what, how the result was read, what came out and whether the image's pass criteria held, so anyone
can rebuild the same image and compare their own run.

## Format

```toml
[run]
date = "YYYY-MM-DD"
image = "m2"                    # tests/images/<image>
procedure = "docs/m2.md"        # how it was flashed, run and restored
result = "pass"                 # pass / fail / partial

[build]
source_commit = "<git commit the image was built from>"
image_file = "M2.IMG"
image_sha256 = "<sha256 of the exact file flashed>"
rebuild = "SOURCE_DATE_EPOCH=<n> make PRODUCT=tests/images/m2/image.toml"   # gives the same bytes

[device]
board = "Hidizs AP30"           # describe the hardware, never the owner
pcb = "<board silk>"
boot = "<loader, slot, firmware left in the other slot>"
core_clock_mhz = 48

[method]
readout = "<how the values were read: blink code on video, UART, ...>"
decoder = "tools/blinkdecode.py --names m2 --check --json"

[[boot]]                        # one table per boot seen in the run
rounds = 2                      # identical report rounds decoded
values = { "<name>" = "0x...", ... }      # exactly as decoded
derived = { ... }               # optional: values in physical units

[[check]]                       # the image's pass criteria, as checked
criterion = "..."
pass = true

[notes]
text = "..."                    # anything a reader needs to interpret the run
```

## Rules
* Only facts from the run: no personal data, serial numbers or photos of people; videos are not committed.
* The image hash is of the file that was flashed; `rebuild` must reproduce it from `source_commit` (the image header
  carries a date, hence `SOURCE_DATE_EPOCH`).
* A failed or partial run is recorded too, with what was learned.
