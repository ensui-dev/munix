#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# Fuzz the core-B codec modules on the host with libFuzzer + AddressSanitizer + UBSan (tests/host/fuzz_module.c).
#
#   tools/fuzz_modules.sh [SECONDS] [MODULE...]     default: 300 s each for wav flac mp3 dsd opus
#
# Needs clang with libFuzzer; ffmpeg (with libopus), flac and lame for the seed files. A module's sources and include
# directories come from its component.toml, with those of the module parts it requires (the Opus module's CELT
# tables). Work files in build/fuzz/<module>/: the fuzzer, the seed corpus (seeds/), the growing corpus (corpus/) and
# any crash (crash-*, with the input that caused
# it). The modules run one after another (one CPU-heavy job at a time).
set -eu
cd "$(dirname "$0")/.."
SECS=${1:-300}
[ $# -gt 0 ] && shift
MODS=${*:-wav flac mp3 dsd opus}
CLANG=${CLANG:-clang}
OUT=build/fuzz

seeds() {
    d=$OUT/seedsrc
    [ -f "$d/.done" ] && return 0
    mkdir -p "$d"
    q="-hide_banner -loglevel error -y"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.15" -ar 44100 -ac 2 -c:a pcm_s16le "$d/s16.wav"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.1" -ar 96000 -ac 2 -c:a pcm_s24le "$d/s24.wav"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.1" -ar 48000 -ac 1 -c:a pcm_s32le "$d/m32.wav"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.1" -ar 44100 -ac 2 -c:a pcm_s24le -rf64 never -write_bext 0 "$d/ext24.wav"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.1" -ar 22050 -ac 1 -c:a pcm_s16le "$d/m16.wav"
    flac -s -f -0 -o "$d/l0.flac" "$d/s16.wav"
    flac -s -f -8 -o "$d/l8.flac" "$d/s16.wav"
    flac -s -f -5 --blocksize=192 -o "$d/b192.flac" "$d/s16.wav"
    flac -s -f -8 -o "$d/h24.flac" "$d/s24.wav"
    flac -s -f -5 -o "$d/m16.flac" "$d/m16.wav"
    ffmpeg $q -i "$d/s16.wav" -c:a flac -compression_level 12 "$d/ff.flac"
    lame --quiet -b 128 "$d/s16.wav" "$d/c128.mp3"
    lame --quiet -V 2 "$d/s16.wav" "$d/v2.mp3"
    lame --quiet -m m -b 32 "$d/m16.wav" "$d/lsf.mp3"
    lame --quiet -b 8 --resample 8 "$d/m16.wav" "$d/m25.mp3"
    lame --quiet -p -b 192 "$d/s16.wav" "$d/crc.mp3"
    lame --quiet -t -b 320 -m s "$d/s16.wav" "$d/notag.mp3"
    lame --quiet --add-id3v2 --tt seed -b 96 -m j "$d/s16.wav" "$d/id3.mp3"
    lame --quiet --nores -b 160 "$d/s16.wav" "$d/nores.mp3"
    lame --quiet -t -b 128 "$d/s16.wav" "$d/bare.mp3"
    python3 -I - "$d/bare.mp3" "$d/smpb.mp3" <<'PY'
import struct, sys
t = " 00000000 00000240 000003A0 0000000000001A28 00000000 00000000"
body = b"\x00eng" + b"iTunSMPB\0" + t.encode()
fr = b"COMM" + struct.pack(">I", len(body)) + b"\0\0" + body
n = len(fr)
tag = b"ID3\x03\x00\x00" + bytes([(n >> 21) & 127, (n >> 14) & 127, (n >> 7) & 127, n & 127]) + fr
open(sys.argv[2], "wb").write(tag + open(sys.argv[1], "rb").read())
PY
    touch "$d/.done"
}

# Opus seeds from ffmpeg (libopus): their own marker, so a seed folder made before them still gets them
opus_seeds() {
    d=$OUT/seedsrc
    [ -f "$d/.opus" ] && return 0
    mkdir -p "$d"
    q="-hide_banner -loglevel error -y"
    # CELT-only (the module's mode) stereo and mono, and one the encoder makes SILK / hybrid (refused)
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.3" -ar 48000 -ac 2 -c:a libopus -application lowdelay -b:a 64k "$d/s64.opus"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.3" -ar 48000 -ac 1 -c:a libopus -application lowdelay -b:a 48k "$d/m48.opus"
    ffmpeg $q -f lavfi -i "sine=f=441:d=0.3" -ar 48000 -ac 1 -c:a libopus -application voip -b:a 24k "$d/h24.opus"
    touch "$d/.opus"
}

# DSD seeds from our own generator (tests/host/dsdgen.c): DSF in both bit orders, DSDIFF, mono, DSD128
dsd_seeds() {
    d=$OUT/seedsrc
    [ -f "$d/.dsd" ] && return 0
    mkdir -p "$d"
    cc -O1 -o "$OUT/dsdgen" tests/host/dsdgen.c -lm
    "$OUT/dsdgen" "$d/s64.dsf" dsf 1 2 0.004 1000 0.5 1 >/dev/null
    "$OUT/dsdgen" "$d/m64.dsf" dsf 1 1 0.004 1000 0.5 8 >/dev/null
    "$OUT/dsdgen" "$d/s128.dsf" dsf 2 2 0.002 1000 0.5 1 >/dev/null
    "$OUT/dsdgen" "$d/s64.dff" dff 1 2 0.004 1000 0.5 8 >/dev/null
    "$OUT/dsdgen" "$d/s128.dff" dff 2 1 0.004 1000 0.5 8 >/dev/null
    rm -f "$d"/*.bits
    touch "$d/.dsd"
}

# a module's host sources (its own, without the image's libc / division helpers: the host has its own) and -I flags,
# with those of the module parts it requires
module_build() {
    python3 -I - "$1" <<'PY'
import glob, os, sys, tomllib
def comp(d):
    with open(os.path.join(d, "component.toml"), "rb") as f:
        return tomllib.load(f)["component"]
d = os.path.join("coreb/modules", sys.argv[1])
c = comp(d)
by = {}
for p in glob.glob("coreb/**/component.toml", recursive=True) + glob.glob("third_party/*/component.toml"):
    cc = comp(os.path.dirname(p))
    for n in [cc["name"]] + cc.get("provides", []):
        by.setdefault(n, (os.path.dirname(p), cc))
rel = lambda base, x: os.path.normpath(os.path.join(base, x))
srcs = [s for s in (rel(d, x) for x in c.get("sources", [])) if not s.startswith("soc/")]
incs = [d] + [rel(d, x) for x in c.get("include", [])]
for r in c.get("requires", []):
    rd, rc = by[r]
    srcs += [rel(rd, x) for x in rc.get("sources", [])]
    incs += [rel(rd, x) for x in rc.get("include", [])]
print(" ".join(srcs + ["-I" + i for i in incs]))
PY
}

seeds
opus_seeds
dsd_seeds
for m in $MODS; do
    [ -f "coreb/modules/$m/component.toml" ] || { echo "no module $m" >&2; exit 2; }
    build=$(module_build "$m")
    w=$OUT/$m
    mkdir -p "$w/seeds" "$w/corpus"
    case $m in
        wav) ext=wav ;; flac) ext=flac ;; mp3) ext=mp3 ;; dsd) ext='dsf dff' ;; opus) ext=opus ;;
        *) echo "no seed files known for $m" >&2; exit 2 ;;
    esac
    for x in $ext; do cp "$OUT"/seedsrc/*."$x" "$w/seeds/"; done      # none there: cp fails, and the run stops (M-207)
    "$CLANG" -std=c11 -g -O1 -fwrapv -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
        $build tests/host/fuzz_module.c -o "$w/fuzz_$m"
    echo "== $m: ${SECS} s"
    (cd "$w" && ASAN_OPTIONS=detect_leaks=1 ./fuzz_$m -max_total_time="$SECS" -max_len=65536 -timeout=10 \
        -rss_limit_mb=2048 -print_final_stats=1 corpus seeds 2>&1 | tail -12)
    for f in "$w"/crash-* "$w"/timeout-* "$w"/oom-* "$w"/leak-*; do
        if [ -e "$f" ]; then
            echo "!! $m: findings in $w" >&2
            exit 1
        fi
    done
done
echo "fuzz: no findings"
