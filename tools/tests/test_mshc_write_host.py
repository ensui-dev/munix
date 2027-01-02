# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The storage driver's writes against a model of the controller and a card (tests/host/test_mshc_write.c)."""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def on_a_model(text):
    """mshc.c with its registers replaced by calls: every store and every load, or the test says so"""
    text = re.sub(r'#include "(armv7m\.h|rknanod/\w+\.h|munix/rk_clk\.h)"\n', "", text)
    text = text.replace('#include "munix/port.h"\n', '#include "model.h"\n', 1)
    text = re.sub(r"\bRG\(id, (\w+)\) = ([^;]*);", r"model_write(id, \1, \2);", text)
    text = re.sub(r"(?<!uint32_t )\*fifo = ([^;]*);", r"model_write(id, R_FIFO, \1);", text)
    text = re.sub(r"(?<!uint32_t )\*fifo\b(?! =)", r"model_read(id, R_FIFO)", text)
    text = re.sub(r"(?<!#define )\bRG\(id, ([^()]+)\)", r"model_read(id, \1)", text)
    return text


def run_on_the_model(test, main):
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(ROOT, "soc/rknanod/mshc/mshc.c"), encoding="utf-8") as f:
            text = on_a_model(f.read())
        test.assertGreater(text.count("model_write(id, "), 30)
        with open(os.path.join(tmp, "mshc_model.c"), "w", encoding="utf-8") as f:
            f.write(text)
        open(os.path.join(tmp, "armv7m.h"), "w", encoding="utf-8").close()       # (nothing of the core is used)
        exe = os.path.join(tmp, "t")
        subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-O1", "-g", "-Wno-int-to-pointer-cast", "-Wno-unused",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-DCFG_SOC_RKNANOD_MSHC_WRITES=1",
                        "-DCFG_SOC_RKNANOD_MSHC_INTERNAL_BYTE_ADDRESSED=1",
                        "-DCFG_SOC_RKNANOD_MSHC_INTERNAL_FIRST=0x83800", "-DCFG_SOC_RKNANOD_MSHC_INTERNAL_END=0x84000", "-I", tmp]
                       + [x for d in ("tests/host", "soc/rknanod/mshc/include", "soc/rknanod/dmac/include", "soc/rknanod/include", "kernel/include")
                          for x in ("-I", os.path.join(ROOT, d))]
                       + ["-o", exe, os.path.join(tmp, "mshc_model.c")]
                       + [os.path.join(ROOT, s) for s in ("soc/rknanod/mshc/sdcard.c", main)],
                       check=True)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        test.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])


@unittest.skipUnless(CC, "no host C compiler")
class MshcWriteHost(unittest.TestCase):
    def test_writes(self):
        run_on_the_model(self, "tests/host/test_mshc_write.c")


if __name__ == "__main__":
    unittest.main()
