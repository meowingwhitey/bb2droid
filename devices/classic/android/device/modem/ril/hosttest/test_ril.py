#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of libq20-ril: the library built for the computer (-DQ20_RIL_HOST) with harness.c
playing libril, against the simulated modem of tools/modem-sim/hosttest/fake_modem.py behind the
kernel's device semantics (DeviceModem, one QMUX message per datagram).

    python3 -I devices/classic/android/device/modem/ril/hosttest/test_ril.py WORKDIR

Needs a C compiler (CC, default cc) and the RIL interface headers in hosttest/include. No phone.
Q20_RIL_SOURCE names another q20-ril.c to build instead (a changed copy, for mutation checks).

The SMS and call cases run the harness interactively (Q20_HARNESS_INTERACTIVE) against TelephonyModem,
the simulated modem with WMS and VOICE added: the test pushes MT messages and call states into it and
sends the requests in turn. No real SMS is sent and no call is placed: nothing here reaches a modem.
"""

import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
RIL = os.path.dirname(HERE)
ROOT = os.path.abspath(os.path.join(RIL, '..', '..', '..', '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'modem-sim', 'hosttest'))
import fake_modem  # noqa: E402

WORK = None
HARNESS = None
PTR = struct.calcsize('P')
# What libq20-ril may send with SMS and calls off; the kernel's allow-list (patch 0120) has all of it.
RIL_MESSAGES = {(0, 0x22), (0, 0x23), (2, 0x23), (2, 0x25), (3, 0x20), (3, 0x24), (11, 0x20), (11, 0x21), (11, 0x24),
                (11, 0x2F), (1, 0x20), (1, 0x21), (1, 0x22), (1, 0x2A), (1, 0x2B), (1, 0x2D), (0x1A, 0x21)}
FULL_IPV4 = re.compile(r'\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b')
# Patch 0124 (kernel/msm8960/patches): what the boot word q20_modem_allow=wms / =voice adds to the kernel's
# allow-list, which is exactly what the library sends with ro.vendor.q20.ril.sms / .voice on: WMS set event
# report, raw send, raw read, get SMSC address, send ack; VOICE indication register, dial, end,
# answer, start and stop continuous DTMF, get all call info. CTL get/release client ID for 5 and 9. Never:
# WMS delivery setting (0x32), delete, set memory status; VOICE manage calls, burst DTMF, any setting.
WMS_MESSAGES = {(5, 0x01), (5, 0x20), (5, 0x22), (5, 0x34), (5, 0x37)}
VOICE_MESSAGES = {(9, 0x03), (9, 0x20), (9, 0x21), (9, 0x22), (9, 0x29), (9, 0x2A), (9, 0x2F)}
# The TLVs each of them may carry, and the ones it must (the kernel checks the same).
TLVS_ALLOWED = {(5, 0x01): {0x10}, (5, 0x20): {0x01}, (5, 0x22): {0x01, 0x10},
                (5, 0x34): set(), (5, 0x37): {0x01, 0x11}, (9, 0x03): {0x13},
                (9, 0x20): {0x01, 0x11}, (9, 0x21): {0x01}, (9, 0x22): {0x01}, (9, 0x29): {0x01}, (9, 0x2A): {0x01},
                (9, 0x2F): set()}
TLVS_REQUIRED = {(5, 0x01): {0x10}, (5, 0x20): {0x01}, (5, 0x22): {0x01, 0x10},
                 (5, 0x37): {0x01}, (9, 0x03): {0x13}, (9, 0x20): {0x01}, (9, 0x21): {0x01},
                 (9, 0x22): {0x01}, (9, 0x29): {0x01}, (9, 0x2A): {0x01}}
SMS_ON, VOICE_ON = 'ro.vendor.q20.ril.sms=on\n', 'ro.vendor.q20.ril.voice=on\n'
# RIL_CallState
ACTIVE, HOLDING, DIALING, ALERTING, INCOMING, WAITING = 0, 1, 2, 3, 4, 5


def swapped(digits):
    digits += 'f' * (len(digits) % 2)
    return ''.join(digits[i + 1] + digits[i] for i in range(0, len(digits), 2))


def bcd(digits):
    return fake_modem.Modem.bcd(digits)


def tlv_types(body):
    """The TLVs of a request body: {type: value}."""
    out, i = {}, 0
    while i + 3 <= len(body):
        t, n = body[i], struct.unpack('<H', body[i + 1:i + 3])[0]
        out[t] = body[i + 3:i + 3 + n]
        i += 3 + n
    return out


# PDUs carrying the planted phone-like digits (the library must never log them): an SMS-DELIVER and an
# SMS-STATUS-REPORT, each with its SMSC address first, and an SMS-SUBMIT TPDU.
SMSC = bytes([1 + (len(fake_modem.PHONE_LIKE) + 1) // 2, 0x91]) + bcd(fake_modem.PHONE_LIKE)
ADDR = bytes([len(fake_modem.PHONE_LIKE), 0x81]) + bcd(fake_modem.PHONE_LIKE)
DELIVER = SMSC + b'\x04' + ADDR + b'\x00\x00' + bytes.fromhex('21211101000000') + b'\x05' + bytes.fromhex('e8329bfd06')
REPORT = SMSC + b'\x06\x07' + ADDR + bytes.fromhex('21211101000000') + bytes.fromhex('21211101000500') + b'\x00'
SUBMIT = b'\x01\x00' + ADDR + b'\x00\x00\x05' + bytes.fromhex('e8329bfd06')

# The layout search: MT data whose TPDU is not where the SMSC length octet puts it. Android must get "00" (no
# SMSC address) and the TPDU. TPDUs: DELIVER's and REPORT's; one with TP-SRI set (first octet 0x24, more than
# the data is long, so the length octet leaves no room); UCS2 (TP-DCS 0x08) and KSC5601 (0x84), whose TP-UDL
# counts octets (8 here; GSM 7-bit would make it 7); and LATE, whose address of 10 digits starts with "90",
# so that a standard reading two octets late finds an address of the same size and takes the month octet
# of TP-SCTS for TP-DCS: 0x21, the "compressed" 33 Android logged on the phone.
SCTS = bytes.fromhex('21211101000000')
DELIVER_TPDU = DELIVER[len(SMSC):]
REPORT_TPDU = REPORT[len(SMSC):]
SRI_TPDU = b'\x24' + DELIVER_TPDU[1:]
UCS2_TPDU = b'\x04' + ADDR + b'\x00\x08' + SCTS + b'\x08' + bytes.fromhex('0048006900210021')
KSC_TPDU = b'\x04' + ADDR + b'\x00\x84' + SCTS + b'\x08' + bytes.fromhex('a3c1a3c2a3c3a3c4')  # KS X 1001 full-width ABCD
LATE_ADDR = bytes([10, 0x81]) + bcd('90' + fake_modem.PHONE_LIKE[:8])
LATE_TPDU = b'\x04' + LATE_ADDR + b'\x00\x00' + SCTS + b'\x05' + bytes.fromhex('e8329bfd06')
SHORT_SMSC = SMSC[:6]               # its length octet says 7 octets follow; 5 do, then the TPDU
# Not a TPDU anywhere: a fixed pseudo-random run behind a small first octet (given as it came), and data whose
# first octet leaves no room for a TPDU (not taken, as before).
RANDOM = bytes([5]) + bytes((i * 167 + 59) & 0xFF for i in range(30))
NO_ROOM = bytes([0xEE]) + bytes((i * 89 + 3) & 0xFF for i in range(20))
LAYOUT_PDUS = (DELIVER_TPDU, REPORT_TPDU, SRI_TPDU, UCS2_TPDU, KSC_TPDU, LATE_TPDU, RANDOM, NO_ROOM)


def dcs_read_standard(data):
    """Where a standard reading (SMSC address, then an SMS-DELIVER) takes TP-DCS to be."""
    p = 1 + data[0]
    return p + 1 + 2 + (data[p + 1] + 1) // 2 + 1


class TelephonyModem(fake_modem.DeviceModem):
    """DeviceModem with WMS and VOICE. The test pushes MT messages and call states; the library's requests
    move calls too (dial, answer, end). Every WMS and VOICE request's TLVs are checked against the rules
    of patch 0124 (violations kept in self.violations). Indications go to the library's client unless
    another client (one of BB10's, 1-4) is named."""

    def __init__(self, image, path, mode='normal', refuse_services=()):
        super().__init__(image, path, mode=mode)
        self.refuse_services = set(refuse_services)   # CTL get client ID refused, as the kernel without the word
        self.lock = threading.Lock()
        self.after = []                  # indications to send after the current answer
        self.violations = []
        self.sent_sms = []               # raw data (SMSC + TPDU) of each raw send
        self.send_fail = None            # None, 'temporary' or 'permanent'
        self.acks = []                   # (transaction ID, success, 3GPP failure TLV or None)
        self.stored = {}                 # (storage, index): raw data
        self.deleted = []                # (storage, index)
        self.smsc = (b'145', fake_modem.PHONE_LIKE.encode())
        self.calls = {}                  # ID: [state, direction, number, presentation]
        self.next_call = 1
        self.dtmf = []                   # (message, call ID, digit or None)
        self.asked = []                  # services of every CTL get client ID

    # --- requests ----------------------------------------------------------------------------
    def ctl(self, msg, body):
        if msg == 0x0022:
            self.asked.append(body[3])
            if body[3] in self.refuse_services:
                return fake_modem.result_fail(0x0005)
        return super().ctl(msg, body)

    def answer(self, data):
        super().answer(data)
        with self.lock:
            after, self.after = self.after, []
        for frame in after:
            self.put(frame)

    def service(self, svc, msg, body=b''):
        if svc not in (5, 9):
            return super().service(svc, msg, body)
        t = tlv_types(body)
        allowed, required = TLVS_ALLOWED.get((svc, msg)), TLVS_REQUIRED.get((svc, msg), set())
        if allowed is None or not set(t) <= allowed or not required <= set(t):
            self.violations.append((svc, msg, sorted(t)))
        with self.lock:
            return self.wms(msg, t) if svc == 5 else self.voice(msg, t)

    def wms(self, msg, t):
        if msg == 0x01:
            return fake_modem.result_ok()
        if msg == 0x20:
            raw = t[0x01]
            fmt, n = raw[0], struct.unpack('<H', raw[1:3])[0]
            if fmt != 6 or n != len(raw) - 3:
                return fake_modem.result_fail(0x0011)
            self.sent_sms.append(raw[3:])
            if self.send_fail:
                return (fake_modem.result_fail(0x0030) + fake_modem.tlv(0x12, struct.pack('<HB', 42, 0)) +
                        fake_modem.tlv(0x13, b'\x00' if self.send_fail == 'temporary' else b'\x01'))
            return fake_modem.result_ok() + fake_modem.tlv(0x01, struct.pack('<H', 7))
        if msg == 0x22:
            key = (t[0x01][0], struct.unpack('<I', t[0x01][1:5])[0])
            raw = self.stored.get(key)
            if raw is None:
                return fake_modem.result_fail(0x0032)
            return fake_modem.result_ok() + fake_modem.tlv(0x01, struct.pack('<BBH', 1, 6, len(raw)) + raw)
        if msg == 0x24:
            key = (t[0x01][0], struct.unpack('<I', t[0x10])[0])
            self.deleted.append(key)
            self.stored.pop(key, None)
            return fake_modem.result_ok()
        if msg == 0x34:
            kind, digits = self.smsc
            return fake_modem.result_ok() + fake_modem.tlv(0x01, kind + bytes([len(digits)]) + digits)
        if msg == 0x37:
            tid, proto, ok = struct.unpack('<IBB', t[0x01])
            self.acks.append((tid, ok, t.get(0x11)))
            return fake_modem.result_ok() if proto == 1 else fake_modem.result_fail(0x0011)
        return fake_modem.result_fail(0x0047)

    def voice(self, msg, t):
        if msg == 0x03:
            return fake_modem.result_ok()
        if msg == 0x2F:
            return fake_modem.result_ok() + self.call_tlvs(0x10, 0x11)
        if msg == 0x20:
            cid = self.next_call
            self.next_call += 1
            self.calls[cid] = [1, 1, t[0x01].decode(), 0]          # origination, MO
            self.queue_status()
            return fake_modem.result_ok() + fake_modem.tlv(0x10, bytes([cid]))
        cid = t[0x01][0] if 0x01 in t else None
        if cid not in self.calls:
            return fake_modem.result_fail(0x0032)
        if msg == 0x21:
            self.calls[cid][0] = 9
            self.queue_status(ended={cid: 0x1D})                   # ended by the client
            return fake_modem.result_ok() + fake_modem.tlv(0x10, bytes([cid]))
        if msg == 0x22:
            if self.calls[cid][0] != 2:
                return fake_modem.result_fail(0x0032)
            self.calls[cid][0] = 3
            self.queue_status()
            return fake_modem.result_ok() + fake_modem.tlv(0x10, bytes([cid]))
        if msg in (0x29, 0x2A):
            self.dtmf.append((msg, cid, chr(t[0x01][1]) if msg == 0x29 else None))
            return fake_modem.result_ok() + fake_modem.tlv(0x10, bytes([cid]))
        return fake_modem.result_fail(0x0047)

    # --- indications ---------------------------------------------------------------------------
    def call_tlvs(self, info_type, number_type, ended=None):
        info, nums = b'', b''
        for cid, (state, direction, number, pres) in sorted(self.calls.items()):
            info += bytes([cid, state, 0, direction, 3, 0, 0])     # voice, UMTS, not multiparty, line 1
            nums += bytes([cid, pres, len(number)]) + number.encode()
        out = (fake_modem.tlv(info_type, bytes([len(self.calls)]) + info) +
               fake_modem.tlv(number_type, bytes([len(self.calls)]) + nums))
        if ended:
            out += fake_modem.tlv(0x14, bytes([len(ended)]) + b''.join(struct.pack('<BH', c, r) for c, r in ended.items()))
        return out

    def status_frame(self, ended=None, client=None):
        frame = fake_modem.svc_frame(9, client or self.clients.get(9, 0), 0x04, 0, 0x002E,
                                     self.call_tlvs(0x01, 0x10, ended))
        for cid in list(self.calls):
            if self.calls[cid][0] == 9:
                del self.calls[cid]                                # an ended call is reported once
        return frame

    def queue_status(self, ended=None):
        self.after.append(self.status_frame(ended))

    def set_call(self, cid, state, number=None, direction=None, end_reason=None, client=None):
        """Moves a call (or makes a new one) and sends the all call status indication."""
        with self.lock:
            call = self.calls.setdefault(cid, [state, direction or 1, number or '', 0])
            call[0] = state
            frame = self.status_frame({cid: end_reason} if state == 9 and end_reason is not None else None, client)
        self.put(frame)

    def foreign_call(self, client):
        """An incoming call shown to one of BB10's clients only."""
        with self.lock:
            tlvs = (fake_modem.tlv(0x01, bytes([1, 5, 2, 0, 2, 3, 0, 0])) +
                    fake_modem.tlv(0x10, bytes([1, 5, 0, len(fake_modem.PHONE_LIKE)]) + fake_modem.PHONE_LIKE.encode()))
        self.put(fake_modem.svc_frame(9, client, 0x04, 0, 0x002E, tlvs))

    def mt_transfer(self, raw, tid, ack=True, client=None):
        value = struct.pack('<BIBH', 0 if ack else 1, tid, 6, len(raw)) + raw
        self.put(fake_modem.svc_frame(5, client or self.clients.get(5, 0), 0x04, 0, 0x0001,
                                      fake_modem.tlv(0x11, value) + fake_modem.tlv(0x12, b'\x01')))

    def mt_stored(self, raw, storage, index, client=None):
        with self.lock:
            self.stored[(storage, index)] = raw
        self.put(fake_modem.svc_frame(5, client or self.clients.get(5, 0), 0x04, 0, 0x0001,
                                      fake_modem.tlv(0x10, struct.pack('<BI', storage, index)) +
                                      fake_modem.tlv(0x12, b'\x01')))


class Driver:
    """The harness in interactive mode against a TelephonyModem: commands in, lines out as they come."""

    def __init__(self, props, mode='normal', refuse_services=()):
        self.dir = tempfile.mkdtemp(prefix='q20ril-', dir='/tmp')     # Unix socket paths must be short
        image = fake_modem.Image(os.path.join(self.dir, 'smem'), os.path.join(self.dir, 'ipc'))
        sock = os.path.join(self.dir, 'dev')
        self.modem = TelephonyModem(image, sock, mode=mode, refuse_services=refuse_services)
        env = dict(os.environ, Q20_HARNESS_INTERACTIVE='1')
        path = os.path.join(self.dir, 'props')
        with open(path, 'w') as f:
            f.write(props)
        env['Q20_RIL_PROPS'] = path
        self.modem.start()
        self.p = subprocess.Popen([HARNESS, sock], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, env=env, text=True)
        self.lines, self.log = [], []
        self.cv = threading.Condition()
        self.pumps = [threading.Thread(target=self.pump, args=(self.p.stdout, self.lines), daemon=True),
                      threading.Thread(target=self.pump, args=(self.p.stderr, self.log), daemon=True)]
        for t in self.pumps:
            t.start()
        self.wait(r'^READY$', 0, 30)

    def pump(self, stream, into):
        for line in stream:
            with self.cv:
                into.append(line.rstrip('\n'))
                self.cv.notify_all()

    def mark(self):
        with self.cv:
            return len(self.lines)

    def wait(self, pattern, start, timeout=10):
        """The first output line from index start on that matches pattern."""
        rx = re.compile(pattern)
        end = time.monotonic() + timeout
        with self.cv:
            while True:
                for line in self.lines[start:]:
                    if rx.search(line):
                        return line
                left = end - time.monotonic()
                if left <= 0:
                    raise AssertionError('no line matching %r; output:\n%s\nlog:\n%s' %
                                         (pattern, '\n'.join(self.lines[start:]), '\n'.join(self.log)))
                self.cv.wait(left)

    def seen(self, pattern, start, settle=0.5):
        """Lines from index start on that match pattern, after waiting settle seconds."""
        time.sleep(settle)
        with self.cv:
            return [line for line in self.lines[start:] if re.search(pattern, line)]

    def cmd(self, line, timeout=20):
        """Sends one command; its RESP line."""
        start = self.mark()
        self.p.stdin.write(line + '\n')
        self.p.stdin.flush()
        name = line.split()[0]
        self.wait(r'^DONE %s$' % re.escape(name), start, timeout)
        with self.cv:
            return [x for x in self.lines[start:] if x.startswith('RESP ')][-1]

    def calls(self):
        """GET_CURRENT_CALLS as a list of dicts."""
        resp = self.cmd('calls')
        assert ' e=0 ' in resp, resp
        out = []
        for c in re.findall(r'call=(\S+)', resp):
            d = dict(kv.split(':', 1) for kv in c.split(','))
            out.append({k: (v if k == 'number' else int(v)) for k, v in d.items()})
        return out

    def close(self):
        """Shuts the library down; its log."""
        try:
            if self.p.poll() is None:
                self.p.stdin.write('end\n')
                self.p.stdin.flush()
                self.p.wait(30)
        finally:
            if self.p.poll() is None:
                self.p.kill()
                self.p.wait()
            for t in self.pumps:
                t.join(10)
            for f in (self.p.stdin, self.p.stdout, self.p.stderr):
                f.close()
            self.modem.stop()
            shutil.rmtree(self.dir, ignore_errors=True)
        with self.cv:
            return '\n'.join(self.log)


class RilTest(unittest.TestCase):
    def run_harness(self, mode='normal', *args, qos=False, wait_ms=None, props=None, release=False):
        d = tempfile.mkdtemp(prefix='q20ril-', dir='/tmp')     # Unix socket paths must be short
        try:
            image = fake_modem.Image(os.path.join(d, 'smem'), os.path.join(d, 'ipc'))
            sock = os.path.join(d, 'dev')
            modem = fake_modem.DeviceModem(image, sock, mode=mode)
            modem.qos = qos
            env = dict(os.environ)
            if wait_ms:
                env['Q20_HARNESS_WAIT_MS'] = str(wait_ms)
            if props is not None:
                path = os.path.join(d, 'props')
                with open(path, 'w') as f:
                    f.write(props)
                env['Q20_RIL_PROPS'] = path
                if release:
                    env['Q20_HARNESS_RELEASE'] = path
            modem.start()
            try:
                p = subprocess.run([HARNESS, sock] + list(args), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   timeout=120, env=env)
            finally:
                modem.stop()
            self.assertIsNone(modem.error)
            out, log = p.stdout.decode(), p.stderr.decode()
            self.assertEqual(p.returncode, 0, out + log)
            self.assertIn('END', out, out + log)
            with open(os.path.join(WORK, 'harness-%s.log' % mode), 'w') as f:
                f.write(log)
            return out, log, modem
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def device_late(self, placeholder):
        # The library starts before its device: rild keeps running, the radio is unavailable, the library
        # waits without spinning and without a log line per try, and comes up once the device is there.
        # placeholder: a plain file is in the device's place first (the open is refused, as for a node
        # that exists before ueventd gives it to radio); else nothing is there (q20_modem=off).
        d = tempfile.mkdtemp(prefix='q20ril-', dir='/tmp')
        try:
            image = fake_modem.Image(os.path.join(d, 'smem'), os.path.join(d, 'ipc'))
            sock = os.path.join(d, 'dev')
            if placeholder:
                open(sock, 'w').close()
            p = subprocess.Popen([HARNESS, sock], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            time.sleep(2.5)
            self.assertIsNone(p.poll(), 'the library exited without its device')
            if placeholder:
                os.unlink(sock)
            modem = fake_modem.DeviceModem(image, sock)
            modem.start()
            try:
                out, log = p.communicate(timeout=120)
            finally:
                modem.stop()
            out, log = out.decode(), log.decode()
            self.assertEqual(p.returncode, 0, out + log)
            self.assertIn('STATE_AT_START 1', out)                 # RADIO_STATE_UNAVAILABLE
            self.assertIn('RESP radio_power_before_ready e=1', out)  # RADIO_NOT_AVAILABLE
            self.assertIn('STATE 10', out)
            # The library logs the first failed open and every 60th after it; the host build waits 1 s at
            # most, so 2.5 s give about three tries and one line. A wait that returns at once (a spin) gives
            # hundreds of lines in the same time (checked by making the wait return at once: 656).
            self.assertEqual(log.count('waiting for the device'), 1, log)
            self.assertIn('status=0 retry=-1 cid=1 active=2 type=IP', self.resp(out, 'setup_data_call'))
            self.check_log_clean(log)
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_device_missing_at_start(self):
        self.device_late(placeholder=False)

    def test_device_refused_at_start(self):
        self.device_late(placeholder=True)

    def resp(self, out, name):
        for line in out.splitlines():
            if line.startswith('RESP %s ' % name):
                return line
        self.fail('no reply for %s' % name)

    def check_log_clean(self, log):
        # The library's own log: no identifier, no full address, at any level.
        planted = list(fake_modem.PLANTED) + [swapped(fake_modem.ICCID_LIKE), swapped(fake_modem.PHONE_LIKE)]
        for value in planted:
            for part in (value, value[:7], value[-7:]):
                self.assertNotIn(part, log)
        self.assertIsNone(re.search(r'\d{7}', log), 'a run of seven digits in the library log')
        self.assertEqual(FULL_IPV4.findall(log), [], 'a full IPv4 address in the library log')
        self.assertIsNone(re.search(r'\b\d{1,3}\.(\d{1,3}|x)\b', log), 'part of an address in the library log')
        self.assertNotIn('0123456789', log)                     # the number dialled

    def check_only_listed_messages(self, modem):
        # Everything the library sends is in RIL_MESSAGES, which the kernel's allow-list (patch 0120) has.
        sent = set((svc, msg) for svc, _, msg in modem.requests)
        self.assertLessEqual(sent, RIL_MESSAGES, sorted(sent - RIL_MESSAGES))

    def test_bind_and_everything_else(self):
        out, log, modem = self.run_harness('normal', qos=True)
        self.check_only_listed_messages(modem)
        self.check_log_clean(log)
        self.assertIn('INIT version=12', out)
        self.assertIn('STATE 10', out)                          # RADIO_STATE_ON
        self.assertIn('e=0', self.resp(out, 'radio_power'))
        self.assertIn('e=54', self.resp(out, 'radio_power_off'))            # OPERATION_NOT_ALLOWED
        self.assertIn('STATE_AFTER_POWER_OFF 10', out)                      # still reported on
        self.assertIn('value=M8960A-TEST-REVISION', self.resp(out, 'baseband'))
        self.assertIn('value=%s' % fake_modem.IMEI_LIKE, self.resp(out, 'imei'))
        self.assertIn('[0]=%s [1]=00' % fake_modem.IMEI_LIKE, self.resp(out, 'identity'))
        aid = fake_modem.ICCID_LIKE[:16].lower()
        self.assertIn('card=1 upin=0 gsm=0 cdma=-1 ims=-1 apps=1 app0=type:2,state:5,perso:2,pin1:2,pin2:1,aid:%s' % aid,
                      self.resp(out, 'sim_status'))
        self.assertIn('value=%s' % fake_modem.IMEI_LIKE, self.resp(out, 'imsi'))
        self.assertIn('sw=9000 data=0000000a2fe2040000000001020000', self.resp(out, 'sim_io_iccid_attributes'))
        self.assertIn('sw=9000 data=%s' % swapped(fake_modem.ICCID_LIKE), self.resp(out, 'sim_io_iccid_read'))
        self.assertIn('sw=9000 data=0000001c6f4004000000000102011c', self.resp(out, 'sim_io_msisdn_attributes'))
        self.assertIn(swapped(fake_modem.PHONE_LIKE), self.resp(out, 'sim_io_msisdn_record'))
        self.assertIn('sw=6a82', self.resp(out, 'sim_io_missing_file'))
        self.assertIn('e=6', self.resp(out, 'sim_io_update_refused'))          # REQUEST_NOT_SUPPORTED
        self.assertIn('gw=99 lte=14,95,10,120 cdma=-1', self.resp(out, 'signal'))
        self.assertIn('len=%d [0]=1 [1]=(null) [2]=(null) [3]=14' % (15 * PTR), self.resp(out, 'voice_reg'))
        self.assertIn('len=%d [0]=1 [1]=(null) [2]=(null) [3]=14 [4]=(null) [5]=1' % (6 * PTR), self.resp(out, 'data_reg'))
        self.assertIn('[0]=00101 [1]=00101 [2]=00101', self.resp(out, 'operator'))
        self.assertIn('int=0', self.resp(out, 'selection_mode'))
        self.assertIn('int=1', self.resp(out, 'facility_sc'))                  # PIN1 enabled and verified
        self.assertIn('int=9', self.resp(out, 'preferred_network'))
        self.assertIn('e=0', self.resp(out, 'set_preferred_network'))
        self.assertIn('e=0', self.resp(out, 'initial_attach_apn'))
        expect = ('status=0 retry=-1 cid=1 active=2 type=IP ifname=rmnet0 addresses=10.123.45.17/30 '
                  'dnses=210.220.163.82 210.220.163.83 gateways=10.123.45.18 mtu=1500')
        self.assertIn(expect, self.resp(out, 'setup_data_call'))
        self.assertIn(expect, self.resp(out, 'data_call_list'))
        self.assertIn(expect, self.resp(out, 'setup_data_call_again'))
        self.assertIn('status=52 retry=2147483647', self.resp(out, 'setup_data_call_other_apn'))
        self.assertIn('e=0', self.resp(out, 'deactivate'))
        self.assertIn('e=0 len=0', self.resp(out, 'data_call_list_after'))
        self.assertIn(expect, self.resp(out, 'setup_concurrent_a'))
        self.assertIn(expect, self.resp(out, 'setup_concurrent_b'))
        self.assertIn('status=27 retry=2147483647', self.resp(out, 'setup_long_apn'))   # MISSING_UKNOWN_APN
        self.assertIn('e=6', self.resp(out, 'send_sms'))
        self.assertIn('e=6', self.resp(out, 'dial'))
        self.assertIn('e=0 len=0', self.resp(out, 'current_calls'))
        self.assertIn('e=6', self.resp(out, 'unknown_request'))
        for unsol in ('UNSOL 1000', 'UNSOL 1019', 'UNSOL 1002'):
            self.assertIn(unsol, out)
        # Modem state left alone: no start or stop of a call, no operating mode, no network
        # selection, no profile write, no SMS, no call.
        sent = set(modem.requests)
        for svc, msg in ((1, 0x20), (1, 0x21), (1, 0x27), (1, 0x28), (2, 0x2E), (3, 0x33), (3, 0x22), (5, 0x20),
                         (9, 0x20)):
            self.assertNotIn(msg, [m for s, _, m in sent if s == svc], (svc, msg))
        self.assertIn('iface rmnet0 up llp=ip qos=on ipv4 set /30 mtu 1500', log)   # as WDA reports the port
        self.assertIn('iface rmnet0 down', log)
        self.assertIn((0x1A, 0x21), [(svc, msg) for svc, _, msg in modem.requests])
        # Shutdown: the call released, every client given back, nothing answered any more.
        self.assertIn(expect, self.resp(out, 'setup_before_shutdown'))
        self.assertIn('e=0', self.resp(out, 'shutdown'))
        self.assertIn('STATE_AFTER_SHUTDOWN 1', out)
        self.assertIn('e=1', self.resp(out, 'baseband_after_shutdown'))
        self.assertEqual(modem.held, set())

    def test_start_when_no_call(self):
        out, log, modem = self.run_harness('nocall')
        self.check_log_clean(log)
        self.check_only_listed_messages(modem)
        self.assertIn('iface rmnet0 up llp=ip qos=off ipv4 set /30 mtu 1500', log)
        self.assertFalse(modem.call_up)                          # the call started before shutdown is stopped
        # Setups run one at a time: the first, the concurrent pair (one start), the one before shutdown.
        self.assertEqual([m for s, _, m in modem.requests if s == 1].count(0x20), 3)
        self.assertEqual(modem.held, set())
        self.assertIn('status=0 retry=-1 cid=1 active=2 type=IP ifname=rmnet0', self.resp(out, 'setup_data_call'))
        wds = [m for s, _, m in modem.requests if s == 1]
        self.assertIn(0x20, wds)                                 # start network on profile 1
        self.assertIn(0x21, wds)                                 # stopped at deactivate (our own call)
        self.assertIn('setup_data_call: started a call', log)

    def test_data_held(self):
        # ro.vendor.q20.ril.data_default=hold: every data call is answered with a temporary failure and a 60 s
        # retry; nothing reaches WDS, WDA or rmnet0 (no call started although none is up); one log line.
        out, log, modem = self.run_harness('nocall', props='ro.vendor.q20.ril.data_default=hold\n')
        self.check_log_clean(log)
        self.check_only_listed_messages(modem)
        held = 'status=34 retry=60000 cid=0 active=0'                      # SERVICE_OPTION_OUT_OF_ORDER
        for name in ('setup_data_call', 'setup_data_call_again', 'setup_data_call_other_apn', 'setup_concurrent_a',
                     'setup_concurrent_b', 'setup_before_shutdown'):
            self.assertIn(held, self.resp(out, name))
        self.assertIn('status=27', self.resp(out, 'setup_long_apn'))     # refused before the hold, no modem
        self.assertEqual([(s, m) for s, _, m in modem.requests if s in (1, 0x1A)], [])
        self.assertNotIn('iface', log)
        self.assertEqual(log.count('data held'), 1, log)
        self.assertEqual(modem.held, set())

    def test_data_override_and_release(self):
        # vendor.q20.ril.data=hold wins over ro.vendor.q20.ril.data_default=on; "setprop vendor.q20.ril.data on"
        # in the middle lets the next request go ahead.
        out, log, modem = self.run_harness('nocall', props='ro.vendor.q20.ril.data_default=on\nvendor.q20.ril.data=hold\n',
                                           release=True)
        self.check_log_clean(log)
        self.check_only_listed_messages(modem)
        for name in ('setup_data_call', 'setup_data_call_again', 'setup_data_call_other_apn'):
            self.assertIn('status=34 retry=60000', self.resp(out, name))
        up = 'status=0 retry=-1 cid=1 active=2 type=IP ifname=rmnet0'
        self.assertIn(up, self.resp(out, 'setup_concurrent_a'))
        self.assertIn(up, self.resp(out, 'setup_concurrent_b'))
        self.assertIn(up, self.resp(out, 'setup_before_shutdown'))
        self.assertEqual([m for s, _, m in modem.requests if s == 1].count(0x20), 2)   # only after the release
        released = log.index('HARNESS data released')
        self.assertLess(log.index('data held'), released)
        self.assertGreater(log.index('iface rmnet0 up'), released)
        self.assertNotIn('iface', log[:released])
        self.assertEqual(modem.held, set())

    def test_client_missing(self):
        # The modem refuses one client: the others are given back and the device closed, then tried again
        # a while later (1 s in the host build); nothing is left allocated and the radio stays unavailable.
        out, log, modem = self.run_harness('no-uim-client', wait_ms=2500)
        self.check_log_clean(log)
        self.assertIn('STATE 1', out)
        self.assertIn('e=1', self.resp(out, 'baseband'))                 # RADIO_NOT_AVAILABLE
        self.assertEqual(log.count('a QMI client is missing'), 1, log)
        self.assertEqual(modem.held, set())
        asked = [m for s, _, m in modem.requests if s == 0 and m == 0x22]
        released = [m for s, _, m in modem.requests if s == 0 and m == 0x23]
        self.assertGreaterEqual(len(released), 4)                       # DMS, NAS, WDS, WDA each try
        self.assertLessEqual(len(asked), 5 * 4, 'more tries than one a second')

    # --- SMS and calls (interactive harness, TelephonyModem) ------------------------------------------------

    def finish(self, sess):
        """Shuts the harness down and checks what every SMS and call case checks: nothing outside the
        allow-list of patch 0124 sent, every TLV as the kernel allows it, nothing left allocated, and the
        library's log free of identifiers, PDUs and message text."""
        log = sess.close()
        with open(os.path.join(WORK, 'harness-%s.log' % self.id().split('.')[-1]), 'w') as f:
            f.write(log)
        modem = sess.modem
        self.assertIsNone(modem.error)
        self.assertEqual(modem.violations, [])
        sent = set((svc, msg) for svc, _, msg in modem.requests)
        allowed = RIL_MESSAGES | WMS_MESSAGES | VOICE_MESSAGES
        self.assertLessEqual(sent, allowed, sorted(sent - allowed))
        self.assertEqual(modem.held, set())
        self.check_log_clean(log)
        for text in (DELIVER.hex(), REPORT.hex(), SUBMIT.hex(), SMSC.hex(), 'e8329bfd06', '0123456789', SCTS.hex(),
                     LATE_ADDR.hex(), ADDR.hex()) + tuple(p.hex() for p in LAYOUT_PDUS):
            self.assertNotIn(text, log)
        return log

    def no_unsol(self, sess, start, *ids):
        for i in ids:
            self.assertEqual(sess.seen(r'^UNSOL %d ' % i, start), [], i)

    def test_gates_off_by_default(self):
        # No property: no WMS or VOICE client, every request of the subset REQUEST_NOT_SUPPORTED (the call list
        # empty), and indications of both services (even to every client, 0xFF) give nothing to Android.
        sess = Driver('')
        try:
            for cmd in ('dial 0123456789', 'answer', 'hangup 1', 'hangup_waiting', 'hangup_foreground', 'last_fail',
                        'dtmf 5', 'dtmf_start 5', 'dtmf_stop', 'send_sms - %s' % SUBMIT.hex(),
                        'send_sms_more - %s' % SUBMIT.hex(), 'ack 1', 'smsc', 'set_smsc +%s' % fake_modem.PHONE_LIKE):
                self.assertIn(' e=6 ', sess.cmd(cmd), cmd)
            self.assertIn('e=0 len=0', sess.cmd('calls'))
            start = sess.mark()
            sess.modem.mt_transfer(DELIVER, 1, client=0xFF)
            sess.modem.set_call(1, 2, number=fake_modem.PHONE_LIKE, direction=2, client=0xFF)
            self.no_unsol(sess, start, 1001, 1003, 1018)
        finally:
            log = self.finish(sess)
        self.assertIn('sms off, voice off', log)
        self.assertLessEqual(set(sess.modem.asked), {1, 2, 3, 0x0B, 0x1A})
        self.assertEqual([(s, m) for s, _, m in sess.modem.requests if s in (5, 9)], [])

    def test_switched_on_but_refused(self):
        # Both properties on, the kernel booted without q20_modem_allow (WMS and VOICE clients refused): the
        # radio still comes up, the subset answers 6 as when off, one log line each.
        sess = Driver(SMS_ON + VOICE_ON, refuse_services=(5, 9))
        try:
            self.assertIn('STATE 10', sess.lines)
            for cmd in ('dial 0123456789', 'send_sms - %s' % SUBMIT.hex(), 'smsc', 'last_fail'):
                self.assertIn(' e=6 ', sess.cmd(cmd), cmd)
            self.assertIn('e=0 len=0', sess.cmd('calls'))
            self.assertIn(' e=0 ', sess.cmd('set_mute 0'))
        finally:
            log = self.finish(sess)
        self.assertEqual(log.count('client was refused'), 2, log)
        self.assertEqual(sorted(set(sess.modem.asked) & {5, 9}), [5, 9])
        self.assertEqual([(s, m) for s, _, m in sess.modem.requests if s in (5, 9)], [])

    def test_sms_send(self):
        sess = Driver(SMS_ON)
        try:
            modem = sess.modem
            self.assertRegex(sess.cmd('send_sms - %s' % SUBMIT.hex()), r' e=0 len=\d+ ref=7 code=-1$')
            self.assertRegex(sess.cmd('send_sms %s %s' % (SMSC.hex(), SUBMIT.hex())), r' e=0 len=\d+ ref=7 ')
            self.assertRegex(sess.cmd('send_sms_more - %s' % SUBMIT.hex()), r' e=0 len=\d+ ref=7 ')
            self.assertEqual(modem.sent_sms, [b'\x00' + SUBMIT, SMSC + SUBMIT, b'\x00' + SUBMIT])
            modem.send_fail = 'temporary'
            self.assertRegex(sess.cmd('send_sms - %s' % SUBMIT.hex()), r' e=10 len=\d+ ref=0 code=42$')   # SEND_FAIL_RETRY
            modem.send_fail = 'permanent'
            self.assertRegex(sess.cmd('send_sms - %s' % SUBMIT.hex()), r' e=2 len=\d+ ref=0 code=42$')    # GENERIC_FAILURE
            modem.send_fail = None
            self.assertIn(' e=56 ', sess.cmd('send_sms - %sz' % SUBMIT.hex()))             # INVALID_SMS_FORMAT
            self.assertIn(' e=58 ', sess.cmd('send_sms 0791 %s' % SUBMIT.hex()))            # INVALID_SMSC_ADDRESS
            self.assertEqual(len(modem.sent_sms), 5)
            self.assertIn(' e=6 ', sess.cmd('dial 0123456789'))                           # calls still off
        finally:
            self.finish(sess)
        self.assertNotIn(9, sess.modem.asked)

    def test_sms_receive_and_ack(self):
        sess = Driver(SMS_ON)
        try:
            modem = sess.modem
            # A copy for one of BB10's clients: not taken.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 0x01, client=2)
            self.no_unsol(sess, start, 1003)
            # Transferred, the modem waits for an ack: the PDU as it came, then the ack with the transaction ID.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 0x0A0B0C0D)
            self.assertIn('len=%d pdu=%s' % (2 * len(DELIVER), DELIVER.hex()), sess.wait(r'^UNSOL 1003 ', start))
            self.assertIn(' e=0 ', sess.cmd('ack 1'))
            self.assertEqual(modem.acks, [(0x0A0B0C0D, 1, None)])
            # Android refuses it (memory full): a temporary failure, RP cause 41, TP unspecified.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 2)
            sess.wait(r'^UNSOL 1003 ', start)
            sess.cmd('ack 0 211')
            self.assertEqual(modem.acks[-1], (2, 0, bytes([41, 0xFF])))
            # A status report goes as one.
            start = sess.mark()
            modem.mt_transfer(REPORT, 3)
            self.assertIn('pdu=%s' % REPORT.hex(), sess.wait(r'^UNSOL 1004 ', start))
            sess.cmd('ack 1')
            self.assertEqual(modem.acks[-1], (3, 1, None))
            # Two at once: the second only after the first is acknowledged.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 4)
            modem.mt_transfer(DELIVER, 5)
            sess.wait(r'^UNSOL 1003 ', start)
            self.assertEqual(len(sess.seen(r'^UNSOL 1003 ', start)), 1)
            start = sess.mark()
            sess.cmd('ack 1')
            sess.wait(r'^UNSOL 1003 ', start)
            sess.cmd('ack 1')
            self.assertEqual([a[0] for a in modem.acks[-2:]], [4, 5])
            # No ack asked for: none sent.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 6, ack=False)
            sess.wait(r'^UNSOL 1003 ', start)
            sess.cmd('ack 1')
            # Stored by the modem (not BB10's delivery setting): read, given to Android, left stored (never deleted).
            start = sess.mark()
            modem.mt_stored(DELIVER, 0, 5)
            self.assertIn('pdu=%s' % DELIVER.hex(), sess.wait(r'^UNSOL 1003 ', start))
            sess.cmd('ack 1')
            self.assertIn((0, 5), modem.stored)
            # Not acknowledged in time (3 s in the host build): given up without an ack, the next one comes.
            start = sess.mark()
            modem.mt_transfer(DELIVER, 7)
            sess.wait(r'^UNSOL 1003 ', start)
            start = sess.mark()
            modem.mt_transfer(DELIVER, 8)
            self.assertEqual(sess.seen(r'^UNSOL 1003 ', start, 1), [])
            sess.wait(r'^UNSOL 1003 ', start, 10)
            sess.cmd('ack 1')
            self.assertEqual([a[0] for a in modem.acks[-2:]], [5, 8])
            self.assertIn(' e=0 ', sess.cmd('ack 1'))                                      # nothing waiting
        finally:
            log = self.finish(sess)
        self.assertEqual(sess.modem.deleted, [])
        self.assertNotIn(6, [a[0] for a in sess.modem.acks])
        self.assertNotIn(7, [a[0] for a in sess.modem.acks])
        self.assertEqual(log.count('no acknowledgement from Android'), 1, log)
        self.assertIn((5, 0x22), [(s, m) for s, _, m in sess.modem.requests])

    # --- SMS: the layout search ------------------------------------------------------------------------------

    def mt_given(self, sess, raw, tid=None, index=None):
        """Pushes one MT message (transferred with tid, or stored at index), acknowledges it; what Android got:
        (UNSOL id, hex PDU)."""
        start = sess.mark()
        if index is None:
            sess.modem.mt_transfer(raw, tid)
        else:
            sess.modem.mt_stored(raw, 0, index)
        line = sess.wait(r'^UNSOL 100[34] ', start)
        self.assertIn(' e=0 ', sess.cmd('ack 1'))
        return int(line.split()[1]), re.search(r' pdu=(\S*)', line).group(1)

    def test_sms_layout_standard(self):
        # The TPDU where the SMSC length octet puts it: the data goes unchanged (DELIVER and REPORT as in
        # test_sms_receive_and_ack; UCS2 read with raw read), one log line each with the header fields.
        sess = Driver(SMS_ON)
        try:
            self.assertEqual(self.mt_given(sess, DELIVER, tid=1), (1003, DELIVER.hex()))
            self.assertEqual(self.mt_given(sess, REPORT, tid=2), (1004, REPORT.hex()))
            self.assertEqual(self.mt_given(sess, SMSC + UCS2_TPDU, index=3), (1003, (SMSC + UCS2_TPDU).hex()))
        finally:
            log = self.finish(sess)
        self.assertEqual([a[:2] for a in sess.modem.acks], [(1, 1), (2, 1)])
        self.assertIn('sms: message given to Android: TPDU standard, %d bytes, mti 0, first 0x04, '
                      'oa 11 semi-octets type 0x81, pid 0, dcs 0, udl 5' % len(DELIVER), log)
        self.assertIn('sms: status report given to Android: TPDU standard, %d bytes, mti 2, first 0x06, '
                      'ra 11 semi-octets type 0x81' % len(REPORT), log)
        self.assertIn('sms: message given to Android: TPDU standard, %d bytes, mti 0, first 0x04, '
                      'oa 11 semi-octets type 0x81, pid 0, dcs 8, udl 8' % len(SMSC + UCS2_TPDU), log)
        self.assertEqual(log.count(' given to Android'), 3, log)

    def test_sms_layout_no_smsc(self):
        # No SMSC address in front of the TPDU: Android gets "00" and the TPDU. SRI_TPDU (read with raw read)
        # starts with 0x24, more than its length: before the search it was not taken at all.
        sess = Driver(SMS_ON)
        try:
            self.assertEqual(self.mt_given(sess, DELIVER_TPDU, tid=1), (1003, '00' + DELIVER_TPDU.hex()))
            self.assertEqual(self.mt_given(sess, REPORT_TPDU, tid=2), (1004, '00' + REPORT_TPDU.hex()))
            self.assertEqual(self.mt_given(sess, SRI_TPDU, index=3), (1003, '00' + SRI_TPDU.hex()))
            self.assertEqual(self.mt_given(sess, KSC_TPDU, tid=4), (1003, '00' + KSC_TPDU.hex()))
        finally:
            log = self.finish(sess)
        self.assertEqual([a[:2] for a in sess.modem.acks], [(1, 1), (2, 1), (4, 1)])
        self.assertIn('sms: message given to Android: TPDU at offset 0 (SMSC length octet 4), %d bytes, mti 0, '
                      'first 0x04, oa 11 semi-octets type 0x81, pid 0, dcs 0, udl 5' % len(DELIVER_TPDU), log)
        self.assertIn('sms: status report given to Android: TPDU at offset 0 (SMSC length octet 6), %d bytes, '
                      'mti 2, first 0x06, ra 11 semi-octets type 0x81' % len(REPORT_TPDU), log)
        self.assertIn('sms: message given to Android: TPDU at offset 0 (SMSC length octet 36), %d bytes, mti 0, '
                      'first 0x24, oa 11 semi-octets type 0x81, pid 0, dcs 0, udl 5' % len(SRI_TPDU), log)
        self.assertIn('sms: message given to Android: TPDU at offset 0 (SMSC length octet 4), %d bytes, mti 0, '
                      'first 0x04, oa 11 semi-octets type 0x81, pid 0, dcs 132, udl 8' % len(KSC_TPDU), log)

    def test_sms_layout_smsc_length_wrong(self):
        # The SMSC length octet says the TPDU starts two octets later than it does. Read the standard way,
        # LATE gives TP-DCS 0x21 (33, the month octet of TP-SCTS): the message Android could not read on the
        # phone. Android gets "00" and the TPDU, for a message, a status report and a UCS2 message.
        late = SHORT_SMSC + LATE_TPDU
        true_dcs = len(SHORT_SMSC) + 1 + len(LATE_ADDR) + 1
        self.assertEqual(dcs_read_standard(late), true_dcs + 2)
        self.assertEqual(late[dcs_read_standard(late)], 33)
        self.assertEqual(late[true_dcs], 0)
        sess = Driver(SMS_ON)
        try:
            self.assertEqual(self.mt_given(sess, late, tid=1), (1003, '00' + LATE_TPDU.hex()))
            self.assertEqual(self.mt_given(sess, SHORT_SMSC + REPORT_TPDU, tid=2), (1004, '00' + REPORT_TPDU.hex()))
            self.assertEqual(self.mt_given(sess, SHORT_SMSC + UCS2_TPDU, index=3), (1003, '00' + UCS2_TPDU.hex()))
        finally:
            log = self.finish(sess)
        self.assertEqual([a[:2] for a in sess.modem.acks], [(1, 1), (2, 1)])
        self.assertIn('sms: message given to Android: TPDU at offset 6 (SMSC length octet 7), %d bytes, mti 0, '
                      'first 0x04, oa 10 semi-octets type 0x81, pid 0, dcs 0, udl 5' % len(late), log)
        self.assertIn('sms: status report given to Android: TPDU at offset 6 (SMSC length octet 7), %d bytes, '
                      'mti 2, first 0x06, ra 11 semi-octets type 0x81' % len(SHORT_SMSC + REPORT_TPDU), log)
        self.assertIn('sms: message given to Android: TPDU at offset 6 (SMSC length octet 7), %d bytes, mti 0, '
                      'first 0x04, oa 11 semi-octets type 0x81, pid 0, dcs 8, udl 8' % len(SHORT_SMSC + UCS2_TPDU), log)
        # The log line has the address length, never its digits (finish checks the planted ones).
        self.assertNotIn(swapped('90' + fake_modem.PHONE_LIKE[:8]), log)

    def test_sms_layout_not_recognised(self):
        # No TPDU at any offset: the data goes unchanged, as a status report if the standard reading finds
        # TP-MTI 2 (it does in RANDOM), and the log says so. With no room for a TPDU after the SMSC length
        # octet either, the message is not taken and gets no ack (the network sends it again).
        report = RANDOM[1 + RANDOM[0]] & 3 == 2
        sess = Driver(SMS_ON)
        try:
            self.assertEqual(self.mt_given(sess, RANDOM, tid=1), (1004 if report else 1003, RANDOM.hex()))
            start = sess.mark()
            sess.modem.mt_transfer(NO_ROOM, 2)
            self.no_unsol(sess, start, 1003, 1004)
        finally:
            log = self.finish(sess)
        self.assertEqual([a[:2] for a in sess.modem.acks], [(1, 1)])
        self.assertIn('sms: %s given to Android as it came: TPDU not recognised (SMSC length octet 5), %d bytes' %
                      ('status report' if report else 'message', len(RANDOM)), log)
        self.assertIn('sms: a transferred message not taken (format 6, %d bytes); no ack sent' % len(NO_ROOM), log)

    def test_smsc(self):
        # GET reads the SMSC; SET is refused (the SMSC on the SIM or in NV is BB10's too): nothing sent.
        sess = Driver(SMS_ON)
        try:
            self.assertIn('value=+%s' % fake_modem.PHONE_LIKE, sess.cmd('smsc'))
            for value in ('+%s' % fake_modem.PHONE_LIKE, '"+%s",145' % fake_modem.PHONE_LIKE, '12ab'):
                self.assertIn(' e=6 ', sess.cmd('set_smsc %s' % value))
        finally:
            log = self.finish(sess)
        self.assertNotIn((5, 0x35), [(s, m) for s, _, m in sess.modem.requests])
        self.assertEqual(log.count('the SMSC is kept on the SIM or in NV and shared with BB10'), 3, log)

    def test_call_outgoing(self):
        sess = Driver(VOICE_ON)
        try:
            modem = sess.modem
            start = sess.mark()
            self.assertIn(' e=0 ', sess.cmd('dial 0123456789'))
            sess.wait(r'^UNSOL 1001 ', start)
            calls = sess.calls()
            self.assertEqual([(c['index'], c['state'], c['mt'], c['number'], c['toa']) for c in calls],
                             [(1, DIALING, 0, '0123456789', 129)])
            for qmi_state, ril_state in ((5, ALERTING), (3, ACTIVE)):
                start = sess.mark()
                modem.set_call(1, qmi_state)
                sess.wait(r'^UNSOL 1001 ', start)
                self.assertEqual([c['state'] for c in sess.calls()], [ril_state])
            self.assertIn(' e=0 ', sess.cmd('dtmf 5'))
            self.assertIn(' e=0 ', sess.cmd('dtmf_start 9'))
            self.assertIn(' e=0 ', sess.cmd('dtmf_stop'))
            self.assertIn(' e=44 ', sess.cmd('dtmf x'))                                    # INVALID_ARGUMENTS
            self.assertEqual(modem.dtmf, [(0x29, 1, '5'), (0x2A, 1, None), (0x29, 1, '9'), (0x2A, 1, None)])
            sess.cmd('set_mute 1')
            self.assertIn('int=1', sess.cmd('mute'))
            start = sess.mark()
            self.assertIn(' e=0 ', sess.cmd('hangup 1'))
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sess.calls(), [])
            self.assertIn('cause=16 vendor=qmi end reason 29', sess.cmd('last_fail'))        # NORMAL, client end
            # Ended by the network before it was answered (no service): unspecified.
            start = sess.mark()
            sess.cmd('dial 0123456789')
            sess.wait(r'^UNSOL 1001 ', start)
            start = sess.mark()
            modem.set_call(2, 9, end_reason=0x15)
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sess.calls(), [])
            self.assertIn('cause=65535 vendor=qmi end reason 21', sess.cmd('last_fail'))
            # Ended by the network after conversation: normal.
            start = sess.mark()
            sess.cmd('dial 0123456789')
            sess.wait(r'^UNSOL 1001 ', start)
            for state, reason in ((3, None), (9, 0x00F0)):
                start = sess.mark()
                modem.set_call(3, state, end_reason=reason)
                sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sess.calls(), [])
            self.assertIn('cause=16 vendor=qmi end reason 240', sess.cmd('last_fail'))
            self.assertIn(' e=41 ', sess.cmd('hangup_foreground'))                         # INVALID_STATE: none
            # An emergency number: refused here, nothing sent to the modem.
            dials = [m for s, _, m in modem.requests if s == 9].count(0x20)
            self.assertIn(' e=2 ', sess.cmd('dial 112'))
            self.assertIn(' e=2 ', sess.cmd('dial 911'))
            self.assertEqual([m for s, _, m in modem.requests if s == 9].count(0x20), dials)
            self.assertIn('vendor=emergency number refused', sess.cmd('last_fail'))
            self.assertEqual(sess.seen(r'^UNSOL 1018 ', 0, 0), [])                         # no ring for MO calls
        finally:
            log = self.finish(sess)
        self.assertEqual(log.count('an emergency number, refused'), 2, log)
        self.assertNotIn(5, sess.modem.asked)

    def test_call_incoming(self):
        sess = Driver(VOICE_ON)
        try:
            modem = sess.modem
            # An incoming call shown to one of BB10's clients only: nothing.
            start = sess.mark()
            modem.foreign_call(2)
            self.no_unsol(sess, start, 1001, 1018)
            start = sess.mark()
            modem.set_call(5, 2, number=fake_modem.PHONE_LIKE, direction=2)
            sess.wait(r'^UNSOL 1001 ', start)
            sess.wait(r'^UNSOL 1018 ', start)
            calls = sess.calls()
            self.assertEqual([(c['index'], c['state'], c['mt'], c['number'], c['pres']) for c in calls],
                             [(5, INCOMING, 1, fake_modem.PHONE_LIKE, 0)])
            start = sess.mark()
            modem.set_call(5, 2)                                                       # the same call again
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sess.seen(r'^UNSOL 1018 ', start), [])                         # one ring per call
            start = sess.mark()
            self.assertIn(' e=0 ', sess.cmd('answer'))
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual([c['state'] for c in sess.calls()], [ACTIVE])
            self.assertIn(' e=41 ', sess.cmd('answer'))                                    # nothing incoming
            # A second call waiting: rejected with hangup_waiting, the first stays.
            start = sess.mark()
            modem.set_call(6, 7, number=fake_modem.PHONE_LIKE, direction=2)
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sorted((c['index'], c['state']) for c in sess.calls()), [(5, ACTIVE), (6, WAITING)])
            start = sess.mark()
            self.assertIn(' e=0 ', sess.cmd('hangup_waiting'))
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual([(c['index'], c['state']) for c in sess.calls()], [(5, ACTIVE)])
            start = sess.mark()
            self.assertIn(' e=0 ', sess.cmd('hangup_foreground'))
            sess.wait(r'^UNSOL 1001 ', start)
            self.assertEqual(sess.calls(), [])
            self.assertIn('cause=16', sess.cmd('last_fail'))
        finally:
            self.finish(sess)
        ends = [m for s, _, m in sess.modem.requests if s == 9 and m == 0x21]
        self.assertEqual(len(ends), 2)

    def test_kernel_allow_list(self):
        # Patch 0124 opens exactly the messages these tests let the library send, with the same TLV rules.
        found = glob.glob(os.path.join(ROOT, 'kernel', 'msm8960', 'patches', '0124-*.patch'))
        self.assertEqual(len(found), 1, found)
        with open(found[0], encoding='utf-8') as f:
            text = f.read()
        names = {'WMS': 5, 'VOICE': 9}
        rows = re.findall(r'^\+\s*\{ Q20_QMI_(WMS|VOICE), (0x[0-9A-Fa-f]{4}), Q20_MDM_ALLOW_(WMS|VOICE), '
                          r'"((?:\\x[0-9a-f]{2})*)", "((?:\\x[0-9a-f]{2})*)" \},$', text, re.M)
        def types(x):
            return set(int(h, 16) for h in re.findall(r'\\x([0-9a-f]{2})', x))
        table = {(names[svc], int(msg, 16)): (gate, types(tlvs), types(need)) for svc, msg, gate, tlvs, need in rows}
        self.assertEqual(len(table), len(rows))
        self.assertEqual(set(table), WMS_MESSAGES | VOICE_MESSAGES)
        for key, (gate, tlvs, need) in table.items():
            self.assertEqual(names[gate], key[0], key)
            self.assertEqual(tlvs, TLVS_ALLOWED[key], key)
            self.assertEqual(need, TLVS_REQUIRED.get(key, set()), key)

def main():
    global WORK, HARNESS
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    WORK = os.path.abspath(sys.argv.pop(1))
    os.makedirs(WORK, exist_ok=True)
    HARNESS = os.path.join(WORK, 'ril-harness')
    cc = os.environ.get('CC', 'cc')
    source = os.environ.get('Q20_RIL_SOURCE', os.path.join(RIL, 'q20-ril.c'))
    subprocess.run([cc, '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-DQ20_RIL_HOST', '-I', os.path.join(HERE, 'include'), '-I', RIL, '-pthread', '-o', HARNESS,
                    os.path.join(HERE, 'harness.c'), source, os.path.join(RIL, 'qmi.c')],
                   check=True)
    unittest.main(verbosity=2)


if __name__ == '__main__':
    main()
