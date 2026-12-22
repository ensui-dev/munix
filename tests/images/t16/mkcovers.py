#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Write T16's test set into CARD/COVERS (needs Pillow): JPEG pictures of several sizes and kinds, one progressive
and one CMYK (refused, with the reason on screen), and an MP3 and a FLAC with an embedded front cover (their audio
is a stub: T16 only reads the tags). Every picture shows its own file name, so the screen can be checked by eye.

Usage: mkcovers.py CARD_DIR
"""
import os
import struct
import sys

from PIL import Image, ImageDraw


def picture(w, h, label, seed):
    r = Image.linear_gradient("L").resize((w, h))
    g = Image.radial_gradient("L").resize((w, h))
    b = Image.linear_gradient("L").rotate(90 + 30 * seed).resize((w, h))
    im = Image.merge("RGB", (r, g, b))
    d = ImageDraw.Draw(im)
    s = max(1, min(w, h) // 8)
    for i in range(4):                          # stripes and a frame: scaling errors show at once
        d.rectangle([i * s, i * s, w - 1 - i * s, h - 1 - i * s], outline=(255, 255 * (i & 1), 0), width=max(1, s // 6))
    d.line([0, 0, w - 1, h - 1], fill=(255, 255, 255), width=max(1, s // 5))
    d.line([0, h - 1, w - 1, 0], fill=(0, 0, 0), width=max(1, s // 5))
    d.text((w // 10, h // 2 - 5), label, fill=(255, 255, 255))
    return im


def jpeg_bytes(im, **kw):
    import io
    b = io.BytesIO()
    im.save(b, "JPEG", **kw)
    return b.getvalue()


def syncsafe(n):
    return bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])


def main():
    out = os.path.join(sys.argv[1], "COVERS")
    os.makedirs(out, exist_ok=True)
    files = {
        "01_SMALL.JPG": jpeg_bytes(picture(150, 150, "01 150X150", 0), quality=90, subsampling=0),
        "02_500.JPG": jpeg_bytes(picture(500, 500, "02 500 4:2:0", 1), quality=85, subsampling=2),
        "03_1400.JPG": jpeg_bytes(picture(1400, 1400, "03 1400 RST", 2), quality=85, subsampling=2,
                                  restart_marker_blocks=4),
        "04_WIDE.JPG": jpeg_bytes(picture(800, 300, "04 800X300", 3), quality=85, subsampling=1),
        "05_GRAY.JPG": jpeg_bytes(picture(300, 300, "05 GREY", 4).convert("L"), quality=85),
        "06_PROG.JPG": jpeg_bytes(picture(400, 400, "06 PROGRESSIVE", 5), quality=85, progressive=True),
        "09_CMYK.JPG": jpeg_bytes(picture(200, 200, "09 CMYK", 6).convert("CMYK"), quality=85),
    }
    # an MP3: ID3v2.3 with a title and the front cover, then a few silent MPEG-1 layer III frame headers
    cover = jpeg_bytes(picture(600, 600, "07 MP3 APIC", 7), quality=85, subsampling=2)
    apic = b"\0image/jpeg\0\3cover\0" + cover
    title = b"\0T16 MP3"
    frames = b"TIT2" + struct.pack(">IH", len(title), 0) + title + b"APIC" + struct.pack(">IH", len(apic), 0) + apic
    tag = b"ID3\3\0\0" + syncsafe(len(frames) + 256) + frames + bytes(256)
    files["07_EMBED.MP3"] = tag + (b"\xff\xfb\x90\x00" + bytes(413)) * 8
    # a FLAC: STREAMINFO, VORBIS_COMMENT, PICTURE (front cover), then stub frame bytes
    cover = jpeg_bytes(picture(1000, 1000, "08 FLAC PICTURE", 8), quality=85, subsampling=2)
    si = bytes([0x00]) + struct.pack(">I", 34)[1:] + bytes(34)
    vendor = b"munix t16"
    vc = struct.pack("<I", len(vendor)) + vendor + struct.pack("<I", 1) + struct.pack("<I", 13) + b"TITLE=T16 FLA"
    vcb = bytes([0x04]) + struct.pack(">I", len(vc))[1:] + vc
    mime, desc = b"image/jpeg", b"front"
    pic = struct.pack(">II", 3, len(mime)) + mime + struct.pack(">I", len(desc)) + desc + \
        struct.pack(">IIIII", 1000, 1000, 24, 0, len(cover)) + cover
    pb = bytes([0x86]) + struct.pack(">I", len(pic))[1:] + pic
    files["08_EMBED.FLAC"] = b"fLaC" + si + vcb + pb + b"\xff\xf8" + bytes(1000)
    for name, data in files.items():
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)
    print("%d files in %s" % (len(files), out))


if __name__ == "__main__":
    main()
