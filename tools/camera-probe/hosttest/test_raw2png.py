#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of raw2png.py and of the frame-layout constants the camera HAL relies on.

Run: python3 -I tools/camera-probe/hosttest/test_raw2png.py
"""
import os
import random
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import raw2png  # noqa: E402


def bars_rows(width, height, order):
    """A Bayer frame of 8 vertical colour bars (white, yellow, cyan, green, magenta, red, blue, black)."""
    colours = [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)]
    rows = []
    for y in range(height):
        row = []
        for x in range(width):
            c = colours[min(x * 8 // width, 7)]
            ch = raw2png.phase_index(order, y, x)
            row.append(64 + c[ch] * 900)
        rows.append(row)
    return rows


class Layout(unittest.TestCase):
    """The numbers of camera-v4l2-interface.md sections 3 and 4."""

    def test_strides(self):
        self.assertEqual(raw2png.mipi10_stride(1640), 2056)
        self.assertEqual(raw2png.mipi10_stride(3280), 4104)
        self.assertEqual(raw2png.mipi10_stride(1612), 2016)

    def test_sizes(self):
        self.assertEqual(raw2png.mipi10_stride(1640) * 926, 1903856)
        self.assertEqual(raw2png.mipi10_stride(3280) * 2464, 10112256)
        self.assertEqual(raw2png.mipi10_stride(3280) * 1852, 7600608)
        self.assertEqual(raw2png.mipi10_stride(1612) * 1208, 2435328)

    def test_vfe_words_per_line(self):
        # the VFE writes 64-bit words: ceil(width * 5 / 32) words = the stride
        for w in (1640, 3280, 1612):
            self.assertEqual(-(-w * 5 // 32) * 8, raw2png.mipi10_stride(w))

    def test_fourcc(self):
        def fourcc(s):
            return struct.unpack('<I', s.encode())[0]
        self.assertEqual(fourcc('pgAA'), 0x41416770)
        self.assertEqual(fourcc('pBAA'), 0x41414270)
        self.assertEqual(fourcc('pGAA'), 0x41414770)
        self.assertEqual(fourcc('pRAA'), 0x41415270)

    def test_frame_intervals(self):
        # line_length x frame_length / vt pixel clock (BB10's mode tables)
        modes = [(0x1122, 0x0427, 280e6, 60.06), (0x1175, 0x0a32, 280e6, 24.0),
                 (0x1175, 0x0828, 280e6, 30.0), (0x0934, 0x054b, 95e6, 29.76)]
        for llp, fll, clk, fps in modes:
            self.assertAlmostEqual(clk / (llp * fll), fps, delta=0.01)


class Packing(unittest.TestCase):
    def test_mipi10_known_bytes(self):
        # pixels 0x3FF, 0x000, 0x155, 0x2AA -> high bytes FF 00 55 AA, low bits 11 00 01 10 -> 0b10010011
        data = raw2png.pack_mipi10([[0x3FF, 0x000, 0x155, 0x2AA]], 4)
        self.assertEqual(data[:5], bytes([0xFF, 0x00, 0x55, 0xAA, 0x93]))
        self.assertEqual(len(data), 8)
        self.assertEqual(raw2png.unpack_line(data, 0, 4, 'mipi10'), [0x3FF, 0x000, 0x155, 0x2AA])

    def test_mipi10_round_trip(self):
        rnd = random.Random(7)
        for w in (4, 8, 1612, 1640):
            rows = [[rnd.randrange(1024) for _ in range(w)] for _ in range(3)]
            data = raw2png.pack_mipi10(rows, w)
            self.assertEqual(len(data), raw2png.mipi10_stride(w) * 3)
            self.assertEqual(raw2png.unpack(data, w, 3, raw2png.mipi10_stride(w), 'mipi10'), rows)

    def test_qcom10_stride(self):
        # the pix path: 6 pixels per 64-bit word, lines padded to 16 bytes (128-bit write-master units)
        self.assertEqual(raw2png.default_stride(1612, 'qcom10'), 2160)
        self.assertEqual(raw2png.default_stride(1640, 'qcom10'), 2192)
        self.assertEqual(raw2png.default_stride(3280, 'qcom10'), 4384)
        self.assertEqual(raw2png.default_stride(1612, 'qcom10') * 1208, 2609280)
        self.assertEqual(raw2png.default_stride(3280, 'qcom10') * 2464, 10802176)

    def test_plain16_and_qcom10(self):
        vals = [1, 2, 1023, 512, 0, 77, 300]
        p16 = b''.join(struct.pack('<H', v) for v in vals) + b'\0\0'
        self.assertEqual(raw2png.unpack_line(p16, 0, 7, 'plain16'), vals)
        word = sum(v << (10 * i) for i, v in enumerate(vals[:6]))
        q = struct.pack('<Q', word) + struct.pack('<Q', vals[6])
        self.assertEqual(raw2png.unpack_line(q, 0, 7, 'qcom10'), vals)

    def test_width_not_multiple_of_4(self):
        with self.assertRaises(ValueError):
            raw2png.pack_mipi10([[0] * 6], 6)

    def test_short_file(self):
        with self.assertRaises(ValueError):
            raw2png.unpack(b'\0' * 100, 1640, 926, 2056, 'mipi10')


class Demosaic(unittest.TestCase):
    def test_bars_colours_each_order(self):
        w, h = 64, 8
        for order in raw2png.ORDERS:
            data = raw2png.pack_mipi10(bars_rows(w, h, order), w)
            with tempfile.TemporaryDirectory() as d:
                out = os.path.join(d, 'o.png')
                pw, ph, _ = raw2png.convert(data, w, h, raw2png.mipi10_stride(w), 'mipi10', order, 64, 'none',
                                            False, out)
                self.assertEqual((pw, ph), (32, 4))
                rw, rh, rows = raw2png.read_png(out)
                self.assertEqual((rw, rh), (32, 4))
                # bar k covers half-width pixels 4k..4k+3: check the middle of each
                expect = [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)]
                for k, c in enumerate(expect):
                    px = rows[1][3 * (4 * k + 2):3 * (4 * k + 2) + 3]
                    got = tuple(1 if v > 200 else 0 if v < 30 else -1 for v in px)
                    self.assertEqual(got, c, '%s bar %d: %r' % (order, k, tuple(px)))

    def test_wrong_order_differs(self):
        w, h = 64, 8
        data = raw2png.pack_mipi10(bars_rows(w, h, 'GRBG'), w)
        with tempfile.TemporaryDirectory() as d:
            raw2png.convert(data, w, h, raw2png.mipi10_stride(w), 'mipi10', 'GRBG', 64, 'none', False,
                            os.path.join(d, 'a.png'))
            raw2png.convert(data, w, h, raw2png.mipi10_stride(w), 'mipi10', 'RGGB', 64, 'none', False,
                            os.path.join(d, 'b.png'))
            self.assertNotEqual(raw2png.read_png(os.path.join(d, 'a.png'))[2],
                                raw2png.read_png(os.path.join(d, 'b.png'))[2])

    def test_full_size(self):
        w, h = 16, 4
        data = raw2png.pack_mipi10(bars_rows(w, h, 'BGGR'), w)
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, 'f.png')
            pw, ph, _ = raw2png.convert(data, w, h, raw2png.mipi10_stride(w), 'mipi10', 'BGGR', 64, 'none', True, out)
            self.assertEqual((pw, ph), (16, 4))
            self.assertEqual(raw2png.read_png(out)[0], 16)

    def test_stats_like_driver(self):
        w, h = 8, 16
        rows = [[(y % 2) * 2 + (x % 2) + 100 for x in range(w)] for y in range(h)]
        means, lo, hi = raw2png.stats(rows, w, h)
        self.assertEqual(means, [100, 101, 102, 103])
        self.assertEqual((lo, hi), (100, 103))


class Cli(unittest.TestCase):
    def test_all_orders_and_stats(self):
        w, h = raw2png.SENSORS['front'][:2]
        rows = bars_rows(w, 8, 'GRBG') * (h // 8)
        data = raw2png.pack_mipi10(rows, w)
        with tempfile.TemporaryDirectory() as d:
            raw = os.path.join(d, 'f.raw')
            open(raw, 'wb').write(data)
            self.assertEqual(raw2png.main([raw, '--sensor', 'front', '--stats']), 0)
            self.assertEqual(raw2png.main([raw, os.path.join(d, 'o'), '--sensor', 'front', '--all-orders']), 0)
            for o in raw2png.ORDERS:
                self.assertTrue(os.path.exists(os.path.join(d, 'o-%s.png' % o)))


if __name__ == '__main__':
    unittest.main(verbosity=1)
