#!/usr/bin/env python3
"""Convert Sony GIM textures ("MIG.00.1PSP", little-endian) to PNG.

usage: gim2png.py <file.gim>... [-o out-dir]

Chunks are (type u16, unused u16, size u32, next u32, data offset u32); 0x02 root, 0x03
picture, 0x04 image, 0x05 palette. Image and palette data start with the same 0x30-byte header:
header size, ref, format, pixel order, width, height, bpp, pitch align, height align, ...,
then at +0x1C the pixel start and at +0x20 the pixel end (relative to that header).
Formats: 0 RGBA5650, 1 RGBA5551, 2 RGBA4444, 3 RGBA8888, 4 index4, 5 index8, 6 index16,
7 index32. Pixel order 1 is the PSP's swizzle (16-byte x 8-row blocks).
"""
import os
import struct
import sys
import zlib

BPP = {0: 16, 1: 16, 2: 16, 3: 32, 4: 4, 5: 8, 6: 16, 7: 32}


def colour(fmt, v):
    if fmt == 0:
        r, g, b = v & 31, (v >> 5) & 63, (v >> 11) & 31
        return (r * 255 // 31, g * 255 // 63, b * 255 // 31, 255)
    if fmt == 1:
        r, g, b, a = v & 31, (v >> 5) & 31, (v >> 10) & 31, v >> 15
        return (r * 255 // 31, g * 255 // 31, b * 255 // 31, 255 if a else 0)
    if fmt == 2:
        return tuple(((v >> s) & 15) * 17 for s in (0, 4, 8, 12))
    return (v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24)


def unswizzle(buf, pitch, height):
    out = bytearray(len(buf))
    blocks_x = pitch // 16
    i = 0
    for by in range(0, height, 8):
        for bx in range(blocks_x):
            for row in range(8):
                y = by + row
                if y < height:
                    dst = y * pitch + bx * 16
                    out[dst:dst + 16] = buf[i:i + 16]
                i += 16
    return bytes(out)


def read_header(d, at):
    hs, ref, fmt, order, w, h, bpp, pitch_align, height_align = struct.unpack_from('<HHHHHHHHH', d, at)
    start, end = struct.unpack_from('<II', d, at + 0x1C)
    return fmt, order, w, h, pitch_align or 16, height_align or 1, d[at + start:at + end]


def values(fmt, order, w, h, pitch_align, height_align, raw):
    bits = BPP[fmt]
    pitch = -(-(w * bits // 8 if bits >= 8 else (w + 1) // 2) // pitch_align) * pitch_align
    rows = -(-h // height_align) * height_align
    if order == 1:
        raw = unswizzle(raw, pitch, rows)
    out = []
    for y in range(h):
        row = raw[y * pitch:(y + 1) * pitch]
        if bits == 4:
            for x in range(w):
                b = row[x // 2]
                out.append(b & 15 if x % 2 == 0 else b >> 4)
        else:
            n = bits // 8
            out.extend(int.from_bytes(row[x * n:(x + 1) * n], 'little') for x in range(w))
    return out


def png(path, w, h, rgba):
    def chunk(t, body):
        return struct.pack('>I', len(body)) + t + body + struct.pack('>I', zlib.crc32(t + body))
    raw = b''.join(b'\0' + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def convert(src, out_dir):
    d = open(src, 'rb').read()
    if not d.startswith(b'MIG.00.1PSP'):
        raise ValueError('not a little-endian GIM')
    image = palette = None

    def walk(off, end):
        nonlocal image, palette
        while off + 16 <= end:
            t, _, size, _, dat = struct.unpack_from('<HHIII', d, off)
            if t == 4 and image is None:
                image = read_header(d, off + dat)
            elif t == 5 and palette is None:
                palette = read_header(d, off + dat)
            elif t in (2, 3):
                walk(off + dat, off + size)
            if not size:
                break
            off += size
    walk(16, len(d))
    if image is None:
        raise ValueError('no image chunk')
    fmt, order, w, h, pa, ha, raw = image
    vals = values(fmt, order, w, h, pa, ha, raw)
    if fmt >= 4:
        pfmt, porder, pw, ph, ppa, pha, praw = palette
        pal = [colour(pfmt, v) for v in values(pfmt, 0, pw, ph, ppa, pha, praw)]
        pixels = [pal[v] if v < len(pal) else (0, 0, 0, 0) for v in vals]
    else:
        pixels = [colour(fmt, v) for v in vals]
    rgba = bytearray(c for p in pixels for c in p)
    dst = os.path.join(out_dir, os.path.splitext(os.path.basename(src))[0] + '.png')
    png(dst, w, h, rgba)
    return dst, w, h, fmt, order


if __name__ == '__main__':
    args = sys.argv[1:]
    out_dir = None
    if '-o' in args:
        i = args.index('-o')
        out_dir = args[i + 1]
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    for f in args:
        od = out_dir or os.path.dirname(f) or '.'
        os.makedirs(od, exist_ok=True)
        try:
            dst, w, h, fmt, order = convert(f, od)
            print(f'{os.path.basename(f)}: {w}x{h} fmt {fmt} order {order}')
        except Exception as e:
            print(f'{os.path.basename(f)}: FAILED {e}')
