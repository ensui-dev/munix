#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# Fuzz the app loader (services/apps: container checks, relocation, layout; tests/host/fuzz_app.c) and the
# WebAssembly interpreter (apps/wasmvm/wasm.c; tests/host/fuzz_wasm.c) on the host with libFuzzer + AddressSanitizer
# + UBSan. The loader harness fixes up the body hash, so mutations reach the size, layout and relocation checks.
#
#   tools/fuzz_apps.sh [SECONDS] [app|wasm|tags ...]     default 300 s each, app and wasm
#   (tags: the tag readers, services/library/tags.c, seeded with tools/fuzz_modules.sh's audio files)
#
# Seeds: the .mapp files of a built product (build/*/apps/*.mapp; build M10b / M11b first) and the .wasm modules
# (build/*/apps/*.wasm). Work files in build/fuzz/app/ and build/fuzz/wasm/.
set -eu
cd "$(dirname "$0")/.."
SECS=${1:-300}
[ $# -gt 0 ] && shift
TARGETS=${*:-app wasm}
CLANG=${CLANG:-clang}
ROOT=$(pwd)
for t in $TARGETS; do
    W=$ROOT/build/fuzz/$t
    mkdir -p "$W/seeds" "$W/corpus"
    found=0
    if [ "$t" = app ]; then
        for f in build/*/apps/*.mapp; do [ -f "$f" ] && cp -f "$f" "$W/seeds/" && found=1; done
        [ "$found" = 1 ] || { echo "no .mapp seeds: build tests/images/m10b first" >&2; exit 2; }
        "$CLANG" -std=c11 -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
            -Iservices/apps/include -Isdk/include \
            tests/host/fuzz_app.c services/apps/app_loader.c services/apps/sha256.c -o "$W/fuzz"
        maxlen=16384
    elif [ "$t" = wasm ]; then
        for f in build/*/apps/*.wasm; do [ -f "$f" ] && cp -f "$f" "$W/seeds/" && found=1; done
        [ "$found" = 1 ] || { echo "no .wasm seeds: build tests/images/m11b first" >&2; exit 2; }
        "$CLANG" -std=gnu11 -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
            -Iapps/wasmvm tests/host/fuzz_wasm.c apps/wasmvm/wasm.c -o "$W/fuzz"
        maxlen=65536
    elif [ "$t" = tags ]; then
        for f in "$ROOT"/build/fuzz/seedsrc/*.mp3 "$ROOT"/build/fuzz/seedsrc/*.flac "$ROOT"/build/fuzz/seedsrc/*.wav; do
            [ -f "$f" ] && cp -f "$f" "$W/seeds/" && found=1
        done
        [ "$found" = 1 ] || { echo "no seeds: run tools/fuzz_modules.sh once (it makes build/fuzz/seedsrc)" >&2; exit 2; }
        "$CLANG" -std=c11 -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
            -Iservices/library/include tests/host/fuzz_tags.c services/library/tags.c -o "$W/fuzz"
        maxlen=262144
    else
        echo "unknown target $t (app, wasm, tags)" >&2; exit 2
    fi
    (cd "$W" && ./fuzz -max_total_time="$SECS" -max_len=$maxlen -print_final_stats=1 corpus seeds 2>&1 | tail -6)
    for c in "$W"/crash-* "$W"/leak-* "$W"/timeout-*; do
        [ -e "$c" ] && { echo "FINDING: $c" >&2; exit 1; }
    done
    echo "fuzz_apps: $t: no findings in $SECS s"
done
