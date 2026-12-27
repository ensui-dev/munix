# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Small FAT32 / exFAT test images for the storage host tests (own code, from the published format
descriptions). FAT32: formatted by mkfs.fat, files added here, checked with fsck.fat when available.
exFAT: built entirely here. Each builder returns {path: bytes} of what it stored (directories end in '/')."""
import os
import random
import struct
import subprocess
import zlib


def data(seed, n):
    r = random.Random(seed)
    return bytes(r.getrandbits(8) for _ in range(n))


# ---------------------------------------------------------------- FAT32

def _lfn_entries(name, short11):
    s = 0
    for b in short11:
        s = ((s & 1) << 7) + (s >> 1) + b & 0xFF
    u = list(struct.unpack("<%dH" % (len(name.encode("utf-16-le")) // 2), name.encode("utf-16-le"))) + [0]   # UTF-16 units
    while len(u) % 13:
        u.append(0xFFFF)
    pieces = [u[i:i + 13] for i in range(0, len(u), 13)]
    out = []
    for i, p in reversed(list(enumerate(pieces))):
        seq = i + 1 | (0x40 if i == len(pieces) - 1 else 0)
        e = bytearray(32)
        e[0] = seq
        for k, pos in enumerate((1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)):
            struct.pack_into("<H", e, pos, p[k])
        e[11] = 0x0F
        e[13] = s
        out.append(bytes(e))
    return out


def stamp(cluster, size):
    """the time of last change the images give an entry: any value, but another one for each"""
    return (cluster * 2654435761 ^ size * 40503 ^ 0x5A21C3B4) & 0xFFFFFFFF


def _short_entry(short11, attr, cluster, size):
    e = bytearray(32)
    e[0:11] = short11
    e[11] = attr
    struct.pack_into("<HHI", e, 20, cluster >> 16, 0, 0)
    struct.pack_into("<H", e, 26, cluster & 0xFFFF)
    struct.pack_into("<I", e, 28, size)
    struct.pack_into("<HHH", e, 14, 0x1111, 0x2222, 0x3333)                      # made, last read: not to be taken
    struct.pack_into("<HH", e, 22, stamp(cluster, size) & 0xFFFF, stamp(cluster, size) >> 16)
    return bytes(e)


class Fat32:
    def __init__(self, path, sectors):
        if os.path.exists(path):
            os.remove(path)
        subprocess.run(["mkfs.fat", "-F", "32", "-S", "512", "-s", "1", "-C", path,
                        str(sectors // 2)], check=True, capture_output=True)
        self.path = path
        with open(path, "rb") as fh:
            self.img = bytearray(fh.read())
        b = self.img
        self.rsvd, self.nfats = struct.unpack_from("<H", b, 14)[0], b[16]
        self.fatsz = struct.unpack_from("<I", b, 36)[0]
        self.root = struct.unpack_from("<I", b, 44)[0]
        self.data = self.rsvd + self.nfats * self.fatsz
        self.next_free = self.root + 1
        self.dirs = {self.root: []}
        self.stored = {}
        self.nshort = 0

    def fat(self, c, v):
        for f in range(self.nfats):
            struct.pack_into("<I", self.img, (self.rsvd + f * self.fatsz) * 512 + 4 * c, v)

    def alloc(self, n, gap=0):
        cs = []
        for _ in range(n):
            cs.append(self.next_free)
            self.next_free += 1 + gap
        for a, b in zip(cs, cs[1:] + [None]):
            self.fat(a, 0x0FFFFFFF if b is None else b)
        return cs

    def put(self, clusters, blob):
        for i, c in enumerate(clusters):
            off = (self.data + c - 2) * 512
            chunk = blob[i * 512:(i + 1) * 512]
            self.img[off:off + len(chunk)] = chunk

    def short(self):
        self.nshort += 1
        return ("F%07d" % self.nshort).encode() + b"BIN"

    def add_file(self, parent, name, blob, gap=0, path=""):
        n = max(1, (len(blob) + 511) // 512) if blob else 0
        cs = self.alloc(n, gap) if n else []
        if cs:
            self.put(cs, blob)
        s11 = self.short()
        self.dirs[parent] += _lfn_entries(name, s11) + [_short_entry(s11, 0x20, cs[0] if cs else 0, len(blob))]
        self.stored[path + "/" + name] = blob

    def add_label(self, label):
        """the root's volume label entry (mkfs.fat leaves the boot sector's label at NO NAME)"""
        self.dirs[self.root].insert(0, _short_entry(label.encode().ljust(11), 0x08, 0, 0))

    def add_dir(self, parent, name, path=""):
        c = self.alloc(1)[0]
        s11 = self.short()
        self.dirs[parent] += _lfn_entries(name, s11) + [_short_entry(s11, 0x10, c, 0)]
        self.dirs[c] = [_short_entry(b".          ", 0x10, c, 0),
                        _short_entry(b"..         ", 0x10, 0 if parent == self.root else parent, 0)]
        self.stored[path + "/" + name + "/"] = b""
        return c

    def finish(self):
        for c, ents in self.dirs.items():
            raw = b"".join(ents)
            assert len(raw) <= 512 * 8, "directory too large for this builder"
            ncl = max(1, (len(raw) + 511) // 512)
            chain = [c] + (self.alloc(ncl - 1) if ncl > 1 else [])
            if ncl > 1:
                self.fat(c, chain[1])
            self.put(chain, raw.ljust(ncl * 512, b"\0"))
        total = (struct.unpack_from("<I", self.img, 32)[0] - self.data) // 1
        fat0 = self.rsvd * 512
        used = sum(1 for c in range(2, total + 2) if struct.unpack_from("<I", self.img, fat0 + 4 * c)[0] & 0x0FFFFFFF)
        struct.pack_into("<II", self.img, 512 + 488, total - used, 0xFFFFFFFF)  # FSInfo: free count
        with open(self.path, "wb") as fh:
            fh.write(self.img)


def build_fat32(path):
    f = Fat32(path, 80000)
    f.add_file(f.root, "short.txt", b"hello munix\n")
    f.add_file(f.root, "A rather long file name with spaces.flac", data(1, 70000))
    f.add_file(f.root, "fragmented.bin", data(2, 20 * 512 + 17), gap=1)
    f.add_file(f.root, "empty.dat", b"")
    sub = f.add_dir(f.root, "Music Folder")
    f.add_file(sub, "01 - Track one.wav", data(3, 5000), path="/Music Folder")
    deep = f.add_dir(sub, "deeper", path="/Music Folder")
    f.add_file(deep, "x.bin", data(4, 1025), path="/Music Folder/deeper")
    f.finish()
    return f.stored


# ---------------------------------------------------------------- exFAT

def _entry_set_checksum(raw):
    s = 0
    for i, b in enumerate(raw):
        if i in (2, 3):
            continue
        s = ((s >> 1) | ((s & 1) << 15)) + b & 0xFFFF
    return s


def _name_hash(name):
    h = 0
    for b in name.upper().encode("utf-16-le"):              # the up-cased name's UTF-16 units, byte by byte
        h = ((h >> 1) | ((h & 1) << 15)) + b & 0xFFFF
    return h


def _file_set(name, attr, cluster, size, nofatchain):
    units = list(struct.unpack("<%dH" % (len(name.encode("utf-16-le")) // 2), name.encode("utf-16-le")))
    n15 = [units[i:i + 15] for i in range(0, len(units), 15)] or [[]]   # (a surrogate pair may span two records)
    f = bytearray(32)
    f[0] = 0x85
    f[1] = 1 + len(n15)
    struct.pack_into("<H", f, 4, attr)
    struct.pack_into("<III", f, 8, 0x11111111, stamp(cluster, size), 0x33333333)      # made, changed, last read
    s = bytearray(32)
    s[0] = 0xC0
    s[1] = 0x01 | (0x02 if nofatchain else 0)
    s[3] = len(units)
    struct.pack_into("<H", s, 4, _name_hash(name))
    struct.pack_into("<Q", s, 8, size)
    struct.pack_into("<I", s, 20, cluster)
    struct.pack_into("<Q", s, 24, size)
    names = []
    for part in n15:
        e = bytearray(32)
        e[0] = 0xC1
        for i, unit in enumerate(part):
            struct.pack_into("<H", e, 2 + 2 * i, unit)
        names.append(bytes(e))
    raw = bytes(f) + bytes(s) + b"".join(names)
    struct.pack_into("<H", f, 2, _entry_set_checksum(raw))
    return bytes(f) + bytes(s) + b"".join(names)


class ExFat:
    def __init__(self, sectors, spc_shift=3):
        self.spc = 1 << spc_shift
        self.shift = spc_shift
        self.sectors = sectors
        self.fat_off = 24
        self.heap_off = 2048
        self.clusters = (sectors - self.heap_off) // self.spc
        self.fat_len = (self.clusters + 2) * 4 // 512 + 1
        assert self.fat_off + self.fat_len < self.heap_off
        self.img = bytearray(sectors * 512)
        self.fatv = [0xFFFFFFF8, 0xFFFFFFFF] + [0] * self.clusters
        self.used = set()
        self.next = 2
        self.stored = {}

    def alloc(self, n, chain=True, gap=0):
        cs = []
        for _ in range(n):
            cs.append(self.next)
            self.used.add(self.next)
            self.next += 1 + gap
        if chain:
            for a, b in zip(cs, cs[1:] + [None]):
                self.fatv[a] = 0xFFFFFFFF if b is None else b
        return cs

    def put(self, cs, blob):
        cb = self.spc * 512
        for i, c in enumerate(cs):
            off = (self.heap_off + (c - 2) * self.spc) * 512
            chunk = blob[i * cb:(i + 1) * cb]
            self.img[off:off + len(chunk)] = chunk

    def ncl(self, n):
        return max(1, (n + self.spc * 512 - 1) // (self.spc * 512))

    def finish(self, root_entries, label="MUNIXEX"):
        bitmap_c = self.alloc(self.ncl((self.clusters + 7) // 8))
        up = b"".join(struct.pack("<H", (c - 32) if 97 <= c <= 122 else c) for c in range(128))
        up_c = self.alloc(self.ncl(len(up)))
        self.put(up_c, up)
        up_sum = 0
        for b in up:
            up_sum = ((up_sum >> 1) | ((up_sum & 1) << 31)) + b & 0xFFFFFFFF
        bm = bytearray(32)
        bm[0] = 0x81
        struct.pack_into("<IQ", bm, 20, bitmap_c[0], (self.clusters + 7) // 8)
        uc = bytearray(32)
        uc[0] = 0x82
        struct.pack_into("<I", uc, 4, up_sum)
        struct.pack_into("<IQ", uc, 20, up_c[0], len(up))
        lb = bytearray(32)
        lb[0] = 0x83
        lb[1] = len(label)
        for i, ch in enumerate(label):
            struct.pack_into("<H", lb, 2 + 2 * i, ord(ch))
        raw = bytes(lb) + bytes(bm) + bytes(uc) + b"".join(root_entries)
        root_c = self.alloc(self.ncl(len(raw)))
        self.put(root_c, raw)
        bmp = bytearray((self.clusters + 7) // 8)
        for c in self.used:
            bmp[(c - 2) // 8] |= 1 << ((c - 2) % 8)
        self.put(bitmap_c, bytes(bmp))
        for i, v in enumerate(self.fatv):
            struct.pack_into("<I", self.img, self.fat_off * 512 + 4 * i, v)
        b = bytearray(512)
        b[0:3] = b"\xEB\x76\x90"
        b[3:11] = b"EXFAT   "
        struct.pack_into("<QQIIIIIIHH", b, 64, 0, self.sectors, self.fat_off, self.fat_len, self.heap_off,
                         self.clusters, root_c[0], 0x12345678, 0x0100, 0)
        b[108], b[109], b[110], b[111] = 9, self.shift, 1, 0x80
        b[510], b[511] = 0x55, 0xAA
        self.img[0:512] = b
        for s in range(1, 9):
            self.img[s * 512 + 510:s * 512 + 512] = b"\x55\xAA"
        csum = 0
        for i, x in enumerate(self.img[:11 * 512]):
            if i in (106, 107, 112):
                continue
            csum = ((csum >> 1) | ((csum & 1) << 31)) + x & 0xFFFFFFFF
        self.img[11 * 512:12 * 512] = struct.pack("<I", csum) * 128
        self.img[12 * 512:24 * 512] = self.img[0:12 * 512]


def build_exfat(path):
    x = ExFat(40000)
    root = []
    blob = data(11, 100000)
    cs = x.alloc(x.ncl(len(blob)), chain=False)             # contiguous, NoFatChain
    x.put(cs, blob)
    root.append(_file_set("contiguous.flac", 0x20, cs[0], len(blob), True))
    x.stored["/contiguous.flac"] = blob
    blob2 = data(12, 5 * 4096 + 3)
    cs2 = x.alloc(x.ncl(len(blob2)), chain=True, gap=2)     # fragmented, FAT chain
    x.put(cs2, blob2)
    root.append(_file_set("fragmented with a long name over fifteen.bin", 0x20, cs2[0], len(blob2), False))
    x.stored["/fragmented with a long name over fifteen.bin"] = blob2
    root.append(_file_set("empty", 0x20, 0, 0, False))
    x.stored["/empty"] = b""
    # subdirectory (NoFatChain) with one file
    blob3 = data(13, 777)
    cs3 = x.alloc(1, chain=False)
    x.put(cs3, blob3)
    sub_raw = _file_set("inner.txt", 0x20, cs3[0], len(blob3), True)
    sub_c = x.alloc(1, chain=False)
    x.put(sub_c, sub_raw)
    root.append(_file_set("Album", 0x10, sub_c[0], x.spc * 512, True))
    x.stored["/Album/"] = b""
    x.stored["/Album/inner.txt"] = blob3
    x.finish(root)
    with open(path, "wb") as fh:
        fh.write(x.img)
    return x.stored


def expected_lines(stored):
    out = set()
    for p, b in stored.items():
        if p.endswith("/"):
            out.add("D " + p[:-1])
        else:
            out.add("F %s %d %08x" % (p, len(b), zlib.crc32(b)))
    return out
