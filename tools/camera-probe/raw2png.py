#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Turn a raw Bayer frame from the Q20 camera capture into a PNG.

The kernel's test node (/proc/q20_cam_frame) and the V4L2 nodes deliver
10-bit Bayer in MIPI CSI-2 RAW10 packing: 4 pixels in 5 bytes, bytes 0..3
the high 8 bits of pixels 0..3, byte 4 their low 2 bits (pixel 0 in bits
1..0).  Lines are padded to a multiple of 8 bytes.

    raw2png.py frame.raw out.png --width 1640 --height 926
    raw2png.py frame.raw out.png --sensor rear            (1640x926, GRBG)
    raw2png.py frame.raw out.png --sensor front           (1612x1208, GRBG)
    raw2png.py frame.raw out.png --sensor rear-full       (3280x2464)
    raw2png.py frame.raw out --sensor front --all-orders  (out-RGGB.png ... : find the order)
    raw2png.py frame.raw --sensor front --stats           (numbers only, no PNG)

Other packings: --packing plain16 (16-bit little endian per pixel) or qcom10
(6 pixels in a 64-bit little-endian word, lines padded to 16 bytes: the
layout of the driver's pix path, the default path, and of
its QCOM-packed V4L2 formats QB10/QG10/Qg10/QR10).  The demosaic is the simplest one: each 2x2 Bayer cell becomes one RGB
pixel (half the width and height), after the black level, grey-world white
balance (--wb gray, or --wb none) and a 2.2 gamma.  --full gives a bilinear
demosaic at full size (slower).

Python 3 standard library only (a full-size 8 MP frame takes a minute or so).
"""
import argparse
import os
import struct
import sys
import zlib

SENSORS = {
    # name: (width, height, Bayer order at (0,0)); the order is confirmed by the colour-bar frame
    'rear': (1640, 926, 'GRBG'),
    'rear-full': (3280, 2464, 'GRBG'),
    'rear-16x9': (3280, 1852, 'GRBG'),
    'front': (1612, 1208, 'GRBG'),
}
ORDERS = ('RGGB', 'GRBG', 'GBRG', 'BGGR')


def mipi10_stride(width):
    """Bytes per line as the driver lays it out: ceil(width * 10 / 8), rounded up to 8."""
    return ((width * 10 + 7) // 8 + 7) // 8 * 8


def unpack_line(data, off, width, packing):
    """One line of 10-bit values (a list)."""
    out = [0] * width
    if packing == 'mipi10':
        for g in range(0, width, 4):
            b = data[off + (g // 4) * 5: off + (g // 4) * 5 + 5]
            if len(b) < 5:
                break
            lo = b[4]
            for i in range(min(4, width - g)):
                out[g + i] = (b[i] << 2) | ((lo >> (2 * i)) & 3)
    elif packing == 'plain16':
        for x in range(width):
            p = off + 2 * x
            out[x] = (data[p] | (data[p + 1] << 8)) & 0x3FF
    elif packing == 'qcom10':
        for g in range(0, width, 6):
            p = off + (g // 6) * 8
            w = struct.unpack_from('<Q', data, p)[0]
            for i in range(min(6, width - g)):
                out[g + i] = (w >> (10 * i)) & 0x3FF
    else:
        raise ValueError('unknown packing %s' % packing)
    return out


def default_stride(width, packing):
    if packing == 'mipi10':
        return mipi10_stride(width)
    if packing == 'plain16':
        return (width * 2 + 7) // 8 * 8
    return ((width + 5) // 6 * 8 + 15) // 16 * 16


def unpack(data, width, height, stride, packing):
    need = stride * (height - 1) + default_stride(width, packing)
    if len(data) < need:
        raise ValueError('file has %d bytes, %dx%d with stride %d needs %d' % (len(data), width, height, stride, need))
    return [unpack_line(data, y * stride, width, packing) for y in range(height)]


def pack_mipi10(rows, width):
    """The inverse of unpack (for tests): rows of 10-bit values -> bytes with the driver's stride."""
    if width % 4:
        raise ValueError('MIPI RAW10 packs 4 pixels at a time: width %d' % width)
    stride = mipi10_stride(width)
    out = bytearray()
    for row in rows:
        line = bytearray()
        for g in range(0, width, 4):
            px = list(row[g:g + 4]) + [0] * (4 - len(row[g:g + 4]))
            line += bytes(p >> 2 for p in px)
            line.append(sum((p & 3) << (2 * i) for i, p in enumerate(px)))
        line += b'\0' * (stride - len(line))
        out += line
    return bytes(out)


def phase_index(order, y, x):
    """Colour (0 R, 1 G, 2 B) of the pixel at (y, x) for a Bayer order string."""
    c = order[(y & 1) * 2 + (x & 1)]
    return {'R': 0, 'G': 1, 'B': 2}[c]


def stats(px, width, height, black=0):
    """Means of the four 2x2 phases (the driver's /proc line uses every 8th line pair), min, max."""
    s = [0, 0, 0, 0]
    n = [0, 0, 0, 0]
    lo, hi = 1023, 0
    for y in range(0, height - 1, 8):
        for i in range(2):
            row = px[y + i]
            for x in range(0, width - 1, 2):
                a, b = row[x], row[x + 1]
                s[i * 2] += a
                s[i * 2 + 1] += b
                n[i * 2] += 1
                n[i * 2 + 1] += 1
                lo = min(lo, a, b)
                hi = max(hi, a, b)
    means = [s[k] // n[k] if n[k] else 0 for k in range(4)]
    return means, lo, hi


def wb_gains(px, width, height, order, black, mode):
    if mode == 'none':
        return (1.0, 1.0, 1.0)
    acc = [0.0, 0.0, 0.0]
    cnt = [0, 0, 0]
    for y in range(0, height, 4):
        row = px[y]
        for x in range(0, width, 4):
            c = phase_index(order, y, x)
            acc[c] += max(row[x] - black, 0)
            cnt[c] += 1
            c = phase_index(order, y, x + 1)
            if x + 1 < width:
                acc[c] += max(row[x + 1] - black, 0)
                cnt[c] += 1
        if y + 1 < height:
            row = px[y + 1]
            for x in range(0, width, 4):
                c = phase_index(order, y + 1, x)
                acc[c] += max(row[x] - black, 0)
                cnt[c] += 1
    m = [acc[i] / cnt[i] if cnt[i] else 1.0 for i in range(3)]
    if min(m) <= 0:
        return (1.0, 1.0, 1.0)
    return (min(max(m[1] / m[0], 0.25), 8.0), 1.0, min(max(m[1] / m[2], 0.25), 8.0))


def gamma_lut(black, gains, maxval=1023):
    luts = []
    for g in gains:
        lut = []
        scale = g / float(maxval - black)
        for v in range(1024):
            x = max(v - black, 0) * scale
            x = min(max(x, 0.0), 1.0)
            lut.append(int(round(255 * (x ** (1 / 2.2)))))
        luts.append(lut)
    return luts


def demosaic_half(px, width, height, order, luts):
    """2x2 cells -> one RGB pixel each (the two greens averaged)."""
    rows = []
    for y in range(0, height - 1, 2):
        r0, r1 = px[y], px[y + 1]
        line = bytearray()
        for x in range(0, width - 1, 2):
            v = [0, 0, 0]
            cnt = [0, 0, 0]
            for dy, row in ((0, r0), (1, r1)):
                for dx in (0, 1):
                    c = phase_index(order, y + dy, x + dx)
                    v[c] += row[x + dx]
                    cnt[c] += 1
            line += bytes((luts[0][v[0] // cnt[0]], luts[1][v[1] // cnt[1]], luts[2][v[2] // cnt[2]]))
        rows.append(bytes(line))
    return rows, width // 2, height // 2


def demosaic_bilinear(px, width, height, order, luts):
    def at(y, x):
        y = min(max(y, 0), height - 1)
        x = min(max(x, 0), width - 1)
        return px[y][x]
    rows = []
    for y in range(height):
        line = bytearray()
        for x in range(width):
            c = phase_index(order, y, x)
            rgb = [0, 0, 0]
            rgb[c] = px[y][x]
            for other in (0, 1, 2):
                if other == c:
                    continue
                acc = 0
                n = 0
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        if (dy or dx) and phase_index(order, y + dy, x + dx) == other:
                            acc += at(y + dy, x + dx)
                            n += 1
                rgb[other] = acc // n if n else 0
            line += bytes((luts[0][rgb[0]], luts[1][rgb[1]], luts[2][rgb[2]]))
        rows.append(bytes(line))
    return rows, width, height


def write_png(path, rows, width, height):
    raw = b''.join(b'\0' + r for r in rows)

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6))
    png += chunk(b'IEND', b'')
    with open(path, 'wb') as f:
        f.write(png)


def read_png(path):
    """Minimal reader for the PNGs this file writes (tests): (width, height, rows of RGB bytes)."""
    data = open(path, 'rb').read()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    p = 8
    idat = b''
    w = h = 0
    while p < len(data):
        n = struct.unpack('>I', data[p:p + 4])[0]
        tag = data[p + 4:p + 8]
        body = data[p + 8:p + 8 + n]
        crc = struct.unpack('>I', data[p + 8 + n:p + 12 + n])[0]
        assert crc == zlib.crc32(tag + body) & 0xFFFFFFFF
        if tag == b'IHDR':
            w, h = struct.unpack('>II', body[:8])
        elif tag == b'IDAT':
            idat += body
        p += 12 + n
    raw = zlib.decompress(idat)
    rows = []
    for y in range(h):
        line = raw[y * (3 * w + 1):(y + 1) * (3 * w + 1)]
        assert line[0] == 0
        rows.append(line[1:])
    return w, h, rows


def convert(data, width, height, stride, packing, order, black, wb, full, out):
    px = unpack(data, width, height, stride, packing)
    gains = wb_gains(px, width, height, order, black, wb)
    luts = gamma_lut(black, gains)
    if full:
        rows, w, h = demosaic_bilinear(px, width, height, order, luts)
    else:
        rows, w, h = demosaic_half(px, width, height, order, luts)
    write_png(out, rows, w, h)
    return w, h, gains


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument('raw')
    ap.add_argument('out', nargs='?', help='PNG file (with --all-orders: a prefix)')
    ap.add_argument('--sensor', choices=sorted(SENSORS))
    ap.add_argument('--width', type=int)
    ap.add_argument('--height', type=int)
    ap.add_argument('--stride', type=int, help='bytes per line (default: the driver layout of the packing)')
    ap.add_argument('--packing', default='mipi10', choices=('mipi10', 'plain16', 'qcom10'))
    ap.add_argument('--order', choices=ORDERS)
    ap.add_argument('--all-orders', action='store_true', help='one PNG per Bayer order: OUT-RGGB.png ...')
    ap.add_argument('--black', type=int, default=64, help='black level in 10-bit units (default 64)')
    ap.add_argument('--wb', default='gray', choices=('gray', 'none'))
    ap.add_argument('--full', action='store_true', help='bilinear demosaic at full size (slow)')
    ap.add_argument('--stats', action='store_true', help='print the phase means as the driver does')
    a = ap.parse_args(argv)
    width, height, order = SENSORS.get(a.sensor, (None, None, None))
    width = a.width or width
    height = a.height or height
    order = a.order or order or 'GRBG'
    if not width or not height:
        ap.error('give --sensor or --width and --height')
    stride = a.stride or default_stride(width, a.packing)
    data = open(a.raw, 'rb').read()
    if a.stats or not a.out:
        px = unpack(data, width, height, stride, a.packing)
        means, lo, hi = stats(px, width, height)
        print('%s: %dx%d stride %d %s: phase means (0,0) %d (0,1) %d (1,0) %d (1,1) %d, min %d max %d, first bytes %s'
              % (os.path.basename(a.raw), width, height, stride, a.packing, means[0], means[1], means[2], means[3],
                 lo, hi, data[:16].hex()))
        if not a.out:
            return 0
    for o in (ORDERS if a.all_orders else (order,)):
        out = '%s-%s.png' % (a.out[:-4] if a.out.endswith('.png') else a.out, o) if a.all_orders else a.out
        w, h, gains = convert(data, width, height, stride, a.packing, o, a.black, a.wb, a.full, out)
        print('%s: %dx%d %s, white balance R %.2f B %.2f' % (out, w, h, o, gains[0], gains[2]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
