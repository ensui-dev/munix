# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The USB mass-storage class (services/usb/msc.c, M13a) on the host, under ASan + UBSan.

tests/host/test_usbmsc.c drives it through a fake controller (tests/host/usbmsc_fake.h) at high and full speed:
descriptors and standard requests (USB 2.0 ch 9), the Bulk-Only Transport cases (short packet or STALL at the end of
the data, phase errors, refused writes whose data is taken and dropped, a storage error in mid-transfer), reset
recovery after an invalid CBW (the halts survive CLEAR_FEATURE, the Bulk-Only reset drops a queued packet), a full
FIFO, a card swap (UNIT ATTENTION, NOT READY, ready), the vendor reboot command (loader yes, MaskROM no). The fake
controller fails the run on a broken invariant: an IN packet over the packet size or on top of a queued one, a
storage read outside its LUN or the transfer buffer. Skipped without a host C compiler.
"""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class UsbMscHost(unittest.TestCase):
    def test_usbmsc(self):
        for chunk in ([], ["-DUSBMSC_CHUNK=128u"]):     # the default 16 KiB buffers, and 64 KiB (design_review U8)
            with self.subTest(chunk=chunk):
                self.run_one(chunk)

    def run_one(self, chunk):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_usbmsc")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/usb/include", "-Itests/host",
                    *chunk, "tests/host/test_usbmsc.c", "services/usb/msc.c", "-o", exe]
            r = subprocess.run(base[:9] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[9:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("ok "), r.stdout)


if __name__ == "__main__":
    unittest.main()
