#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Decode the backlight blink code of a MUNIX test image from a phone video.

The test images report values by blinking the backlight (docs/t0.md, "What you see"):
for each value a long steady flash (2 s), 1 s dark, then per hex nibble (MSB first)
nibble + 1 short flashes (150 ms on / 250 ms off), 1 s dark between nibbles, and a long
dark gap (4 s) after the list. This tool finds the blinking area in the video by itself
(the pixels whose brightness varies most), so the frames are never shown or stored as
pictures, and prints the decoded values.

  python3 -I tools/blinkdecode.py VIDEO [--names t0|m2|m3] [--json] [--check]

Needs ffmpeg on the PATH; only the Python standard library otherwise.
"""
from __future__ import annotations

import argparse
import json
import math
import subprocess
import sys

# Value lists of the test images: (name, number of nibbles).
NAMES = {
    "t0": [("MPU DREGION", 2), ("ICTR INTLINESNUM", 1), ("NVIC_IPR read-back", 2),
           ("CPUID", 8), ("boot marker (PMU_SYS_REG3)", 4), ("core clock MHz", 3)],
    "m2": [("previous boot record", 2), ("boot count", 2), ("IPC round trip min (ticks)", 4),
           ("IPC round trip avg (ticks)", 4), ("notify round trip min (ticks)", 4),
           ("timer lateness max (ticks)", 4)],
    "m3": [("previous boot record", 2), ("failed step / core-B status", 2),
           ("first hang point", 2), ("hang detail (bank)", 1), ("skipped phases", 2),
           ("CLKSEL0[15:12] at entry", 1), ("PD_HIGH on at entry", 1), ("mailbox probe bits", 2),
           ("PD_HIGH power-down (ticks)", 4), ("PD_HIGH power-up (ticks)", 4),
           ("HIGHRAM banks kept, clocks gated", 3), ("HIGHRAM banks kept, power down", 3),
           ("core B CPUID", 8), ("core B MPU DREGION", 2), ("core B GRF_CPU_ID / ICTR", 2),
           ("start to READY (ticks)", 4), ("heartbeat ms per 1000 ms", 4),
           ("echo round trip min (ticks)", 4), ("echo round trip avg (ticks)", 4),
           ("exclusives bits", 2), ("core B fault exception", 2),
           ("restart to READY (ticks)", 4)],
}

W, H = 36, 64          # frames are scaled down to this before analysis


def read_frames(video: str):
    """Grey frames W x H from ffmpeg; returns (frames as bytes objects, fps)."""
    probe = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                            "stream=r_frame_rate", "-of", "csv=p=0", video],
                           capture_output=True, text=True, check=True).stdout.strip()
    num, _, den = probe.partition("/")
    fps = float(num) / float(den or 1)
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", video, "-an", "-vf",
                          f"scale={W}:{H},format=gray", "-f", "rawvideo", "-"],
                         capture_output=True, check=True).stdout
    n = W * H
    return [raw[i:i + n] for i in range(0, len(raw) - n + 1, n)], fps


def brightness_signal(frames, share=0.05):
    """Mean brightness over the `share` of pixels with the largest variation."""
    n = W * H
    s = [0] * n
    s2 = [0] * n
    for f in frames:
        for i, v in enumerate(f):
            s[i] += v
            s2[i] += v * v
    count = len(frames)
    std = [math.sqrt(max(0.0, s2[i] / count - (s[i] / count) ** 2)) for i in range(n)]
    mask = sorted(range(n), key=lambda i: -std[i])[:max(1, int(n * share))]
    return [sum(f[i] for i in mask) / len(mask) for f in frames]


def runs_from_signal(signal, fps):
    """[(on, seconds), ...] using the midpoint between the darkest and brightest frame."""
    if not signal:
        return []
    th = (max(signal) + min(signal)) / 2
    runs = []
    cur, n = signal[0] > th, 0
    for v in signal:
        on = v > th
        if on == cur:
            n += 1
        else:
            runs.append((cur, n / fps))
            cur, n = on, 1
    runs.append((cur, n / fps))
    return runs


def decode_runs(runs, long_on=1.5, nibble_gap=0.8, list_gap=3.0):
    """Group on/off runs into values: a long flash starts a value; short flashes are counted
    per nibble (count - 1); a dark gap >= nibble_gap ends a nibble; >= list_gap ends the value.
    Returns a list of values, each a list of nibbles (ints). A value cut off by the end of the
    recording is returned as far as it got."""
    values = []
    i = 0
    while i < len(runs):
        on, d = runs[i]
        if not (on and d >= long_on):
            i += 1
            continue
        nibbles, count = [], 0
        i += 1
        while i < len(runs):
            on, d = runs[i]
            if on and d >= long_on:
                break
            if on:
                count += 1
            elif d >= nibble_gap and count:
                nibbles.append(count - 1)
                count = 0
            if not on and d >= list_gap:
                i += 1
                break
            i += 1
        if count:
            nibbles.append(count - 1)
        values.append(nibbles)
    return values


def fmt(nibbles):
    return "".join("%X" % x if x < 16 else "?" for x in nibbles)


def to_int(nibbles):
    v = 0
    for x in nibbles:
        v = v * 16 + x
    return v


def decode_rounds(runs, layout, list_gap=3.0):
    """Split the recording at the long dark gap that ends every round (list_gap), decode
    each part and keep the rounds that hold exactly the image's values with the right digit
    counts. A part with more values than a round is a round cut short by a reset followed by
    a full round: its last len(layout) values are taken. Returns (rounds, skipped): rounds as
    lists of ints, skipped = parts that were not a complete round (start or end of the video,
    or cut short)."""
    parts, cur = [], []
    for on, d in runs:
        if not on and d >= list_gap:
            if cur:
                parts.append(cur)
            cur = []
        else:
            cur.append((on, d))
    if cur:
        parts.append(cur)
    want = [n for _, n in layout]
    rounds, skipped = [], 0
    for p in parts:
        vals = decode_runs(p)
        if len(vals) > len(want):
            vals = vals[-len(want):]
        if len(vals) == len(want) and all(len(v) == n for v, n in zip(vals, want)):
            rounds.append([to_int(v) for v in vals])
        else:
            skipped += 1
    return rounds, skipped


def boots_of(rounds):
    """Group consecutive identical rounds; a change of the values means a new boot (or a
    different measurement). Returns [(round values, number of rounds), ...]."""
    out = []
    for r in rounds:
        if out and out[-1][0] == r:
            out[-1] = (r, out[-1][1] + 1)
        else:
            out.append((r, 1))
    return out


# ---- pass criteria per test image (docs/t0.md, docs/m2.md, docs/m3.md) ---------------------------------
US = 24     # ticks per microsecond (TIMER ch1, 24 MHz)


def check_t0(boots):
    res = []
    for vals, _ in boots:
        mpu, ictr, ipr, cpuid, marker, mhz = vals
        res.append(("MPU DREGION is 0 or 8", mpu in (0x00, 0x08)))
        res.append(("NVIC_IPR read-back = 0xF8 (5 priority bits)", ipr == 0xF8))
        res.append(("CPUID is an Arm Cortex-M3", cpuid & 0xFF0FFFF0 == 0x410FC230))
        res.append(("boot marker 0x18DF (FW1)", marker == 0x18DF))
        res.append(("core clock reported (non-zero)", mhz != 0))
        res.append(("ICTR INTLINESNUM reported", ictr <= 15))
    return res


def check_m2(boots):
    res = []
    prev_count = None
    saw_watchdog = False
    for vals, _ in boots:
        rec, count, ipc_min, ipc_avg, notify_min, late = vals
        kind = rec >> 4
        res.append((f"boot {count}: no fault / stray IRQ / bad reply record (0x{rec:02X})",
                    kind in (0, 1)))
        if kind == 1:
            saw_watchdog = True
            res.append((f"boot {count}: watchdog record names crit (task 3)", rec == 0x13))
            res.append((f"boot {count}: boot count incremented across the watchdog reset",
                        prev_count is None or count == prev_count + 1))
        res.append((f"boot {count}: IPC round trip min <= 100 us", ipc_min <= 100 * US))
        res.append((f"boot {count}: IPC round trip avg >= min and <= 100 us",
                    ipc_min <= ipc_avg <= 100 * US))
        res.append((f"boot {count}: notification round trip min < IPC round trip min",
                    notify_min < ipc_min))
        res.append((f"boot {count}: timer lateness max <= 100 us", late <= 100 * US))
        prev_count = count
    res.append(("watchdog test observed (a boot reports record 0x13)", saw_watchdog))
    return res


def check_m3(boots):
    res = []
    for vals, _ in boots:
        (rec, step_hw, hang, _hang_detail, skip, _clksel, _pd_on, _mbox, _pd_down, _pd_up,
         _kept_g, _kept_off, cpuid, mpu, id_ictr, ready, hb, echo_min, echo_avg, excl, fault,
         restart) = vals
        res.append((f"previous boot clean (record 0x{rec:02X})", rec >> 4 == 0))
        res.append((f"no boot hung in the tests (first hang point 0x{hang:02X})", hang == 0))
        res.append((f"no phase skipped (mask 0x{skip:02X})", skip == 0))
        res.append((f"every step completed (failed step {step_hw >> 4:X})", step_hw >> 4 == 0))
        res.append(("core B not locked up", not step_hw & 0x4))
        res.append(("core B CPUID is an Arm Cortex-M3", cpuid & 0xFF0FFFF0 == 0x410FC230))
        res.append(("core B reads GRF_CPU_ID = 1", id_ictr >> 4 == 1))
        res.append(("core B MPU DREGION is 0 or 8", mpu in (0x00, 0x08)))
        res.append(("start to READY under 2.7 ms", ready < 0xFFFF))
        res.append(("heartbeat 900-1100 ms per 1000 ms (core-B clock as computed)",
                    900 <= hb <= 1100))
        res.append(("echo round trip min <= 100 us", echo_min <= 100 * US))
        res.append(("echo round trip avg >= min and <= 100 us", echo_min <= echo_avg <= 100 * US))
        res.append(("exclusives control: STREX succeeds without a core-B store", bool(excl & 1)))
        res.append((f"deliberate fault reported as UsageFault (exception 0x{fault:02X})", fault == 6))
        res.append(("restart to READY under 2.7 ms", restart < 0xFFFF))
    return res


CHECKS = {"t0": check_t0, "m2": check_m2, "m3": check_m3}


def main(argv=None):
    ap = argparse.ArgumentParser(description=(__doc__ or "").split("\n\n")[0])
    ap.add_argument("video")
    ap.add_argument("--names", choices=sorted(NAMES), help="label the values of this test image")
    ap.add_argument("--json", action="store_true",
                    help="print complete rounds grouped by boot as JSON (needs --names)")
    ap.add_argument("--check", action="store_true",
                    help="check the image's pass criteria; exit status 1 if any fails (needs --names)")
    a = ap.parse_args(argv)
    if (a.json or a.check) and not a.names:
        ap.error("--json and --check need --names")
    frames, fps = read_frames(a.video)
    runs = runs_from_signal(brightness_signal(frames), fps)
    names = NAMES.get(a.names)
    if not names:
        values = decode_runs(runs)
        print(f"{len(frames)} frames at {fps:.2f} fps, {len(runs)} on/off runs, {len(values)} values")
        for k, v in enumerate(values):
            print(f"#{k + 1} 0x{fmt(v)}")
        return 0
    rounds, skipped = decode_rounds(runs, names)
    boots = boots_of(rounds)
    checks = CHECKS[a.names](boots) if a.check else []
    if a.json:
        print(json.dumps({
            "frames": len(frames), "fps": round(fps, 3), "complete_rounds": len(rounds),
            "skipped_parts": skipped,
            "boots": [{"rounds": n, "values": {name: f"0x{v:0{w}X}"
                                                for (name, w), v in zip(names, vals)}}
                      for vals, n in boots],
            "checks": [{"criterion": c, "pass": ok} for c, ok in checks],
        }, indent=2))
    else:
        print(f"{len(frames)} frames at {fps:.2f} fps; {len(rounds)} complete rounds, "
              f"{skipped} incomplete parts skipped")
        for vals, n in boots:
            print(f"-- {n} identical round(s):")
            for (name, w), v in zip(names, vals):
                print(f"   {name:32s} 0x{v:0{w}X}")
        for c, ok in checks:
            print(f"{'PASS' if ok else 'FAIL'}  {c}")
    return 0 if all(ok for _, ok in checks) else 1


if __name__ == "__main__":
    sys.exit(main())
