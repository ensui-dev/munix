#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Reboot a MUNIX player that is attached as a USB disk (M13a) into loader USB mode.

    sudo tools/usbreboot.py /dev/sdX

Sends the Rockchip vendor command FF E0 FFFFFFFE 0001 (MUNIX specs peripherals.md § 2.3) after checking that the
disk's INQUIRY vendor is "MUNIX", so no other disk gets it. The player answers, disconnects and comes back as the
loader (2207:262d, `rk tur`). Linux only (SG_IO); needs read access to the block device (root, or the disk group).
"""
import argparse
import ctypes
import fcntl
import os
import sys

SG_IO = 0x2285
SG_DXFER_NONE = -1
SG_DXFER_FROM_DEV = -3


class SgIoHdr(ctypes.Structure):
    _fields_ = [("interface_id", ctypes.c_int), ("dxfer_direction", ctypes.c_int), ("cmd_len", ctypes.c_ubyte),
                ("mx_sb_len", ctypes.c_ubyte), ("iovec_count", ctypes.c_ushort), ("dxfer_len", ctypes.c_uint),
                ("dxferp", ctypes.c_void_p), ("cmdp", ctypes.c_void_p), ("sbp", ctypes.c_void_p),
                ("timeout", ctypes.c_uint), ("flags", ctypes.c_uint), ("pack_id", ctypes.c_int),
                ("usr_ptr", ctypes.c_void_p), ("status", ctypes.c_ubyte), ("masked_status", ctypes.c_ubyte),
                ("msg_status", ctypes.c_ubyte), ("sb_len_wr", ctypes.c_ubyte), ("host_status", ctypes.c_ushort),
                ("driver_status", ctypes.c_ushort), ("resid", ctypes.c_int), ("duration", ctypes.c_uint),
                ("info", ctypes.c_uint)]


def scsi(fd, cdb, length=0):
    """one SCSI command; returns (status, data)"""
    cmd = (ctypes.c_ubyte * len(cdb))(*cdb)
    buf = (ctypes.c_ubyte * max(length, 1))()
    sense = (ctypes.c_ubyte * 32)()
    h = SgIoHdr(interface_id=ord("S"), dxfer_direction=SG_DXFER_FROM_DEV if length else SG_DXFER_NONE,
                cmd_len=len(cdb), mx_sb_len=32, dxfer_len=length, dxferp=ctypes.addressof(buf),
                cmdp=ctypes.addressof(cmd), sbp=ctypes.addressof(sense), timeout=5000)
    fcntl.ioctl(fd, SG_IO, h)
    return h.status, bytes(buf)[:length - h.resid if length else 0]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("dev", help="the player's block device (either of its two disks), e.g. /dev/sdb")
    a = p.parse_args()
    fd = os.open(a.dev, os.O_RDONLY | os.O_NONBLOCK)
    try:
        st, d = scsi(fd, bytes([0x12, 0, 0, 0, 36, 0]), 36)
        vendor = d[8:16].decode("ascii", "replace").strip() if st == 0 and len(d) >= 16 else ""
        if vendor != "MUNIX":
            print(f"{a.dev}: INQUIRY vendor {vendor!r}, not a MUNIX player: nothing sent", file=sys.stderr)
            return 2
        print(f"{a.dev}: {d[16:32].decode('ascii', 'replace').strip()}: reboot into loader USB mode")
        st, _ = scsi(fd, bytes([0xFF, 0xE0, 0xFF, 0xFF, 0xFF, 0xFE, 0x00, 0x01, 0, 0]))
        print("status", st, "- now watch for 2207:262d (dmesg -w, then `rk tur`)")
        return 0 if st == 0 else 1
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
