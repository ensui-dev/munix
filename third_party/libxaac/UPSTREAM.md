<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# libxaac: vendored upstream

| Item | Value |
|---|---|
| Project | libxaac (Ittiam Systems, contributed to AOSP) |
| URL fetched | https://github.com/ittiam-systems/libxaac.git (mirror of AOSP `platform/external/libxaac`) |
| Tag | `v0.1.14` (lightweight tag) |
| Commit | `2fbadd57bca46693b7a077bcf1513131106d960c` (2026-10-01, "Merge pull request #135 from ittiam-systems/bug_fixes") |
| Fetched | 2026-11-24, `git clone --depth 1 --branch v0.1.14`, then `.git` removed |
| Tree checksum | `841481038e0d2ad9a0d806b2c54ac105c5ac4320350585de3d2b12cf6bd96bb6` = `find . -type f -print0 \| sort -z \| xargs -0 sha256sum \| sha256sum` run in `upstream/` (758 files, 17,982,945 bytes) |
| AOSP HEAD at fetch time | `55de89d2d004016292d1fc4b42904ad3f5b54a82` (refs/heads/main; not used) |
| Status | **unmodified**. Local changes only as patches in `patches/` (none yet). Feasibility study: `research/libxaac/REPORT.md`. |

## Licence
* `upstream/LICENSE`: Apache License 2.0, full text (sha256 `e9bfdabc6c9e85a9bdae4c7194d5228ee10cc39603c57aa12cb03c36463d16ad`).
* `upstream/NOTICE`: "Copyright (C) 2018 The Android Open Source Project", Apache-2.0 boilerplate, "Originally developed
  and contributed by Ittiam Systems Pvt. Ltd, Bangalore" (sha256 `855075190a51406c8c0ae82b77b5a0083cf7a37248edf44a2db541b93d54783c`).
  It has to ship in the licence report of any image that contains the module (Apache-2.0 § 4(d)).
* `upstream/MODULE_LICENSE_APACHE2` (empty AOSP marker), `METADATA` (`license_type: NOTICE`).
* Copyright lines in the sources: "Copyright (C) 2015 / 2018 / 2023 / 2024 The Android Open Source Project", all with
  the Apache-2.0 header. **No file under another licence was found** (grep for GPL / BSD / MIT / public domain: only false
  positives such as `bsDrc...` identifiers).
* 44 files carry **no licence header**; they are covered by the top-level LICENSE only: the build files (`CMakeLists.txt`,
  `cmake/**`, `*/*.cmake`, `fuzzer/*.cmake`, `test/*/*.cmake`), the encoder test parameter files
  (`test/encoder/*.txt`), `decoder/ixheaacd_rvlc.h`, `decoder/armv7/ixheaacd_fft_armv7.c` and 22 ARM assembly files in
  `decoder/armv7/` and `decoder/armv8/` (none of which we build).
* Binary / document files without their own licence statement: `docs/*.png|jpg|pdf` (API diagrams, encoder guides),
  `test/encoder/sine_2ch.wav` (1.9 MB test tone). Not needed by the decoder; candidates for removal from the vendored
  tree (recorded as a removal patch or an import filter, not a silent delete).
* `README.experimental` (AOSP): "This xaac codec (external/xaac) is experimental; it is not yet intended to be used on
  production devices." Not a licence term, but recorded.

## Handling rules (D-012 / D-013)
* Treat as untrusted downloaded code: compile only; its scripts (`fuzzer/ossfuzz.sh`, cmake) are not run.
* Update = new tag fetched the same way, this table updated, patches rebased, the D-013 test bar re-run.
