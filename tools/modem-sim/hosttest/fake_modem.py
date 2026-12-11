# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""A simulated modem for the host test of qmi-query. Never copied to a phone.

It writes a shared-memory image laid out as Linux 3.4's smd.c and smd_private.h expect (version
words, heap information, the item table, the SMD channel table, the two half-channel headers and
the FIFO item of each channel) into a regular file, and a 4 KiB file for the IPC register. A
thread then plays the modem's side of one channel: it reads the packets the program writes into
the application processor's half, answers the QMI requests of the allow-list from fixed data,
and can send indications to clients that are not the program's. Values shaped like identifiers
are built at run time and planted where the program must not print them.
"""

import mmap
import os
import socket
import struct
import threading
import time

SMEM_SIZE = 0x200000
TOC = 0xD0
HEAP = 0x2100
HALF = 20
PKT_HEADER = 20


def planted(seed, count):
    """A digit string of the given length, made at run time (the source holds no such run)."""
    return ''.join(str((seed + 7 * i) % 10) for i in range(count))


IMEI_LIKE = planted(3, 15)
ICCID_LIKE = planted(8, 19)
PHONE_LIKE = planted(5, 11)
PLANTED = (IMEI_LIKE, ICCID_LIKE, PHONE_LIKE)
CELL_ID = 0x0ABCDEF1            # nine decimal digits
PCSCF6 = bytes([0x20, 0x01, 0x0D, 0xB8]) + bytes(11) + b'\x05'   # documentation prefix (RFC 3849)

# (index = cid, name, xfer): xfer 1 stream, 2 packet.
CHANNELS = [(0, 'DS', 1), (1, 'DIAG', 2), (3, 'DATA1', 1), (7, 'DATA5_CNTL', 2), (8, 'DATA6_CNTL', 2),
            (9, 'DATA7_CNTL', 2), (10, 'DATA8_CNTL', 2), (11, 'DATA9_CNTL', 2), (12, 'DATA12_CNTL', 2),
            (13, 'DATA13_CNTL', 2), (14, 'DATA14_CNTL', 2), (15, 'DATA15_CNTL', 2), (16, 'DATA16_CNTL', 2),
            (17, 'IPCRTR', 2)]
FIFO = 8192                     # each half


def tlv(t, value):
    return struct.pack('<BH', t, len(value)) + value


def result_ok():
    return tlv(0x02, struct.pack('<HH', 0, 0))


def result_fail(error):
    return tlv(0x02, struct.pack('<HH', 1, error))


def qmux(svc, client, sdu):
    return struct.pack('<BHBBB', 0x01, 5 + len(sdu), 0x80, svc, client) + sdu


def ctl_frame(flags, txn, msg, tlvs):
    return qmux(0, 0, struct.pack('<BBHH', flags, txn, msg, len(tlvs)) + tlvs)


def svc_frame(svc, client, flags, txn, msg, tlvs):
    return qmux(svc, client, struct.pack('<BHHH', flags, txn, msg, len(tlvs)) + tlvs)


class Image:
    """The shared-memory image file and the offsets of every channel."""

    def __init__(self, path, ipc_path, closed=False):
        self.path, self.ipc_path = path, ipc_path
        data = bytearray(SMEM_SIZE)
        struct.pack_into('<I', data, 0x40 + 4 * 8, 0x000B0000)
        struct.pack_into('<I', data, 0x40 + 4 * 9, 0x000B0000)
        cursor = HEAP

        def alloc(item, size):
            nonlocal cursor
            struct.pack_into('<4I', data, TOC + 16 * item, 1, cursor, size, 0)
            off = cursor
            cursor += (size + 7) & ~7
            return off

        table = alloc(13, 64 * 32)
        self.ch = {}
        for n, name, xfer in CHANNELS:
            e = table + 32 * n
            data[e:e + len(name)] = name.encode()
            struct.pack_into('<3I', data, e + 20, n, 0 | xfer << 8, 1)
            info = alloc(14 + n, 2 * HALF)
            fifo = alloc(338 + n, 2 * FIFO)
            state = 0 if closed and name == 'DATA5_CNTL' else 2
            struct.pack_into('<I', data, info, 2)
            struct.pack_into('<I', data, info + HALF, state)
            self.ch[name] = {'send': info, 'recv': info + HALF, 'tx': fifo, 'rx': fifo + FIFO}
        struct.pack_into('<4I', data, 0xC0, 1, cursor, SMEM_SIZE - cursor, 0)
        with open(path, 'wb') as f:
            f.write(data)
        with open(ipc_path, 'wb') as f:
            f.write(bytes(4096))

    def snapshot(self):
        with open(self.path, 'rb') as f:
            return f.read()

    def allowed_offsets(self, name):
        """Byte offsets either side may write for one channel."""
        c = self.ch[name]
        allowed = set(range(c['tx'], c['tx'] + 2 * FIFO))
        for half in (c['send'], c['recv']):
            allowed.update((half + 8, half + 9))                # fHEAD, fTAIL
            allowed.update(range(half + 12, half + 20))         # tail, head
        return allowed


class Modem(threading.Thread):
    """Plays the modem's side of one channel until stop() is called."""

    def __init__(self, image, channel='DATA5_CNTL', mode='normal', start_at=0):
        super().__init__(daemon=True)
        self.image, self.mode = image, mode
        self.c = image.ch[channel]
        self.requests = []       # (svc, client, msg) in order
        self.mode_requests = []  # TLV bodies of NAS set system selection preference
        self.notifies = 0
        self.clients = {}
        self.held = set()        # (service, client) given out and not released yet
        self.next_client = 5     # the clients BB10 had are 1-4
        self.call_up = mode not in ('nocall', 'noeffect', 'ims-modify-fail')   # BB10 left a call up on this port
        self.made = {}           # profiles made by create profile (non-persistent): index -> TLVs set
        self.next_profile = 3    # the stored ones are 1 and 2
        self.profile_bodies = [] # (message, TLV body) of create, modify and delete profile
        self.foreign = []        # modify or delete of a profile not made here (must stay empty)
        self.call_profile = 0    # the profile the call was started with
        self.qos = False         # WDA data format: QoS header (the phone reports yes on DATA5)
        self.handle = 0
        self.halt = threading.Event()
        self.error = None
        self.f = open(image.path, 'r+b')
        self.m = mmap.mmap(self.f.fileno(), SMEM_SIZE)
        self.fi = open(image.ipc_path, 'r+b')
        self.mi = mmap.mmap(self.fi.fileno(), 4096)
        if start_at:
            for half in (self.c['send'], self.c['recv']):
                struct.pack_into('<II', self.m, half + 12, start_at, start_at)

    # --- FIFO helpers -------------------------------------------------------------------
    def word(self, off):
        return struct.unpack_from('<I', self.m, off)[0]

    def put(self, data):
        """Writes one packet into the modem's half and moves its head."""
        recv, rx, mask = self.c['recv'], self.c['rx'], FIFO - 1
        head, tail = self.word(recv + 16), self.word(recv + 12)
        packet = struct.pack('<5I', len(data), 0, 0, 0, 0) + data
        if mask - ((head - tail) & mask) < len(packet):
            return False
        for i, b in enumerate(packet):
            self.m[rx + ((head + i) & mask)] = b
        struct.pack_into('<I', self.m, recv + 16, (head + len(packet)) & mask)
        self.m[recv + 8] = 1
        return True

    def put_raw(self, data):
        recv, rx, mask = self.c['recv'], self.c['rx'], FIFO - 1
        head = self.word(recv + 16)
        for i, b in enumerate(data):
            self.m[rx + ((head + i) & mask)] = b
        struct.pack_into('<I', self.m, recv + 16, (head + len(data)) & mask)

    def take(self):
        """Reads one packet the program wrote, or None."""
        send, tx, mask = self.c['send'], self.c['tx'], FIFO - 1
        head, tail = self.word(send + 16), self.word(send + 12)
        if ((head - tail) & mask) < PKT_HEADER:
            return None
        hdr = bytes(self.m[tx + ((tail + i) & mask)] for i in range(PKT_HEADER))
        length = struct.unpack('<I', hdr[:4])[0]
        if hdr[4:] != bytes(16) or ((head - tail) & mask) < PKT_HEADER + length:
            raise AssertionError('the program wrote something that is not a packet')
        data = bytes(self.m[tx + ((tail + PKT_HEADER + i) & mask)] for i in range(length))
        struct.pack_into('<I', self.m, send + 12, (tail + PKT_HEADER + length) & mask)
        self.m[self.c['recv'] + 9] = 1
        return data

    # --- content --------------------------------------------------------------------------
    def indication(self):
        """An indication to a client BB10 had, carrying identifier-shaped values."""
        tlvs = tlv(0x10, PHONE_LIKE.encode()) + tlv(0x1E, struct.pack('<I', CELL_ID))
        return svc_frame(3, 1, 0x04, 0, 0x0051, tlvs)

    def stale(self):
        self.put(self.indication())
        self.put(svc_frame(11, 2, 0x04, 0, 0x0032, tlv(0x10, ICCID_LIKE.encode())))
        self.put(svc_frame(1, 3, 0x04, 0, 0x0001, bytes(5000)))       # longer than the program keeps

    def answer(self, data):
        if len(data) < 6 or data[0] != 0x01 or struct.unpack('<H', data[1:3])[0] != len(data) - 1:
            raise AssertionError('not a QMUX frame')
        svc, client = data[4], data[5]
        if svc == 0:
            flags, txn, msg, length = struct.unpack('<BBHH', data[6:12])
            body = data[12:12 + length]
        else:
            flags, txn, msg, length = struct.unpack('<BHHH', data[6:13])
            body = data[13:13 + length]
        if flags != 0 or len(body) != length:
            raise AssertionError('not a request')
        self.requests.append((svc, client, msg))
        if self.mode == 'silent':
            return
        self.put(self.indication())
        if svc == 0:
            self.put(ctl_frame(0x01, txn, msg, self.ctl(msg, body)))
            return
        if self.clients.get(svc) != client:
            self.put(svc_frame(svc, client, 0x02, txn, msg, result_fail(0x0022)))
            return
        self.put(svc_frame(svc, client, 0x02, txn, msg, self.service(svc, msg, body)))

    def ctl(self, msg, body):
        if msg == 0x0021:
            services = [(0, 1, 5), (1, 1, 12), (2, 1, 7), (3, 1, 25), (5, 1, 8), (9, 2, 6), (11, 1, 14),
                        (12, 1, 3), (224, 2, 9)]
            value = bytes([len(services)]) + b''.join(struct.pack('<BHH', *s) for s in services)
            return result_ok() + tlv(0x01, value) + tlv(0x10, ('build ' + IMEI_LIKE).encode())
        if msg == 0x0022:
            svc = body[3]
            if self.mode == 'no-uim-client' and svc == 0x0B:
                return result_fail(0x0005)
            self.held.add((svc, self.next_client))
            self.clients[svc] = self.next_client
            self.next_client += 1
            return result_ok() + tlv(0x01, bytes([svc, self.clients[svc]]))
        if msg == 0x0027:                 # sync: every client released, BB10's call drops
            self.clients = {}
            self.held = set()
            self.call_up = False
            return result_ok()
        if msg == 0x0023:
            svc, client = body[3], body[4]
            if (svc, client) in self.held:
                self.held.discard((svc, client))
                if self.clients.get(svc) == client:
                    del self.clients[svc]
                return result_ok()
            return result_fail(0x0005)
        return result_fail(0x0001)

    def service(self, svc, msg, body=b""):
        if (svc, msg) == (2, 0x002D):
            return result_ok() + tlv(0x01, b'\x00') + tlv(0x11, b'\x00')
        if (svc, msg) == (2, 0x0020):
            value = struct.pack('<IIBBB', 50000000, 100000000, 3, 2, 3) + bytes([4, 5, 8])
            return result_ok() + tlv(0x01, value)
        if (svc, msg) == (3, 0x0024):
            if self.mode == 'nas-fail':
                return result_fail(0x0010)
            plmn = struct.pack('<HHB', 1, 1, 14) + ('Op ' + PHONE_LIKE).encode()
            return (result_ok() + tlv(0x01, bytes([1, 1, 1, 2, 1, 8])) + tlv(0x10, b'\x01') +
                    tlv(0x11, bytes([1, 11])) + tlv(0x12, plmn) + tlv(0x1D, struct.pack('<H', 4660)) +
                    tlv(0x1E, struct.pack('<I', CELL_ID)))
        if (svc, msg) == (2, 0x002E):
            self.mode_requests.append(body)
            return result_ok()
        if (svc, msg) == (3, 0x0033):
            self.mode_requests.append(body)
            return result_ok()
        if (svc, msg) == (3, 0x0034):
            return (result_ok() + tlv(0x11, struct.pack('<H', 0x1C)) + tlv(0x16, b'\x00') +
                    tlv(0x18, struct.pack('<I', 2)) + tlv(0x1F, struct.pack('<I', 1)))
        if (svc, msg) == (3, 0x004D):
            # WCDMA in service, LTE refused (reject domain PS, cause 15); location fields planted
            wcdma = (bytes([1, 3, 1, 3, 1, 0, 1, 0, 1]) + struct.pack('<H', 4660) + b'\x01' +
                     struct.pack('<I', CELL_ID) + bytes([0, 0, 0, 1]) + b'00101\xff' + bytes([1, 0, 1, 0, 1]) +
                     struct.pack('<H', 300))
            lte = (bytes([1, 2, 1, 2, 1, 0, 1, 0, 1]) + struct.pack('<H', 4660) + b'\x01' +
                   struct.pack('<I', CELL_ID) + bytes([1, 2, 15, 1]) + b'00101\xff' + b'\x01' +
                   struct.pack('<H', 4661))
            return (result_ok() + tlv(0x13, bytes([2, 2, 0])) + tlv(0x14, bytes([0, 0, 0])) +
                    tlv(0x18, wcdma) + tlv(0x19, lte) + tlv(0x27, struct.pack('<I', 0)))
        if (svc, msg) == (3, 0x004F):
            return (result_ok() + tlv(0x13, struct.pack('<bH', -70, 10)) +
                    tlv(0x14, struct.pack('<bbhh', -60, -9, -95, 120)))
        if (svc, msg) == (3, 0x0020):
            return (result_ok() + tlv(0x01, struct.pack('<bB', -85, 8)) + tlv(0x16, struct.pack('<bB', -10, 8)) +
                    tlv(0x17, struct.pack('<h', 120)) + tlv(0x18, struct.pack('<h', -95)))
        if (svc, msg) == (11, 0x002F):
            aid = bytes.fromhex(ICCID_LIKE[:16])
            app = bytes([2, 7, 0, 0, 0, 0, len(aid)]) + aid + bytes([0, 2, 3, 10, 1, 3, 10])
            value = struct.pack('<4H', 0, 0xFFFF, 0xFFFF, 0xFFFF) + bytes([1]) + bytes([1, 0, 3, 10, 0, 1]) + app
            return result_ok() + tlv(0x10, value)
        if svc == 1:
            return self.wds(msg, body)
        if (svc, msg) == (2, 0x0023):
            return result_ok() + tlv(0x01, b'M8960A-TEST-REVISION')
        if (svc, msg) == (2, 0x0025):
            return result_ok() + tlv(0x11, IMEI_LIKE.encode())
        if svc == 11 and msg in (0x0020, 0x0021, 0x0024):
            return self.uim_file(msg, body)
        if (svc, msg) == (5, 0x0020):
            return result_ok() + tlv(0x01, struct.pack('<H', 7))
        if (svc, msg) == (0x1A, 0x0021):
            return result_ok() + tlv(0x10, b'\x01' if self.qos else b'\x00') + tlv(0x11, struct.pack('<I', 2))
        return result_fail(0x0047)

    @staticmethod
    def bcd(digits):
        digits += 'F' * (len(digits) % 2)
        return bytes(int(digits[i + 1] + digits[i], 16) for i in range(0, len(digits), 2))

    def sim_files(self):
        imsi = IMEI_LIKE                                     # 15 digits: odd, parity nibble 9
        ef_imsi = bytes([8, int(imsi[0], 10) << 4 | 9]) + self.bcd(imsi[1:])
        number = self.bcd(PHONE_LIKE)
        msisdn = b'\xff' * 14 + bytes([1 + len(number), 0x81]) + number + b'\xff' * (28 - 16 - len(number))
        return {(6, b'\x00\x3f', 0x2FE2): (0, self.bcd(ICCID_LIKE), 0),
                (0, b'\x00\x3f\xff\x7f', 0x6F07): (0, ef_imsi, 0),
                (0, b'\x00\x3f\xff\x7f', 0x6F40): (2, msisdn, 28)}

    def uim_file(self, msg, body):
        tlvs, i = {}, 0
        while i + 3 <= len(body):
            t, n = body[i], struct.unpack('<H', body[i + 1:i + 3])[0]
            tlvs[t] = body[i + 3:i + 3 + n]
            i += 3 + n
        target, file = tlvs.get(0x01, b''), tlvs.get(0x02, b'')
        if len(target) < 2 or len(file) < 3:
            return result_fail(0x0011)
        fid, plen = struct.unpack('<H', file[:2])[0], file[2]
        f = self.sim_files().get((target[0], file[3:3 + plen], fid))
        if f is None:
            return result_fail(0x0028) + tlv(0x10, b'\x6a\x82')
        kind, data, rec = f
        card = tlv(0x10, b'\x90\x00')
        if msg == 0x0024:
            attrs = struct.pack('<HHBHH', len(data), fid, kind, rec, len(data) // rec if rec else 0) + bytes(15) + b'\x00\x00'
            return result_ok() + card + tlv(0x11, attrs)
        info = tlvs.get(0x03, b'\x00\x00\x00\x00')
        a, n = struct.unpack('<HH', info[:4])
        if msg == 0x0021:
            chunk = data[(a - 1) * rec:a * rec] if rec else b''
        else:
            chunk = data[a:a + n] if n else data[a:]
        return result_ok() + card + tlv(0x11, struct.pack('<H', len(chunk)) + chunk)

    def wds(self, msg, body):
        user, password = tlv(0x1B, PHONE_LIKE.encode()), tlv(0x1C, IMEI_LIKE.encode())
        if msg == 0x0022:
            return result_ok() + tlv(0x01, b'\x02' if self.call_up else b'\x01')
        if msg == 0x004D:
            return result_ok() if body[:4] in (bytes([1, 1, 0, 4]), bytes([1, 1, 0, 6])) else result_fail(0x0011)
        if msg == 0x0020:
            if body[:3] != bytes([0x31, 1, 0]) or (body[3] != 1 and body[3] not in self.made):
                return result_fail(0x0011)
            if self.call_up or self.mode == 'noeffect':
                return result_fail(0x001A)     # no effect: a call is up (noeffect: the port says not)
            self.call_up, self.handle, self.call_profile = True, 0x11223344, body[3]
            return result_ok() + tlv(0x01, struct.pack('<I', self.handle))
        if msg in (0x0027, 0x0028, 0x0029):
            return self.profile_write(msg, body)
        if msg == 0x0021:
            if body[:7] != bytes([0x01, 4, 0]) + struct.pack('<I', self.handle):
                return result_fail(0x0011)
            self.call_up = False
            return result_ok()
        if msg == 0x0044:
            return result_ok() + tlv(0x01, struct.pack('<BII', 2, 0x40, 0))
        if msg == 0x002D:
            if not self.call_up:
                return result_fail(0x000F)
            if body[:3] != bytes([0x10, 4, 0]):
                return result_fail(0x0011)
            if self.call_profile in self.made:
                return self.ims_runtime(self.made[self.call_profile])
            return (result_ok() + tlv(0x1F, bytes([0, 2])) + tlv(0x10, b'internet') + tlv(0x11, b'\x00') +
                    tlv(0x14, b'internet.example') + tlv(0x15, struct.pack('<I', 0xD2DCA352)) +
                    tlv(0x16, struct.pack('<I', 0xD2DCA353)) + tlv(0x1E, struct.pack('<I', 0x0A7B2D11)) +
                    tlv(0x20, struct.pack('<I', 0x0A7B2D12)) + tlv(0x21, struct.pack('<I', 0xFFFFFFFC)) +
                    tlv(0x29, struct.pack('<I', 1500)) + tlv(0x2B, b'\x04') + user)
        if msg == 0x002A:
            if body[:4] != bytes([0x10, 1, 0, 0]):
                return result_fail(0x0011)
            names = [(1, b'default'), (2, ('Op ' + PHONE_LIKE).encode())] + [(i, b'') for i in sorted(self.made)]
            value = bytes([len(names)]) + b''.join(bytes([0, i, len(n)]) + n for i, n in names)
            return result_ok() + tlv(0x01, value)
        if msg == 0x002B:
            index = body[4]
            if index in self.made:
                return result_ok() + tlv(0x14, self.made[index].get(0x14, b''))
            apn = b'internet.example' if index == 1 else ICCID_LIKE.encode()
            return (result_ok() + tlv(0x10, b'default') + tlv(0x11, b'\x03') + tlv(0x14, apn) +
                    tlv(0x1D, b'\x00') + user + password)
        if msg == 0x0049:
            return result_ok() + tlv(0x01, b'\x01')
        return result_fail(0x0047)

    @staticmethod
    def tlvs(body):
        found, i = {}, 0
        while i + 3 <= len(body):
            t, n = body[i], struct.unpack('<H', body[i + 1:i + 3])[0]
            found[t] = body[i + 3:i + 3 + n]
            i += 3 + n
        return found

    def profile_write(self, msg, body):
        """WDS create (only 3GPP, persistent = 0), modify and delete profile, as the modem does them."""
        self.profile_bodies.append((msg, body))
        t = self.tlvs(body)
        if msg == 0x0027:
            if body != bytes([0x01, 1, 0, 0, 0x8F, 1, 0, 0]):
                return result_fail(0x0011)
            index, self.next_profile = self.next_profile, self.next_profile + 1
            self.made[index] = {}
            return result_ok() + tlv(0x01, bytes([0, index]))
        profile = t.get(0x01, b'')
        if len(profile) != 2 or profile[0] != 0 or profile[1] not in self.made:
            self.foreign.append((msg, body))
            return result_fail(0x0011)
        if msg == 0x0029:
            del self.made[profile[1]]
            return result_ok()
        if self.mode == 'ims-modify-fail':
            return result_fail(0x0019)
        self.made[profile[1]].update(t)
        return result_ok()

    def ims_runtime(self, profile):
        """Runtime settings of a call on a profile made here: P-CSCF lists only when it asked for them by PCO."""
        out = (result_ok() + tlv(0x1F, bytes([0, self.call_profile])) + tlv(0x14, profile.get(0x14, b'')) +
               tlv(0x1E, struct.pack('<I', 0x0A7B2D21)) + tlv(0x21, struct.pack('<I', 0xFFFFFFFC)) +
               tlv(0x15, struct.pack('<I', 0x0A7B2D01)) + tlv(0x29, struct.pack('<I', 1400)) + tlv(0x2B, b'\x04'))
        if profile.get(0x1F) == b'\x01':
            names = [b'pcscf1.ims.example', b'bad name\nX=1']
            out += (tlv(0x22, b'\x01') + tlv(0x23, bytes([2]) + struct.pack('<II', 0x0AC80005, 0x0AC80006)) +
                    tlv(0x2E, bytes([1]) + PCSCF6) +
                    tlv(0x24, bytes([len(names)]) + b''.join(struct.pack('<H', len(n)) + n for n in names)) +
                    tlv(0x2C, b'\x01'))
        return out

    # --- loop -------------------------------------------------------------------------------
    def run(self):
        try:
            self.loop()
        except Exception as error:  # reported by the test, which checks self.error
            self.error = repr(error)

    def loop(self):
        while not self.halt.is_set():
            if struct.unpack_from('<I', self.mi, 8)[0]:
                if struct.unpack_from('<I', self.mi, 8)[0] != 8:
                    raise AssertionError('IPC register written with another bit')
                self.notifies += 1
                struct.pack_into('<I', self.mi, 8, 0)
            data = self.take()
            if data is None:
                time.sleep(0.0005)
                continue
            self.answer(data)

    def stop(self):
        self.halt.set()
        if self.ident is not None:
            self.join(5)
        self.m.flush()
        self.m.close()
        self.mi.close()
        self.f.close()
        self.fi.close()


class DeviceModem(Modem):
    """The same modem behind the kernel's /dev/smdcntlN semantics: one QMUX message per datagram on
    a Unix socket at path (the host build of qmi-query opens it as -d unix:<path>)."""

    def __init__(self, image, path, mode='normal', refuse=()):
        super().__init__(image, mode=mode)
        self.path, self.refuse, self.peer = path, set(refuse), path + '.client'
        if os.path.exists(path):
            os.remove(path)
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(path)
        self.sock.settimeout(0.05)

    def put(self, data):
        try:
            self.sock.sendto(data, self.peer)
        except OSError:
            return False
        return True

    def loop(self):
        while not self.halt.is_set():
            try:
                data, _ = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            if data[:1] != b'\x01' or struct.unpack('<H', data[1:3])[0] != len(data) - 1:
                raise AssertionError('the program wrote something that is not one QMUX message')
            self.answer(data)

    def stop(self):
        super().stop()
        self.sock.close()
