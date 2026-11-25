# SPDX-License-Identifier: Apache-2.0
# Copyright (c) the MUNIX contributors
"""Per-object and per-group section sizes + external dependencies of the libxaac objects.

usage: python3 -I tools/sizes.py BUILD_DIR [--deps]
Groups come from the file names (see GROUPS). Output: TSV on stdout."""
import os, re, subprocess, sys

GROUPS = [  # first match wins
    ("drc",      r"drc_src/|_drc_|peak_limiter"),
    ("usac",     r"acelp|arith_dec|avq|lpc|tcx_|fwd_alias|usac|ext_ch_ele|hbe_|pvc_|esbr_|"
                 r"pred_vec_block|init_config|Windowing|ixheaacd_imdct\.o|mps_mdct_2_qmf|ixheaacd_fft\.o|"
                 r"fft_ifft_32x32|ixheaac_esbr|decode_main|create\.o|ixheaacd_process\.o"),
    ("mps",      r"mps_"),
    ("ps",       r"_ps_|hybrid"),
    ("sbr",      r"sbr|env_|lpp_tran|qmf|freq_sca|aacpluscheck|drc_freq_dec"),
    ("ld/eld",   r"ld_mps|_ld_|eld"),
    ("ec",       r"_ec\.o|ec_rom"),
    ("er-tools", r"rev_vlc|huff_code_reorder|rvlc|lt_predict"),
    ("rom",      r"_rom\.o|hufftables"),
    ("lc-core",  r"."),
]

def group(path):
    for g, rx in GROUPS:
        if re.search(rx, path):
            return g
    return "?"

def secsizes(obj):
    out = subprocess.run(["arm-none-eabi-size", "-A", obj], capture_output=True, text=True).stdout
    s = {"text": 0, "rodata": 0, "data": 0, "bss": 0}
    for line in out.splitlines():
        p = line.split()
        if len(p) < 2 or not p[1].isdigit():
            continue
        n, v = p[0], int(p[1])
        for k in s:
            if n == "." + k or n.startswith("." + k + "."):
                s[k] += v
    return s

def undefs(obj):
    out = subprocess.run(["arm-none-eabi-nm", "-u", obj], capture_output=True, text=True).stdout
    return {l.split()[-1] for l in out.splitlines() if l.strip()}

def main():
    bdir = sys.argv[1]
    objs = sorted(os.path.join(r, f) for r, _, fs in os.walk(bdir) for f in fs
                  if f.endswith(".o") and "/drv/" not in os.path.join(r, f) and "stubs" not in f)
    tot = {}
    print("group\tobject\ttext\trodata\tdata\tbss\tsoftfloat\tlibc")
    defined = set()
    for o in objs:
        out = subprocess.run(["arm-none-eabi-nm", "--defined-only", o], capture_output=True, text=True).stdout
        defined |= {l.split()[-1] for l in out.splitlines() if l.strip()}
    for o in objs:
        rel = os.path.relpath(o, bdir)
        g = group(rel)
        s = secsizes(o)
        u = undefs(o)
        sf = sorted(x for x in u if re.match(r"__aeabi_(f|d|[ilu]2[fd]|[fd]2)", x) or x.startswith("__aeabi_c"))
        lc = sorted(x for x in u if x not in defined and not x.startswith("__aeabi"))
        print(f"{g}\t{rel}\t{s['text']}\t{s['rodata']}\t{s['data']}\t{s['bss']}\t{','.join(sf)}\t{','.join(lc)}")
        t = tot.setdefault(g, [0, 0, 0, 0, 0])
        t[0] += s["text"]; t[1] += s["rodata"]; t[2] += s["data"]; t[3] += s["bss"]; t[4] += 1
    print()
    print("GROUP\tfiles\ttext\trodata\tdata\tbss\ttotal")
    T = [0] * 5
    for g, _ in GROUPS:
        if g in tot:
            t = tot[g]
            print(f"{g}\t{t[4]}\t{t[0]}\t{t[1]}\t{t[2]}\t{t[3]}\t{sum(t[:3])}")
            T = [a + b for a, b in zip(T, t)]
    print(f"ALL\t{T[4]}\t{T[0]}\t{T[1]}\t{T[2]}\t{T[3]}\t{sum(T[:3])}")

main()
