#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Check that a MUNIX player attached as a USB disk (M13a) refuses a write, without risking the medium.
    sudo tools/usbwritetest.py /dev/sdX [LBA]
Reads one sector with READ(10), then sends WRITE(10) with exactly those bytes back to the same sector, so even a
write that got through would change nothing. Goes through the SCSI generic node (/dev/sgN) of the disk, because
Linux will not open a write-protected disk for writing at all. Checks that the disk's INQUIRY vendor is "MUNIX"
first, so no other disk gets the command. Expected: CHECK CONDITION, sense key 7 (DATA PROTECT), and the player's
WRITES REFUSED count goes up. Linux only (SG_IO), needs root.
"""
import argparse
import ctypes
import fcntl
import os
import sys

SG_IO = 0x2285
SG_DXFER_NONE, SG_DXFER_TO_DEV, SG_DXFER_FROM_DEV = -1, -2, -3


class SgIoHdr(ctypes.Structure):
    _fields_ = [("interface_id", ctypes.c_int), ("dxfer_direction", ctypes.c_int), ("cmd_len", ctypes.c_ubyte),
                ("mx_sb_len", ctypes.c_ubyte), ("iovec_count", ctypes.c_ushort), ("dxfer_len", ctypes.c_uint),
                ("dxferp", ctypes.c_void_p), ("cmdp", ctypes.c_void_p), ("sbp", ctypes.c_void_p),
                ("timeout", ctypes.c_uint), ("flags", ctypes.c_uint), ("pack_id", ctypes.c_int),
                ("usr_ptr", ctypes.c_void_p), ("status", ctypes.c_ubyte), ("masked_status", ctypes.c_ubyte),
                ("msg_status", ctypes.c_ubyte), ("sb_len_wr", ctypes.c_ubyte), ("host_status", ctypes.c_ushort),
                ("driver_status", ctypes.c_ushort), ("resid", ctypes.c_int), ("duration", ctypes.c_uint),
                ("info", ctypes.c_uint)]


def scsi(fd, cdb, direction=SG_DXFER_NONE, data=b"", length=0):
    """one SCSI command; returns (status, data read, sense bytes)"""
    cmd = (ctypes.c_ubyte * len(cdb))(*cdb)
    n = len(data) if direction == SG_DXFER_TO_DEV else length
    buf = (ctypes.c_ubyte * max(n, 1))(*data) if direction == SG_DXFER_TO_DEV else (ctypes.c_ubyte * max(n, 1))()
    sense = (ctypes.c_ubyte * 32)()
    h = SgIoHdr(interface_id=ord("S"), dxfer_direction=direction, cmd_len=len(cdb), mx_sb_len=32, dxfer_len=n,
                dxferp=ctypes.addressof(buf), cmdp=ctypes.addressof(cmd), sbp=ctypes.addressof(sense), timeout=5000)
    fcntl.ioctl(fd, SG_IO, h)
    got = bytes(buf)[:n - h.resid] if direction == SG_DXFER_FROM_DEV else b""
    return h.status, got, bytes(sense)[:h.sb_len_wr]


def sg_node(dev):
    """/dev/sdX -> its SCSI generic node /dev/sgN"""
    name = os.path.basename(dev)
    d = f"/sys/block/{name}/device/scsi_generic"
    nodes = os.listdir(d)
    if len(nodes) != 1:
        raise SystemExit(f"{dev}: no single SCSI generic node under {d} (is the sg module loaded?)")
    return "/dev/" + nodes[0]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("dev", help="the player's block device, e.g. /dev/sdc")
    p.add_argument("lba", nargs="?", type=int, default=100000, help="the sector to read and write back")
    a = p.parse_args()
    sg = sg_node(a.dev)
    fd = os.open(sg, os.O_RDWR)
    try:
        st, d, _ = scsi(fd, bytes([0x12, 0, 0, 0, 36, 0]), SG_DXFER_FROM_DEV, length=36)
        vendor = d[8:16].decode("ascii", "replace").strip() if st == 0 and len(d) >= 16 else ""
        if vendor != "MUNIX":
            print(f"{sg}: INQUIRY vendor {vendor!r}, not a MUNIX player: nothing sent", file=sys.stderr)
            return 2
        lba = a.lba.to_bytes(4, "big")
        st, sector, sense = scsi(fd, bytes([0x28, 0]) + lba + bytes([0, 0, 1, 0]), SG_DXFER_FROM_DEV, length=512)
        if st != 0 or len(sector) != 512:
            print(f"READ(10) of LBA {a.lba} failed: status {st}, sense {sense.hex()}", file=sys.stderr)
            return 1
        print(f"{sg} ({a.dev}): read LBA {a.lba}, sending WRITE(10) with the same 512 bytes back")
        st, _, sense = scsi(fd, bytes([0x2A, 0]) + lba + bytes([0, 0, 1, 0]), SG_DXFER_TO_DEV, data=sector)
        key = sense[2] & 0x0F if len(sense) > 2 else None
        if st == 2 and key == 7:
            print("refused: CHECK CONDITION, sense key 7 (DATA PROTECT), as expected")
            return 0
        print(f"unexpected: status {st}, sense {sense.hex() or '-'} (the sector was written back unchanged)")
        st, again, _ = scsi(fd, bytes([0x28, 0]) + lba + bytes([0, 0, 1, 0]), SG_DXFER_FROM_DEV, length=512)
        print("sector after:", "unchanged" if again == sector else "DIFFERENT")
        return 1
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
