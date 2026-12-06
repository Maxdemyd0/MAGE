#!/usr/bin/env python3
"""Recompresses the 8-bit RGB PNGs written by MAGE_CityShowcase (stored deflate) with zlib level 9
and PNG sub-filtering. Usage: png_recompress.py in.png out.png"""
import struct, sys, zlib

def read(path):
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n, t = struct.unpack(">I4s", d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if t == b"IHDR": w, h = struct.unpack(">II", body[:8])
        if t == b"IDAT": idat += body
        pos += 12 + n
    return w, h, zlib.decompress(idat)

def write(path, w, h, raw):
    stride = w * 3 + 1
    out = bytearray()
    for y in range(h):
        row = raw[y * stride + 1:(y + 1) * stride]
        out.append(1)  # Sub filter
        prev = bytes(3)
        filt = bytearray(len(row))
        for i in range(len(row)):
            filt[i] = (row[i] - (row[i - 3] if i >= 3 else 0)) & 255
        out += filt
    def chunk(t, b): return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(out), 9)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)

w, h, raw = read(sys.argv[1])
write(sys.argv[2], w, h, raw)
