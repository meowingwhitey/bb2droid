# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Milenage (3GPP TS 35.206) on a plain AES-128 for the host test of ims-reg. Never copied to a
phone. The standard library has no AES, so the cipher is written out here (FIPS 197, encryption
only); TEST_SETS holds sets 1 and 2 of TS 35.208, which check both.
"""


def _xtime(a):
    a <<= 1
    return (a ^ 0x11B) & 0xFF if a & 0x100 else a


def _sbox():
    box, p, q = [0] * 256, 1, 1
    box[0] = 0x63
    while True:
        p = p ^ _xtime(p)                      # p * 3
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09                          # q / 3
        x = q ^ (((q << 1) | (q >> 7)) & 0xFF) ^ (((q << 2) | (q >> 6)) & 0xFF) \
            ^ (((q << 3) | (q >> 5)) & 0xFF) ^ (((q << 4) | (q >> 4)) & 0xFF)
        box[p] = x ^ 0x63
        if p == 1:
            break
    return box


SBOX = _sbox()


def _expand(key):
    w = [list(key[4 * i:4 * i + 4]) for i in range(4)]
    rcon = 1
    for i in range(4, 44):
        t = list(w[i - 1])
        if i % 4 == 0:
            t = [SBOX[b] for b in t[1:] + t[:1]]
            t[0] ^= rcon
            rcon = _xtime(rcon)
        w.append([a ^ b for a, b in zip(w[i - 4], t)])
    return [sum(w[4 * r:4 * r + 4], []) for r in range(11)]


def aes128(key, block):
    """One AES-128 block encryption."""
    keys = _expand(key)
    s = [a ^ b for a, b in zip(block, keys[0])]
    for rnd in range(1, 11):
        s = [SBOX[b] for b in s]
        s = [s[(i + 4 * (i % 4)) % 16] for i in range(16)]            # shift rows (column-major)
        if rnd < 10:
            out = []
            for c in range(4):
                a = s[4 * c:4 * c + 4]
                t = a[0] ^ a[1] ^ a[2] ^ a[3]
                out += [a[i] ^ t ^ _xtime(a[i] ^ a[(i + 1) % 4]) for i in range(4)]
            s = out
        s = [a ^ b for a, b in zip(s, keys[rnd])]
    return bytes(s)


def _xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def _rot(x, n):
    """Rotation to the left by n bytes (r1..r5 of TS 35.206 are multiples of 8 bits)."""
    return x[n:] + x[:n]


def _c(i):
    return bytes(15) + bytes([i])


class Milenage:
    def __init__(self, k, opc):
        self.k, self.opc = bytes(k), bytes(opc)

    def _temp(self, rand):
        return aes128(self.k, _xor(rand, self.opc))

    def f1(self, rand, sqn, amf):
        """(MAC-A, MAC-S)."""
        temp = self._temp(rand)
        in1 = sqn + amf + sqn + amf
        out1 = _xor(aes128(self.k, _xor(temp, _rot(_xor(in1, self.opc), 8))), self.opc)
        return out1[:8], out1[8:]

    def f2345(self, rand):
        """(RES, CK, IK, AK, AK*)."""
        temp = self._temp(rand)
        out = [_xor(aes128(self.k, _xor(_rot(_xor(temp, self.opc), r), _c(c))), self.opc)
               for r, c in ((0, 1), (4, 2), (8, 4), (12, 8))]
        return out[0][8:], out[1], out[2], out[0][:6], out[3][:6]

    def autn(self, rand, sqn, amf):
        mac_a, _ = self.f1(rand, sqn, amf)
        ak = self.f2345(rand)[3]
        return _xor(sqn, ak) + amf + mac_a

    def auts(self, rand, sqn_ms):
        _, mac_s = self.f1(rand, sqn_ms, bytes(2))       # TS 33.102 6.3.3: AMF* all zeros
        ak_star = self.f2345(rand)[4]
        return _xor(sqn_ms, ak_star) + mac_s

    def sqn_of_auts(self, rand, auts):
        """The SQN_MS in AUTS, or None when its MAC-S is wrong."""
        sqn_ms = _xor(auts[:6], self.f2345(rand)[4])
        return sqn_ms if self.f1(rand, sqn_ms, bytes(2))[1] == auts[6:] else None


H = bytes.fromhex
# TS 35.208 4.3, test sets 1 and 2: K, RAND, SQN, AMF, OPc, f1, f1*, f2, f3, f4, f5, f5*.
TEST_SETS = [
    dict(k=H('465b5ce8b199b49faa5f0a2ee238a6bc'), rand=H('23553cbe9637a89d218ae64dae47bf35'),
         sqn=H('ff9bb4d0b607'), amf=H('b9b9'), opc=H('cd63cb71954a9f4e48a5994e37a02baf'),
         f1=H('4a9ffac354dfafb3'), f1s=H('01cfaf9ec4e871e9'), f2=H('a54211d5e3ba50bf'),
         f3=H('b40ba9a3c58b2a05bbf0d987b21bf8cb'), f4=H('f769bcd751044604127672711c6d3441'),
         f5=H('aa689c648370'), f5s=H('451e8beca43b')),
    dict(k=H('0396eb317b6d1c36f19c1c84cd6ffd16'), rand=H('c00d603103dcee52c4478119494202e8'),
         sqn=H('fd8eef40df7d'), amf=H('af17'), opc=H('53c15671c60a4b731c55b4a441c0bde2'),
         f1=H('5df5b31807e258b0'), f1s=H('a8c016e51ef4a343'), f2=H('d3a628ed988620f0'),
         f3=H('58c433ff7a7082acd424220f2b67c556'), f4=H('21a8c1f929702adb3e738488b9f5c5da'),
         f5=H('c47783995f72'), f5s=H('30f1197061c1')),
]
# FIPS 197 appendix C.1 (AES-128)
FIPS_KEY = H('000102030405060708090a0b0c0d0e0f')
FIPS_PLAIN = H('00112233445566778899aabbccddeeff')
FIPS_CIPHER = H('69c4e0d86a7b0430d8cdb78070b4c55a')


def self_check():
    """Raises AssertionError unless AES and Milenage give the published values."""
    assert aes128(FIPS_KEY, FIPS_PLAIN) == FIPS_CIPHER, 'AES-128'
    for n, t in enumerate(TEST_SETS, 1):
        m = Milenage(t['k'], t['opc'])
        assert m.f1(t['rand'], t['sqn'], t['amf']) == (t['f1'], t['f1s']), 'f1 set %d' % n
        assert m.f2345(t['rand']) == (t['f2'], t['f3'], t['f4'], t['f5'], t['f5s']), 'f2-f5 set %d' % n


if __name__ == '__main__':
    self_check()
    print('milenage: AES-128 and TS 35.208 sets 1 and 2 match')
