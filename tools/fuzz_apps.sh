#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# Fuzz the app loader (services/apps: container checks, relocation, layout) on the host with libFuzzer +
# AddressSanitizer + UBSan (tests/host/fuzz_app.c). The harness fixes up the body hash, so mutations reach the
# size, layout and relocation checks.
#
#   tools/fuzz_apps.sh [SECONDS]        default 300 s
#
# Seeds: the .mapp files of a built product (build/*/apps/*.mapp; build M10b first). Work files in build/fuzz/app/.
set -eu
cd "$(dirname "$0")/.."
SECS=${1:-300}
CLANG=${CLANG:-clang}
W=build/fuzz/app
mkdir -p "$W/seeds" "$W/corpus"
found=0
for f in build/*/apps/*.mapp; do
    [ -f "$f" ] || continue
    cp -f "$f" "$W/seeds/"
    found=1
done
[ "$found" = 1 ] || { echo "no .mapp seeds: build tests/images/m10b first" >&2; exit 2; }
"$CLANG" -std=c11 -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
    -Iservices/apps/include -Isdk/include \
    tests/host/fuzz_app.c services/apps/app_loader.c services/apps/sha256.c -o "$W/fuzz_app"
cd "$W"
./fuzz_app -max_total_time="$SECS" -max_len=16384 -print_final_stats=1 corpus seeds 2>&1 | tail -15
for c in crash-* leak-* timeout-*; do
    [ -e "$c" ] && { echo "FINDING: $W/$c" >&2; exit 1; }
done
echo "fuzz_apps: no findings in $SECS s"
