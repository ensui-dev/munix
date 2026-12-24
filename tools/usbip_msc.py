#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""A USB/IP client that tests a read-only mass-storage device (M13a) exported by ap30emu (`--usbip PORT`).

    tools/usbip_msc.py PORT [--lun0 FILE[@OFFSET]] [--lun1 FILE] [--reads N] [--reboot] [--changed LUN]

It imports bus id 1-1, configures the device and runs: GET MAX LUN, INQUIRY (also with a long allocation length:
the short-packet end of BOT 6.7.2), READ CAPACITY, MODE SENSE (write-protect bit), TEST UNIT READY, random
READ(10)s of 1-256 blocks compared byte for byte with the given image files (LUN 0's image from OFFSET bytes, or
found by matching its first blocks), a WRITE(10) (refused: DATA PROTECT, its data taken and dropped), a READ past the
end (ILLEGAL REQUEST), an unknown command, an invalid CBW (both pipes stall until the Bulk-Only reset), and with
--reboot the Rockchip loader-reboot vendor command (the device must answer, then disconnect). Exit status 0 when
every check passes.

USB/IP protocol: the Linux kernel's usbip documentation (Documentation/usb/usbip_protocol.rst): OP_REQ_IMPORT,
USBIP_CMD_SUBMIT / USBIP_RET_SUBMIT, all fields big-endian. Mass storage: USB MSC Bulk-Only Transport 1.0; SCSI
SPC / SBC. Standard library only.
"""
import argparse
import os
import random
import socket
import struct
import sys
import time

EPIPE = -32


class UsbIp:
    def __init__(self, port, host="127.0.0.1", busid=b"1-1"):
        self.s = socket.create_connection((host, port), timeout=30)
        self.s.sendall(struct.pack(">HHI32s", 0x0111, 0x8003, 0, busid))
        hdr = self.recv(8)
        _ver, code, status = struct.unpack(">HHI", hdr)
        if code != 0x0003 or status != 0:
            raise SystemExit(f"import refused (code {code:#x}, status {status})")
        dev = self.recv(312)
        busnum, devnum = struct.unpack(">II", dev[288:296])
        self.vid, self.pid = struct.unpack(">HH", dev[300:304])
        self.devid = busnum << 16 | devnum
        self.seq = 0

    def recv(self, n):
        b = b""
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise EOFError("connection closed")
            b += c
        return b

    def submit(self, ep, direction_in, length, setup=b"\0" * 8, data=b""):
        """one URB; returns (status, data)"""
        self.seq += 1
        hdr = struct.pack(">IIIII", 1, self.seq, self.devid, 1 if direction_in else 0, ep)
        hdr += struct.pack(">IIIII", 0, length if direction_in else len(data), 0, 0, 0) + setup
        self.s.sendall(hdr + (b"" if direction_in else data))
        r = self.recv(48)
        cmd, seq, _devid, _dir, _ep, status, actual = struct.unpack(">IIIIIiI", r[:28])
        if cmd != 3 or seq != self.seq:
            raise SystemExit(f"unexpected reply {cmd} seq {seq} (expected {self.seq})")
        body = self.recv(actual) if direction_in and actual else b""
        return status, body

    def control(self, rtype, req, value, index, length, data=b""):
        setup = struct.pack("<BBHHH", rtype, req, value, index, length if rtype & 0x80 else len(data))
        return self.submit(0, bool(rtype & 0x80), length, setup, data)


class Msc:
    def __init__(self, u):
        self.u = u
        self.tag = 0x1000

    def clear_halt(self, ep):
        st, _ = self.u.control(0x02, 1, 0, ep, 0)
        return st

    def command(self, lun, cdb, length=0, data_in=True, out=b""):
        """one BOT command: (csw status or None if the CSW was missing, data, residue, stalled)"""
        self.tag += 1
        cbw = struct.pack("<IIIBBB", 0x43425355, self.tag, length, 0x80 if data_in else 0, lun, len(cdb))
        cbw += cdb + b"\0" * (16 - len(cdb))
        st, _ = self.u.submit(1, False, 0, data=cbw)
        if st:
            return None, b"", 0, True
        data, stalled = b"", False
        if length:
            if data_in:
                st, data = self.u.submit(1, True, length)
            else:
                st, _ = self.u.submit(1, False, 0, data=out)
            if st == EPIPE:
                stalled = True
                self.clear_halt(0x81 if data_in else 0x01)
            elif st:
                return None, data, 0, stalled
        st, csw = self.u.submit(1, True, 13)
        if st == EPIPE:                          # the data phase may end in a STALL that shows on the CSW read
            stalled = True
            self.clear_halt(0x81)
            st, csw = self.u.submit(1, True, 13)
        if st or len(csw) != 13:
            return None, data, 0, stalled
        sig, tag, residue, status = struct.unpack("<IIIB", csw)
        if sig != 0x53425355 or tag != self.tag:
            raise SystemExit(f"bad CSW {csw.hex()}")
        return status, data, residue, stalled

    def sense(self, lun):
        st, d, _, _ = self.command(lun, bytes([0x03, 0, 0, 0, 18, 0]), 18)
        return (d[2] & 15, d[12], d[13]) if st == 0 and len(d) >= 14 else None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("port", type=int)
    p.add_argument("--lun0", help="image of LUN 0 (FILE or FILE@OFFSET in bytes)")
    p.add_argument("--lun1", help="image of LUN 1")
    p.add_argument("--reads", type=int, default=200)
    p.add_argument("--reboot", action="store_true")
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--changed", type=int, action="append", default=[],
                   help="LUN whose medium changed before the client attached: its first TEST UNIT READY must report "
                        "UNIT ATTENTION, medium may have changed (sense 6/28/00)")
    a = p.parse_args()
    fails = []

    def check(ok, what):
        print(("ok    " if ok else "FAIL  ") + what)
        if not ok:
            fails.append(what)

    u = UsbIp(a.port)
    print(f"imported {u.vid:04x}:{u.pid:04x}")
    st, _ = u.control(0x00, 9, 1, 0, 0)
    check(st == 0, "SET_CONFIGURATION 1")
    st, d = u.control(0xA1, 0xFE, 0, 0, 1)
    nlun = d[0] + 1 if st == 0 and d else 0
    check(nlun == 2, f"GET MAX LUN: {nlun} LUN(s)")
    m = Msc(u)

    images, sizes = {}, {}
    for lun in range(nlun):
        st, _, _, _ = m.command(lun, bytes(6))   # TEST UNIT READY: clears a pending unit attention
        s = m.sense(lun)
        if lun in a.changed:
            check(st == 1 and s == (6, 0x28, 0), f"LUN {lun} medium changed: TEST UNIT READY status {st}, sense {s}")
        st, d, res, _ = m.command(lun, bytes([0x12, 0, 0, 0, 36, 0]), 36)
        check(st == 0 and len(d) == 36 and d[8:13] == b"MUNIX", f"LUN {lun} INQUIRY {d[8:32]!r}")
        st, d, res, stalled = m.command(lun, bytes([0x12, 0, 0, 0, 255, 0]), 255)
        check(st == 0 and len(d) == 36 and res == 255 - 36 and not stalled, f"LUN {lun} INQUIRY, 255 asked: 36 + residue {res}")
        st, d, _, _ = m.command(lun, bytes([0x25] + [0] * 9), 8)
        if st == 0 and len(d) == 8:
            last, bs = struct.unpack(">II", d)
            sizes[lun] = last + 1
            check(bs == 512, f"LUN {lun} READ CAPACITY {last + 1} blocks of {bs}")
        else:
            check(False, f"LUN {lun} READ CAPACITY")
            continue
        st, d, _, _ = m.command(lun, bytes([0x1A, 0, 0x3F, 0, 192, 0]), 192)
        check(st == 0 and len(d) >= 4 and d[2] & 0x80, f"LUN {lun} MODE SENSE(6): write-protected")
        st, _, _, _ = m.command(lun, bytes(6))
        check(st == 0, f"LUN {lun} TEST UNIT READY")
        spec = a.lun0 if lun == 0 else a.lun1
        if spec:
            path, _, off = spec.partition("@")
            with open(path, "rb") as f:
                img = f.read()
            if off:
                base = int(off, 0)
            else:                                # find the LUN's first blocks in the image
                st, first, _, _ = m.command(lun, struct.pack(">BBIBHB", 0x28, 0, 0, 0, 4, 0), 2048)
                base = -1
                for o in range(0, len(img) - 2048, 512):
                    if img[o:o + 2048] == first:
                        base = o
                        break
                check(base >= 0, f"LUN {lun} found in {os.path.basename(path)} at byte {base}")
            images[lun] = (img, base)

    rnd = random.Random(a.seed)
    t0, nbytes, bad = time.time(), 0, 0
    for i in range(a.reads):
        lun = rnd.randrange(nlun)
        if lun not in sizes:
            continue
        n = rnd.choice([1, 2, 7, 8, 31, 32, 33, 64, 128, 255, 256])
        lba = rnd.randrange(max(1, sizes[lun] - n))
        if i < 4:
            lba = [0, sizes[lun] - n, 1, sizes[lun] // 2][i]
        st, d, res, _ = m.command(lun, struct.pack(">BBIBHB", 0x28, 0, lba, 0, n, 0), n * 512)
        nbytes += len(d)
        ok = st == 0 and res == 0 and len(d) == n * 512
        if ok and lun in images:
            img, base = images[lun]
            ok = base >= 0 and img[base + lba * 512: base + (lba + n) * 512] == d
        if not ok:
            bad += 1
            if bad <= 5:
                print(f"      READ LUN {lun} LBA {lba} x {n}: status {st}, {len(d)} bytes, residue {res}")
    dt = time.time() - t0
    check(bad == 0, f"{a.reads} random READ(10)s compared ({nbytes >> 10} KiB, {nbytes / 1024 / dt:.0f} KiB/s wall)")

    lun = 1 if 1 in sizes else 0
    st, _, res, stalled = m.command(lun, struct.pack(">BBIBHB", 0x2A, 0, 0, 0, 2, 0), 1024, data_in=False, out=b"\x55" * 1024)
    s = m.sense(lun)
    check(st == 1 and s == (7, 0x27, 0) and res == 1024, f"WRITE(10) refused: status {st}, sense {s}, residue {res}")
    if lun in images:
        st, d, _, _ = m.command(lun, struct.pack(">BBIBHB", 0x28, 0, 0, 0, 2, 0), 1024)
        img, base = images[lun]
        check(st == 0 and d == img[base:base + 1024], "the refused write changed nothing")
    st, _, _, _ = m.command(lun, struct.pack(">BBIBHB", 0x28, 0, sizes[lun], 0, 1, 0), 512)
    s = m.sense(lun)
    check(st == 1 and s == (5, 0x21, 0), f"READ past the end: status {st}, sense {s}")
    st, _, _, _ = m.command(lun, bytes([0xC7, 0, 0, 0, 0, 0]))
    s = m.sense(lun)
    check(st == 1 and s == (5, 0x20, 0), f"unknown command: status {st}, sense {s}")
    st, _, _, _ = m.command(lun, bytes([0x28] + [0] * 9), 0)      # READ of 0 blocks
    check(st == 0, "READ(10) of 0 blocks")
    st, _, res, stalled = m.command(lun, struct.pack(">BBIBHB", 0x28, 0, 0, 0, 1, 0), 0)
    check(st == 2, f"READ with no data phase allowed (case 2): phase error {st}")

    # an invalid CBW: both pipes stall until the Bulk-Only reset (BOT 6.6.1)
    u.submit(1, False, 0, data=b"XXXX" + bytes(27))
    st_in, _ = u.submit(1, True, 13)
    m.clear_halt(0x81)
    st_in2, _ = u.submit(1, True, 13)
    check(st_in == EPIPE and st_in2 == EPIPE, f"invalid CBW: IN stalls ({st_in}), stays stalled after CLEAR_FEATURE ({st_in2})")
    st, _ = u.control(0x21, 0xFF, 0, 0, 0)
    m.clear_halt(0x81)
    m.clear_halt(0x01)
    st2, _, _, _ = m.command(lun, bytes(6))
    check(st == 0 and st2 == 0, "Bulk-Only reset, then commands again")

    if a.reboot:
        st, _, _, _ = m.command(lun, bytes([0xFF, 0xE0, 0xFF, 0xFF, 0xFF, 0xFE, 0, 1]))
        check(st == 0, f"vendor reboot to loader: status {st}")
        time.sleep(1.0)
        try:
            st, _ = u.control(0x80, 6, 0x0100, 0, 18)
            gone = st != 0
        except (EOFError, OSError, socket.timeout):
            gone = True
        check(gone, "the device disconnected")

    print("PASS" if not fails else f"{len(fails)} FAILED")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
