#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of imsd: built for the computer (cc -DIMS_REG_HOST) against fake_ims.py's card and
DNS server and fake_mt.py's P-CSCF, called party and caller on loopback, driven over its control
socket as the Android side will drive it.

    python3 -I tools/ims-probe/hosttest/test_imsd.py WORKDIR

WORKDIR receives the host build and the scratch files (under imsd/). No phone, no Docker.
"""

import os
import re
import select
import signal
import socket
import subprocess
import sys
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import fake_call  # noqa: E402
import fake_ims  # noqa: E402
import fake_mt  # noqa: E402
import test_ims_call  # noqa: E402
import test_ims_reg  # noqa: E402
from fake_ims import fake_modem  # noqa: E402
from fake_mt import chosen, qos, sdp_of  # noqa: E402

TOOL = None
NUMBER = test_ims_call.NUMBER
OUTPUT = 'out' + 'put'
REGISTERED = r'^registration state=registered reason=none expires=\d+$'


def secrets():
    return test_ims_call.secrets() + [fake_mt.CALLER, 'caller', 'anonymous']


def until(test, timeout=15, what='condition'):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        value = test()
        if value:
            return value
        time.sleep(0.02)
    raise AssertionError('not within %d s: %s' % (timeout, what))


class Client:
    """One client of the control socket. Events are read in order with wait(); the answer to a
    command is found by its seq value."""

    def __init__(self, path):
        for k in range(50):                    # the socket file is there a moment before it listens
            self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                self.s.connect(path)
                break
            except (ConnectionRefusedError, FileNotFoundError):
                self.s.close()
                if k == 49:
                    raise
                time.sleep(0.05)
        self.buf, self.lines, self.at, self.seq, self.closed = b'', [], 0, 0, False

    def pump(self, timeout):
        if self.closed or not select.select([self.s], [], [], timeout)[0]:
            return
        try:
            data = self.s.recv(65536)
        except ConnectionResetError:
            data = b''
        if not data:
            self.closed = True
            return
        self.buf += data
        while b'\n' in self.buf:
            line, _, self.buf = self.buf.partition(b'\n')
            self.lines.append(line.decode('ascii'))

    def wait(self, pattern, timeout=15):
        end = time.monotonic() + timeout
        while True:
            while self.at < len(self.lines):
                self.at += 1
                if re.search(pattern, self.lines[self.at - 1]):
                    return self.lines[self.at - 1]
            if time.monotonic() > end or self.closed:
                raise AssertionError('no line %r in:\n%s' % (pattern, '\n'.join(self.lines[-25:])))
            self.pump(0.2)

    def raw(self, data):
        self.s.sendall(data)

    def cmd(self, text, timeout=10):
        self.seq += 1
        first, tag = len(self.lines), 'c%d' % self.seq
        self.raw(('%s seq=%s\n' % (text, tag)).encode())
        end = time.monotonic() + timeout
        while True:
            for line in self.lines[first:]:
                if re.match(r'(ok|error) .*seq=%s$' % tag, line):
                    return line[:-len(' seq=' + tag)]
            if time.monotonic() > end or self.closed:
                raise AssertionError('no answer to %r in:\n%s' % (text.split(' ')[0], '\n'.join(self.lines[-25:])))
            self.pump(0.2)

    def mark(self):
        """Where the lines that come from now on start."""
        self.pump(0.3)
        while not self.closed and select.select([self.s], [], [], 0.05)[0]:
            self.pump(0)
        return len(self.lines)

    def since(self, first):
        self.pump(0)
        return self.lines[first:]

    def close(self):
        self.s.close()


class DaemonTest(unittest.TestCase):
    setUp = test_ims_reg.RegTest.setUp
    write_env = test_ims_reg.RegTest.write_env
    stop = test_ims_reg.RegTest.stop
    lines_in = test_ims_reg.RegTest.lines_in
    file = test_ims_call.CallTest.file
    settings = test_ims_call.CallTest.settings

    def tearDown(self):
        for c in getattr(self, 'clients', []):
            c.close()
        if self.pcscf is not None and not getattr(self, 'finished', False):        # the test failed before its end
            sys.stderr.write('\nother side: log %s errors %s error %s\n' % (self.pcscf.log[-12:], self.pcscf.errors[:6],
                                                                         self.pcscf.error))
        p = getattr(self, 'p', None)
        if p is not None and p.poll() is None:
            p.kill()
            p.wait()
        for t in (self.card, self.pcscf, self.dns):
            if t and t.is_alive():
                t.stop()
        test_ims_reg.RegTest.tearDown(self)

    # --- the other side, the program, its clients -----------------------------------------------
    def launch(self, *args, card=None, connect=True, wait=True, **net):
        net.setdefault('target', 'tel:' + NUMBER)
        image = fake_modem.Image(os.path.join(self.dir, 'smem.bin'), os.path.join(self.dir, 'ipc.bin'))
        self.card = fake_ims.Card(image, self.uim, **(card or {}))
        self.pcscf = self.net = fake_mt.DaemonNet(self.card, self.xlog, fake_ims.IMPI, fake_ims.IMPU_ISIM, **net)
        self.dns = fake_ims.Dns(self.pcscf.port)
        for t in (self.card, self.pcscf, self.dns):
            t.start()
        self.sock = os.path.join(self.sockdir, 'ctl')
        self.outfile = open(os.path.join(self.dir, 'output.txt'), 'wb')
        cmd = [TOOL, '-d', 'unix:' + self.uim, '-e', self.env, '--dns-port', str(self.dns.port), '--xfrm-log', self.xlog,
               '--rtnl-log', self.rlog, '-P', str(self.pcscf.port), '-u', self.sock, '-B', '1', '-f', self.settings()]
        self.p = subprocess.Popen(cmd + list(args), stdout=self.outfile, stderr=subprocess.PIPE)
        self.clients = []
        if not connect:
            return None
        c = self.client()
        if wait:
            c.wait(REGISTERED)
            until(lambda: self.net.sub and self.net.answers, what='the reg event NOTIFY answered')
        return c

    def client(self):
        until(lambda: os.path.exists(self.sock) or self.p.poll() is not None, what='the control socket')
        c = Client(self.sock)
        self.clients.append(c)
        return c

    def output(self):
        with open(os.path.join(self.dir, 'output.txt')) as f:
            return f.read()

    def finish(self, rc=0, how=signal.SIGTERM):
        if how is not None:
            self.p.send_signal(how)
        try:
            err = self.p.communicate(timeout=20)[1]
        finally:
            self.outfile.close()
            self.stop()
        self.finished = True
        out = self.output()
        self.assertEqual(err, b'')
        self.assertEqual(self.p.returncode, rc, out)
        lines = out.splitlines()
        for line in lines:
            self.assertTrue(line.startswith('IMSD '), line)
        self.assertTrue(lines[-1].startswith('IMSD RESULT rc=%d ' % rc), out)
        self.assertIsNone(re.search(r'\d{7}', out), 'a run of seven digits')
        self.assertIsNone(re.search(r'\d+\.\d+\.\d+\.\d+', out), 'an address')
        self.assertNotIn('@', out)
        for value in secrets():
            self.assertNotIn(value.lower(), out.lower())
        self.assertEqual(self.pcscf.errors, [], out)
        self.assertFalse(os.path.exists(self.sock))
        return out

    def stages(self):
        return [s for s, _, _ in self.net.seen]

    def codes(self, method='INVITE'):
        return [code for code, m, _ in self.net.mt_answers() if m == method] if self.net.mt else []

    def answer_of(self, code, method='INVITE'):
        return [a for c, m, a in self.net.mt_answers() if c == code and m == method][-1]

    def next_call(self):
        """The call is over for the client: when its last messages have passed, the other side forgets it."""
        time.sleep(0.3)
        self.net.do(self.net.new_call)
        until(lambda: self.net.invite is None and self.net.mt is None, what='the other side is ready')
        time.sleep(0.1)

    def call_to_phone(self, **kw):
        """INVITE to the phone; returns when this side has sent it."""
        self.net.mt = None
        self.net.do(lambda: self.net.mt_invite(**kw))
        until(lambda: self.net.mt, what='the INVITE has left')

    def wait_codes(self, want, method='INVITE'):
        try:
            until(lambda: self.codes(method) == want, 8)
        except AssertionError:
            self.fail('answers to %s: %s, not %s\n%s' % (method, self.codes(method), want, self.output()[-3000:]))

    def control_log(self):
        try:
            with open(self.ctl_log) as f:
                return f.read().splitlines()
        except FileNotFoundError:
            return []

    def dial(self, c, more=''):
        self.assertEqual(c.cmd('dial number=%s%s' % (NUMBER, more)), 'ok cmd=dial id=%d' % self.next_id())

    def next_id(self):
        self.ids = getattr(self, 'ids', 0) + 1
        return self.ids

    def incoming(self, c, **kw):
        """A call to the phone, up to the event that tells the client. Returns the event."""
        self.call_to_phone(**kw)
        line = c.wait(r'^call id=\d+ state=incoming ')
        self.next_id()
        return line

    def end_incoming(self, c, cause='missed'):
        self.net.do(self.net.mt_cancel)
        c.wait(r'^call id=%d state=ended direction=mt .* cause=%s sip_status=487 ' % (self.ids, cause))
        until(lambda: 487 in self.codes(), what='487')
        self.net.do(self.net.mt_ack)
        time.sleep(0.2)
        self.next_call()

    # --- the registration and the control socket ---------------------------------------------------
    def test_registers_tells_two_clients_and_stops(self):
        a = self.launch()
        b = self.client()
        a.mark()
        self.assertEqual(b.wait('^registration '), 'registration state=registered reason=none expires=600000')
        self.assertEqual(b.wait('^datacall '), 'datacall state=up')
        self.assertEqual(b.wait('^emergency '), 'emergency numbers=112,911,119,110,999,000,08,118')
        self.assertEqual(b.wait('^audio '), 'audio %s=earpiece volume=7 mute=off' % OUTPUT)
        first = a.mark()
        self.assertEqual(a.cmd('status'), 'ok cmd=status')
        self.assertEqual(a.since(first)[:4], ['registration state=registered reason=none expires=600000', 'datacall state=up',
                                              'emergency numbers=112,911,119,110,999,000,08,118',
                                              'audio %s=earpiece volume=7 mute=off' % OUTPUT])
        self.assertEqual(len(b.since(0)), 4)                       # "status" of one client tells the other nothing
        b.at = 4
        a.at = a.mark()
        self.assertEqual(a.cmd('volume level=3'), 'ok cmd=volume')
        for c in (a, b):                                           # what changes is told to both
            self.assertEqual(c.wait('^audio '), 'audio %s=earpiece volume=3 mute=off' % OUTPUT)
        self.assertEqual(b.cmd('audio %s=speaker' % OUTPUT), 'ok cmd=audio')
        for c in (a, b):
            self.assertEqual(c.wait('^audio '), 'audio %s=speaker volume=5 mute=off' % OUTPUT)
        self.assertEqual(self.control_log(), [])                   # no call: the sound card is not touched
        self.assertEqual(self.stages(), ['initial', 'protected'])
        out = self.finish()
        for c in (a, b):
            self.assertEqual(c.wait('^registration '), 'registration state=unregistered reason=stopping expires=0')
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.assertEqual(self.net.log, ['SUBSCRIBE'])
        ds = fake_ims.xfrm_read(self.xlog)
        self.assertEqual([d['type'] for d in ds], ['newsa'] * 4 + ['newpolicy'] * 4 + ['delpolicy'] * 4 + ['delsa'] * 4)
        self.lines_in(out, 'IMSD leftovers rule=removed table_entry=removed', 'IMSD control socket=listening',
                      'IMSD control client=connected slot=0', 'IMSD control client=connected slot=1',
                      'IMSD registration state=registered reason=none', 'IMSD control command=status outcome=ok',
                      'IMSD registration lost reason=stopping', 'IMSD deregister outcome=ok',
                      'IMSD cleanup states_removed=4 policies_removed=4 remove_errors=0', 'IMSD RESULT rc=0 stopped')

    def test_malformed_control_input(self):
        a = self.launch()
        b = self.client()
        b.wait('^audio ')
        cases = [('bogus', 'error cmd=unknown reason=unknown_command'),
                 ('number=1', 'error cmd=unknown reason=unknown_command'),
                 ('dial', 'error cmd=dial reason=bad_number'),
                 ('dial number=', 'error cmd=dial reason=bad_number'),
                 ('dial number=12ab', 'error cmd=dial reason=bad_number'),
                 ('dial number=1*2', 'error cmd=dial reason=bad_number'),
                 ('dial number=' + '1' * 33, 'error cmd=dial reason=bad_number'),
                 ('dial number=12 clir=maybe', 'error cmd=dial reason=bad_clir'),
                 ('dial number=112', 'error cmd=dial reason=emergency_not_supported'),
                 ('dial number=911 clir=on', 'error cmd=dial reason=emergency_not_supported'),
                 ('dial number=08', 'error cmd=dial reason=emergency_not_supported'),
                 ('answer', 'error cmd=answer reason=no_id'),
                 ('answer id=x', 'error cmd=answer reason=no_id'),
                 ('answer id=1', 'error cmd=answer reason=no_such_call'),
                 ('hangup id=4294967295', 'error cmd=hangup reason=no_such_call'),
                 ('reject id=1 busy', 'error cmd=reject reason=no_such_call'),
                 ('dtmf id=1 digits=1', 'error cmd=dtmf reason=no_such_call'),
                 ('mute id=1 on', 'error cmd=mute reason=no_such_call'),
                 ('hold id=1', 'error cmd=hold reason=no_such_call'),
                 ('resume id=1', 'error cmd=resume reason=no_such_call'),
                 ('audio', 'error cmd=audio reason=bad_' + OUTPUT),
                 ('audio %s=desk' % OUTPUT, 'error cmd=audio reason=bad_' + OUTPUT),
                 ('volume level=8', 'error cmd=volume reason=bad_level'),
                 ('volume level=-1', 'error cmd=volume reason=bad_level'),
                 ('volume', 'error cmd=volume reason=bad_level'),
                 ('set imei=12345', 'error cmd=set reason=bad_imei'),
                 ('set', 'error cmd=set reason=bad_imei'),
                 ('status a b c d e f g h', 'error cmd=unknown reason=too_many_words'),
                 ('  status  ', 'ok cmd=status')]
        for text, want in cases:
            with self.subTest(text=text.split('=')[0]):
                self.assertEqual(a.cmd(text), want)
        # What is no command at all: one answer each, without a seq
        first = a.mark()
        a.raw(b'\n\r\n\x01\x02\n' + 'caf\u00e9\n'.encode() + b'status seq=bad!\n' +
              b'dial number=112 seq=' + b'9' * 17 + b'\n')
        a.cmd('status')
        got = [x for x in a.since(first) if x.startswith(('ok', 'error'))]
        self.assertEqual(got[:6], ['error cmd=unknown reason=empty', 'error cmd=unknown reason=empty',
                                   'error cmd=unknown reason=bad_characters', 'error cmd=unknown reason=bad_characters',
                                   'ok cmd=status', 'error cmd=dial reason=emergency_not_supported'])
        # Two commands in one write, and one command in two
        first = a.mark()
        a.raw(b'status seq=p1\nstatus seq=p2\nsta')
        time.sleep(0.2)
        a.raw(b'tus seq=p3\n')
        until(lambda: [x for x in a.since(first) if x.startswith('ok')] == ['ok cmd=status seq=p%d' % k for k in (1, 2, 3)])
        # A line that is too long ends that client; the other one and the program go on
        a.raw(b'dial number=' + b'1' * 600)
        self.assertEqual(a.wait('^error cmd=unknown reason=line_too_long$'), 'error cmd=unknown reason=line_too_long')
        until(lambda: a.pump(0.1) or a.closed, what='the client is closed')
        self.assertEqual(b.cmd('status'), 'ok cmd=status')
        # More clients than there are places: the ninth is closed at once
        more = [self.client() for _ in range(7)]
        for c in more:
            c.wait('^audio ')
        ninth = self.client()
        until(lambda: ninth.pump(0.1) or ninth.closed, what='the ninth client is closed')
        self.assertEqual(ninth.lines, [])
        self.assertEqual(b.since(0)[8:], ['ok cmd=status seq=c1'])  # nothing of all this reached the other client
        out = self.finish()
        self.assertEqual(self.net.log, ['SUBSCRIBE'])              # and nothing reached the network
        self.assertIn('IMSD control command=unknown outcome=line_too_long', out)

    def test_client_mode(self):
        self.launch()
        base = [TOOL, '-u', self.sock, '-W', '1']
        p = subprocess.run(base + ['-X', 'status'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        self.assertEqual((p.returncode, p.stderr), (0, b''))
        self.assertEqual(p.stdout.decode().splitlines(), [
            'IMSD < registration state=registered reason=none expires=600000', 'IMSD < datacall state=up',
            'IMSD < emergency numbers=112,911,119,110,999,000,08,118', 'IMSD < audio %s=earpiece volume=7 mute=off' % OUTPUT]
            * 2 + ['IMSD < ok cmd=status', 'IMSD RESULT rc=0 ok'])
        number = self.file('number', NUMBER.encode() + b'\n')
        p = subprocess.run(base + ['-X', 'dial', '-c', number, '-W', '3'], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=20)
        text = p.stdout.decode()
        self.assertEqual((p.returncode, p.stderr), (0, b''), text)
        self.assertIn('IMSD < ok cmd=dial id=1\n', text)
        self.assertIn('IMSD < call id=1 state=active direction=mo number=# presentation=allowed', text)
        self.assertNotIn(NUMBER[1:], text)
        # the client went away without hanging up: the call is still there for the next one
        p = subprocess.run(base + ['-X', 'hangup id=1'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        self.assertIn('IMSD < call id=1 state=ended direction=mo number=# presentation=allowed cause=local_hangup',
                      p.stdout.decode())
        p = subprocess.run(base + ['-X', 'answer id=7'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        self.assertEqual(p.returncode, 7, p.stdout)
        self.assertIn('IMSD < error cmd=answer reason=no_such_call\n', p.stdout.decode())
        self.finish()
        p = subprocess.run(base + ['-X', 'status'], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
        self.assertEqual(p.stdout.decode(), 'IMSD RESULT rc=3 no_daemon\n')

    def test_quit_command_and_no_data_call_at_start(self):
        self.write_env(state='down')
        a = self.launch(wait=False)
        self.assertEqual(a.wait('reason=ims_data_call_down'),
                         'registration state=unregistered reason=ims_data_call_down expires=0')
        self.assertEqual(a.cmd('dial number=' + NUMBER), 'error cmd=dial reason=not_registered')
        first = a.mark()
        a.cmd('status')
        self.assertIn('datacall state=down', a.since(first))
        time.sleep(1.5)
        self.assertEqual(self.stages(), [])                        # nothing is tried while the file does not say up
        self.write_env()
        a.wait(REGISTERED)
        self.assertEqual(a.cmd('quit'), 'ok cmd=quit')
        a.wait('^registration state=unregistered reason=stopping')
        self.finish(how=None)
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])

    # --- calls the client starts ---------------------------------------------------------------------
    def test_call_dtmf_mute_hold_resume_and_a_second_call(self):
        a = self.launch(timer=None)
        b = self.client()
        self.dial(a)
        head = r'^call id=1 state=%s direction=mo number=\%s presentation=allowed cause=none sip_status=0 remote_hold=off'
        for c in (a, b):
            c.wait(head % ('dialing', NUMBER) + ' codec=none$')
            c.wait(head % ('alerting', NUMBER) + ' codec=none$')
            c.wait(head % ('active', NUMBER) + ' codec=amr-wb$')
        self.assertEqual(b.cmd('dial number=' + NUMBER), 'error cmd=dial reason=busy')     # one call at a time
        self.assertEqual(a.cmd('answer id=1'), 'error cmd=answer reason=bad_state')
        self.assertEqual(a.cmd('hangup id=2'), 'error cmd=hangup reason=no_such_call')
        until(lambda: len(self.net.rtp) > 20, what='RTP')
        started = self.control_log()
        self.assertEqual(len(started), 11)                         # the earpiece's controls; the loudspeaker's are not set
        self.assertFalse([x for x in started if 'RX5' in x or 'LINEOUT' in x])
        self.assertIn('set RX1 Digital Volume=84', started)
        # DTMF (RFC 4733): each digit is one event whose packets carry a growing duration, the last one three times
        self.assertEqual(a.cmd('dtmf id=1 digits=1#9 duration=100'), 'ok cmd=dtmf')
        self.assertEqual(a.cmd('dtmf id=1 digits=1x'), 'error cmd=dtmf reason=bad_digits')
        self.assertEqual(a.cmd('dtmf id=1 digits=1 duration=5'), 'error cmd=dtmf reason=bad_digits')
        until(lambda: len(self.net.events()) >= 21, what='telephone-event packets')
        time.sleep(0.3)
        ev = self.net.events()
        want = []
        for code in (1, 11, 9):
            want += [(code, 0, 320 * k) for k in range(1, 5)] + [(code, 1, 1600)] * 3
        self.assertEqual(ev, want)
        marks = [p[1] >> 7 for p in self.net.rtp if len(p) == 16 and p[1] & 0x7F == self.net.dtmf_pt]
        self.assertEqual(marks, ([1] + [0] * 6) * 3)               # the marker bit on each event's first packet
        seqs = [int.from_bytes(p[2:4], 'big') for p in self.net.rtp]
        self.assertEqual(seqs, [(seqs[0] + k) & 0xFFFF for k in range(len(seqs))])      # one sequence with the sound
        # mute: what is sent is silence, the stream goes on
        self.assertEqual(a.cmd('mute id=1 on'), 'ok cmd=mute')
        for c in (a, b):
            self.assertEqual(c.wait('^audio '), 'audio %s=earpiece volume=7 mute=on' % OUTPUT)
        n = len(self.net.rtp)
        until(lambda: len(self.net.rtp) > n + 10, what='RTP while muted')
        self.assertEqual(a.cmd('mute id=1 state=off'), 'ok cmd=mute')
        a.wait('^audio .* mute=off$')
        self.assertEqual(a.cmd('mute id=1'), 'error cmd=mute reason=bad_state_word')
        # the loudspeaker and its volume, while the call goes on
        self.assertEqual(a.cmd('audio %s=speaker' % OUTPUT), 'ok cmd=audio')
        self.assertEqual(a.cmd('volume level=3'), 'ok cmd=volume')
        a.wait('^audio %s=speaker volume=3 mute=off$' % OUTPUT)
        log = self.control_log()[11:]
        self.assertIn('set RX5 Digital Volume=76', log)        # level 5, where the loudspeaker starts
        self.assertEqual(log[-1], 'set RX5 Digital Volume=68')
        self.assertTrue([x for x in log if x.startswith('set LINEOUT2 Volume=')])
        self.assertEqual(a.cmd('audio %s=earpiece' % OUTPUT), 'ok cmd=audio')
        # hold and resume: INVITE inside the call with the agreed codec and the direction
        self.assertEqual(a.cmd('hold id=1'), 'ok cmd=hold')
        for c in (a, b):
            c.wait(head % ('held', NUMBER) + ' codec=amr-wb$')
        self.assertEqual(self.net.holds, ['a=sendonly'])
        self.assertEqual(a.cmd('dtmf id=1 digits=1'), 'error cmd=dtmf reason=held')
        self.assertEqual(a.cmd('hold id=1'), 'ok cmd=hold')        # already held: nothing is sent
        time.sleep(0.3)
        n = len(self.net.sound_packets())
        time.sleep(0.5)
        self.assertLessEqual(len(self.net.sound_packets()) - n, 30)
        self.assertEqual(b.cmd('resume id=1'), 'ok cmd=resume')
        for c in (a, b):
            c.wait(head % ('active', NUMBER) + ' codec=amr-wb$')
        self.assertEqual(self.net.holds, ['a=sendonly', 'a=sendrecv'])
        self.assertEqual(a.cmd('hangup id=1'), 'ok cmd=hangup')
        for c in (a, b):
            c.wait(r'^call id=1 state=ended direction=mo number=\%s presentation=allowed cause=local_hangup sip_status=0 '
                   % NUMBER)
        until(lambda: self.net.byes == 1)
        self.assertEqual(self.net.log, ['SUBSCRIBE', 'INVITE', 'ACK', 'INVITE-inside', 'ACK', 'INVITE-inside', 'ACK', 'BYE'])
        log = self.control_log()
        self.assertEqual(log[-1].split('=')[0], started[0].split('=')[0])       # set back, the first one last
        # The next call: ended by the other side
        self.next_call()
        self.net.call, self.net.bye_after = 'bye', 0.5
        time.sleep(0.2)
        n = len(log)
        self.dial(b)
        a.wait('^call id=2 state=active ')
        a.wait('^call id=2 state=ended direction=mo .* cause=remote_hangup sip_status=0 ')
        self.assertEqual(len(self.control_log()) - n, 22)
        first = a.mark()
        a.cmd('status')
        self.assertFalse([x for x in a.since(first) if x.startswith('call ')])
        out = self.finish()
        self.assertEqual(self.net.byes, 1)
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.lines_in(out, 'IMSD call_state id=1 state=held direction=mo cause=none sip_status=0',
                      'IMSD call_state id=1 state=ended direction=mo cause=local_hangup sip_status=0',
                      'IMSD call_state id=2 state=ended direction=mo cause=remote_hangup sip_status=0')

    def test_call_refused_hidden_number_and_hold_refused(self):
        a = self.launch(call='busy')
        self.net.privacy, self.net.from_uri = 'id', 'sip:anonymous%sanonymous.invalid' % fake_call.AT
        self.dial(a, ' clir=on')
        a.wait('^call id=1 state=dialing ')
        a.wait('^call id=1 state=ended direction=mo .* cause=busy sip_status=486 ')
        self.assertEqual(self.net.invite.one('from').split(';')[0], '<sip:anonymous%sanonymous.invalid>' % fake_call.AT)
        self.next_call()
        self.net.privacy, self.net.call = 'none', 'refuse-hold'
        time.sleep(0.2)
        self.dial(a, ' clir=off')
        a.wait('^call id=2 state=active ')
        self.assertEqual(a.cmd('hold id=2'), 'ok cmd=hold')
        self.assertEqual(a.wait('^error '), 'error id=2 reason=hold_failed sip_status=488')
        first = a.mark()
        a.cmd('status')
        self.assertTrue([x for x in a.since(first) if x.startswith('call id=2 state=active ')])
        n = len(self.net.sound_packets())
        until(lambda: len(self.net.sound_packets()) > n + 10, what='sound goes on after the refusal')
        out = self.finish()                                        # the signal ends the call first
        a.wait('^call id=2 state=ended direction=mo .* cause=local_hangup ')
        self.assertEqual(self.net.byes, 1)
        self.assertIn('IMSD signal stopping=call_first', out)

    def test_call_without_an_answer(self):
        a = self.launch('-w', '5', call='silent')
        self.dial(a)
        a.wait('^call id=1 state=ended direction=mo .* cause=timeout sip_status=')        # 100 only: nothing from the far side
        self.next_call()
        self.net.call = 'ring'
        time.sleep(0.2)
        self.dial(a)
        a.wait('^call id=2 state=alerting ')
        a.wait('^call id=2 state=ended direction=mo .* cause=no_answer sip_status=', 20)
        self.next_call()
        self.dial(a)
        a.wait('^call id=3 state=alerting ')
        self.assertEqual(a.cmd('hangup id=3'), 'ok cmd=hangup')
        a.wait('^call id=3 state=ended direction=mo .* cause=local_hangup sip_status=487 ')
        self.finish()
        self.assertEqual(self.net.log.count('CANCEL'), 3)          # also for the one that only got 100

    def test_call_without_sound_from_the_other_side(self):
        a = self.launch('-M', '2', echo=False, rtcp=False)
        self.dial(a)
        a.wait('^call id=1 state=active ')
        a.wait('^call id=1 state=ended direction=mo .* cause=media_timeout sip_status=0 ')
        self.finish()
        self.assertEqual(self.net.byes, 1)

    # --- calls to the phone ------------------------------------------------------------------------
    def test_incoming_call_answered_and_ended_by_each_side(self):
        a = self.launch()
        b = self.client()
        line = self.incoming(a)
        self.assertEqual(line, 'call id=1 state=incoming direction=mt number=+%s presentation=allowed cause=none '
                               'sip_status=0 remote_hold=off codec=amr-wb' % fake_mt.CALLER)
        b.wait('^call id=1 state=incoming ')
        self.assertEqual(self.codes(), [100, 180])
        ring = self.answer_of(180)
        self.assertEqual(ring.get('via'), ['SIP/2.0/UDP %s:%d;branch=%s' % (fake_ims.LOOPBACK, self.net.port_ps,
                                                                           self.net.mt['branch']),
                                           'SIP/2.0/UDP %s:5070;branch=z9hG4bKfar%d' % (fake_call.FAR, self.net.mt_serial)])
        self.assertEqual(ring.get('record-' + fake_call.RT.lower()), self.net.rr_mt)
        self.assertRegex(ring.one('to'), r'^<%s>;tag=[0-9a-f]{12}$' % re.escape(self.net.impu))
        self.assertEqual((ring.one('from'), ring.one('cseq'), ring.body), (self.net.mt['from'], '20 INVITE', b''))
        self.assertEqual(self.control_log(), [])                   # ringing: the sound card is not open
        self.assertEqual(b.cmd('dial number=' + NUMBER), 'error cmd=dial reason=busy')
        self.assertEqual(a.cmd('hold id=1'), 'error cmd=hold reason=bad_state')
        self.assertEqual(a.cmd('answer id=1'), 'ok cmd=answer')
        for c in (a, b):
            c.wait('^call id=1 state=active direction=mt ')
        self.wait_codes([100, 180, 200])
        ok = self.answer_of(200)
        self.assertEqual(chosen(ok), ('AMR-WB/16000', 0))          # AMR-WB before AMR, in the first format offered
        lines = sdp_of(ok)
        self.assertRegex([x for x in lines if x.startswith('m=')][0], r'^m=audio \d+ RTP/AVP 104 102$')
        self.assertIn('a=rtpmap:102 telephone-event/16000', lines)
        self.assertIn('a=sendrecv', lines)
        self.assertRegex(ok.one('contact'), r'^<sip:[^>]+>;\+g\.3gpp\.icsi-ref=')
        self.assertEqual(ok.one('to'), ring.one('to'))
        self.assertEqual(a.cmd('answer id=1'), 'error cmd=answer reason=bad_state')
        self.net.do(self.net.mt_ack)
        until(lambda: len(self.net.sound_packets()) > 20, what='RTP to the caller')
        self.assertEqual(len(self.control_log()), 11)
        # another INVITE meanwhile: busy
        first = self.net.mt
        self.net.do(lambda: self.net.mt_invite(call_id='second-call'))
        until(lambda: self.net.mt is not first and self.codes() == [486], what='486 for another call')
        self.net.mt = first
        self.assertEqual(a.cmd('dtmf id=1 digits=5'), 'ok cmd=dtmf')
        until(lambda: len(self.net.events()) >= 10, what='telephone-event packets')
        # the caller holds and resumes
        self.net.do(lambda: self.net.mt_hold('a=sendonly'))
        a.wait('^call id=1 state=active direction=mt .* remote_hold=on ')
        self.net.do(lambda: self.net.mt_hold('a=sendrecv'))
        a.wait('^call id=1 state=active direction=mt .* remote_hold=off ')
        until(lambda: self.codes().count(200) == 3, what='both offers answered')
        way = [[x for x in sdp_of(m) if x in ('a=recvonly', 'a=sendrecv', 'a=sendonly', 'a=inactive')]
               for code, method, m in self.net.mt_answers() if (code, method) == (200, 'INVITE')]
        self.assertEqual(way, [['a=sendrecv'], ['a=recvonly'], ['a=sendrecv']])
        # this side holds, resumes and hangs up: its requests go the recorded way
        self.assertEqual(a.cmd('hold id=1'), 'ok cmd=hold')
        a.wait('^call id=1 state=held direction=mt ')
        self.assertEqual(a.cmd('resume id=1'), 'ok cmd=resume')
        a.wait('^call id=1 state=active direction=mt ')
        self.assertEqual(a.cmd('hangup id=1'), 'ok cmd=hangup')
        a.wait(r'^call id=1 state=ended direction=mt number=\+%s presentation=allowed cause=local_hangup sip_status=0 '
               % fake_mt.CALLER)
        until(lambda: self.net.byes == 1)
        self.assertEqual(len(self.control_log()), 22)
        # the next one over TCP, the number hidden, ended by the caller
        self.next_call()
        line = self.incoming(a, over='tcp', identity='hidden')
        self.assertEqual(line, 'call id=2 state=incoming direction=mt number= presentation=restricted cause=none '
                               'sip_status=0 remote_hold=off codec=amr-wb')
        self.assertEqual(a.cmd('answer id=2'), 'ok cmd=answer')
        self.wait_codes([100, 180, 200])
        self.net.do(self.net.mt_ack)
        a.wait('^call id=2 state=active ')
        time.sleep(0.5)
        self.net.do(self.net.mt_bye)
        a.wait('^call id=2 state=ended direction=mt number= presentation=restricted cause=remote_hangup sip_status=0 ')
        self.wait_codes([200], 'BYE')
        out = self.finish()
        self.lines_in(out, 'IMSD incoming id=1 over=udp offer=sdp preconditions=no reliable_required=no identity=asserted '
                           'proxies=2',
                      'IMSD incoming id=2 over=tcp offer=sdp preconditions=no reliable_required=no identity=hidden proxies=2',
                      'IMSD incoming ack=received')

    def test_incoming_call_cancelled_repeated_rejected_and_nobody_listening(self):
        a = self.launch()
        # the INVITE sent again gets the last answer again; CANCEL: 200 and 487, "missed"
        self.incoming(a, identity='from')
        self.net.do(self.net.mt_again)
        self.wait_codes([100, 180, 180])
        self.assertEqual(self.net.mt_answers()[1][2].raw, self.net.mt_answers()[2][2].raw)
        self.net.do(self.net.mt_cancel)
        self.assertEqual(a.wait('^call id=1 state=ended '),
                         'call id=1 state=ended direction=mt number=+%s presentation=allowed cause=missed sip_status=487 '
                         'remote_hold=off codec=amr-wb' % fake_mt.CALLER)
        self.wait_codes([100, 180, 180, 487])
        self.wait_codes([200], 'CANCEL')
        self.assertEqual(self.answer_of(487).one('to'), self.answer_of(180).one('to'))
        self.assertEqual(a.cmd('answer id=1'), 'error cmd=answer reason=no_such_call')
        time.sleep(0.7)                                            # no ACK yet: the 487 is sent again (UDP)
        self.assertGreaterEqual(self.codes().count(487), 2)
        self.net.do(self.net.mt_ack)
        time.sleep(0.3)
        n = self.codes().count(487)
        time.sleep(1.2)
        self.assertEqual(self.codes().count(487), n)               # and not after the ACK
        self.next_call()
        # reject: 603, with "busy" 486
        for k, (word, code) in enumerate(((' busy', 486), ('', 603), (' reason=busy', 486))):
            self.incoming(a, over='tcp' if k else 'udp')
            self.assertEqual(a.cmd('reject id=%d%s' % (self.ids, word)), 'ok cmd=reject')
            a.wait('^call id=%d state=ended direction=mt .* cause=rejected sip_status=%d ' % (self.ids, code))
            self.wait_codes([100, 180, code])
            self.net.do(self.net.mt_ack)
            time.sleep(0.2)
            self.next_call()
        # what cannot be a call
        for extra, body, code in ((['Require: 100rel, foo'], None, 420), ([], b'v=0\r\nm=video 9 RTP/AVP 96\r\n', 488),
                                  ([], self.net.offer(wb=False).replace(b'AMR/8000', b'PCMU/8000'), 488)):
            self.call_to_phone(extra=extra, body=body)
            until(lambda: self.codes() == [code], what=str(code))
            if code == 420:
                self.assertEqual(self.answer_of(420).one('unsupported'), 'foo')
            self.next_call()
        self.assertEqual(a.cmd('status'), 'ok cmd=status')
        # AMR only in the offer
        self.call_to_phone(body=self.net.offer(wb=False))
        self.assertRegex(a.wait('^call id=5 state=incoming '), ' codec=amr$')
        self.next_id()
        self.assertEqual(a.cmd('answer id=5'), 'ok cmd=answer')
        self.wait_codes([100, 180, 200])
        self.assertEqual(chosen(self.answer_of(200)), ('AMR/8000', 0))
        # no ACK: the 200 is sent again
        until(lambda: self.codes().count(200) == 2, what='the 200 again')
        self.net.do(self.net.mt_ack)
        time.sleep(0.3)
        self.net.do(self.net.mt_bye)
        a.wait('^call id=5 state=ended .* cause=remote_hangup ')
        self.next_call()
        # no client: 480, nothing rings
        a.close()
        self.clients = []
        time.sleep(0.5)
        self.call_to_phone()
        until(lambda: self.codes() == [480], what='480')
        out = self.finish()
        self.assertEqual(self.net.log, ['SUBSCRIBE'])
        self.assertIn('IMSD incoming invite=repeated', out)

    def test_incoming_call_with_preconditions(self):
        """RFC 3312 with RFC 3262, as a table: the caller's precondition lines, what it supports or
        requires, and the answers up to the ringing."""
        a = self.launch()
        ours = ['a=curr:qos local sendrecv', 'a=curr:qos remote %s', 'a=des:qos optional local sendrecv',
                'a=des:qos %s remote sendrecv']
        table = [
            # name, lines of the offer, more header lines, 183?, lines of its answer, UPDATE needed?
            ('segmented', qos('segmented', 'none'), [], True,
             [ours[0], ours[1] % 'none', ours[2], ours[3] % 'mandatory', 'a=conf:qos remote sendrecv'], True),
            ('segmented, the caller ready', qos('segmented', 'sendrecv'), [], True,
             [ours[0], ours[1] % 'sendrecv', ours[2], ours[3] % 'mandatory'], False),
            ('segmented, optional', qos('segmented', 'none', 'optional'), [], True,
             [ours[0], ours[1] % 'none', ours[2], ours[3] % 'optional', 'a=conf:qos remote sendrecv'], False),
            ('end to end', qos('e2e', 'none'), ['Require: precondition'], True,
             ['a=curr:qos e2e none', 'a=des:qos mandatory e2e sendrecv', 'a=conf:qos e2e sendrecv'], True),
            ('lines without the extension', qos('segmented', 'none'), None, False, [], False),
        ]
        for name, lines, extra, progress, want, update in table:
            with self.subTest(name=name):
                a.at = a.mark()
                plain = extra is None
                kw = {'body': self.net.offer(lines), 'extra': extra or []}
                if plain:                                # neither 100rel nor precondition supported
                    kw['supported'] = 'timer'
                self.call_to_phone(**kw)
                if not progress:
                    a.wait('^call id=%d state=incoming ' % self.next_id())
                    self.assertEqual(self.codes(), [100, 180])
                    self.end_incoming(a)
                    continue
                self.wait_codes([100, 183])
                early = self.answer_of(183)
                self.assertEqual(early.one('require'), '100rel, precondition')
                self.assertRegex(early.one('rseq'), r'^\d+$')
                self.assertEqual([x for x in sdp_of(early) if 'qos' in x], want)
                self.assertEqual(chosen(early), ('AMR-WB/16000', 0))
                self.assertRegex(early.one('contact'), r'^<sip:')
                a.mark()
                self.assertEqual(a.lines[a.at:], [], a.lines)      # the client has heard nothing yet
                self.net.do(self.net.mt_prack)
                self.wait_codes([200], 'PRACK')
                if update:
                    time.sleep(0.3)
                    self.assertEqual(self.codes(), [100, 183])
                    kind = 'e2e' if 'e2e' in lines[0] else 'segmented'
                    ready = qos(kind, 'sendrecv')
                    if kind == 'segmented':
                        ready[1] = 'a=curr:qos remote sendrecv'
                    self.net.do(lambda: self.net.mt_update(self.net.offer(ready)))
                    self.wait_codes([200], 'UPDATE')
                    back = [x for x in sdp_of(self.answer_of(200, 'UPDATE')) if 'qos' in x]
                    self.assertEqual(back, [x.replace(' none', ' sendrecv') for x in want if 'conf' not in x])
                a.wait('^call id=%d state=incoming ' % self.next_id())
                self.wait_codes([100, 183, 180])
                self.assertEqual((self.answer_of(180).get('rseq'), self.answer_of(180).body), ([], b''))
                if name == 'segmented':                            # answered: the 200 has no SDP, it went in the 183
                    self.assertEqual(a.cmd('answer id=%d' % self.ids), 'ok cmd=answer')
                    self.wait_codes([100, 183, 180, 200])
                    self.assertEqual(self.answer_of(200).body, b'')
                    self.net.do(self.net.mt_ack)
                    a.wait('^call id=%d state=active ' % self.ids)
                    until(lambda: len(self.net.sound_packets()) > 10, what='RTP')
                    self.net.do(self.net.mt_bye)
                    a.wait('^call id=%d state=ended .* cause=remote_hangup ' % self.ids)
                    self.next_call()
                else:
                    self.end_incoming(a)
        # 100rel required, no preconditions: 180 with the SDP answer, sent reliably; "answer" waits for the PRACK
        self.call_to_phone(extra=['Require: 100rel'])
        a.wait('^call id=%d state=incoming ' % self.next_id())
        self.assertEqual(self.codes(), [100, 180])
        ring = self.answer_of(180)
        self.assertEqual((ring.one('require'), chosen(ring)), ('100rel', ('AMR-WB/16000', 0)))
        self.assertEqual(a.cmd('answer id=%d' % self.ids), 'ok cmd=answer')
        time.sleep(0.3)
        self.assertEqual(self.codes(), [100, 180])
        self.net.do(self.net.mt_prack)
        self.wait_codes([100, 180, 200])
        self.assertEqual(self.answer_of(200).body, b'')
        self.net.do(self.net.mt_ack)
        a.wait('^call id=%d state=active ' % self.ids)
        self.net.do(self.net.mt_bye)
        a.wait('^call id=%d state=ended ' % self.ids)
        self.next_call()
        # a reliable answer that gets no PRACK is sent again
        self.call_to_phone(body=self.net.offer(qos('segmented', 'none')))
        until(lambda: self.codes() == [100, 183, 183], what='the 183 again')
        self.net.do(self.net.mt_cancel)
        until(lambda: 487 in self.codes(), what='487')
        self.net.do(self.net.mt_ack)
        out = self.finish()
        self.assertEqual(self.net.log, ['SUBSCRIBE'])
        self.lines_in(out, 'IMSD incoming id=1 over=udp offer=sdp preconditions=yes other_side_ready=no '
                           'reliable_required=no identity=asserted proxies=2',
                      'IMSD incoming update=sdp other_side_ready=yes', 'IMSD incoming prack=received')

    # --- the registration over time ------------------------------------------------------------------
    def test_registration_refreshed_then_lost_and_made_again(self):
        a = self.launch(grant=4, grant_again=600000)
        self.assertEqual(a.lines[a.at - 1], 'registration state=registered reason=none expires=4')
        self.assertEqual(a.wait('^registration '), 'registration state=registered reason=none expires=600000')
        self.assertEqual(self.stages(), ['initial', 'protected', 'refresh'])
        # a call goes on while the network ends the registration
        self.dial(a)
        a.wait('^call id=1 state=active ')
        self.net.do(self.net.end_registration)
        a.wait('^call id=1 state=ended direction=mo .* cause=registration_lost sip_status=0 ')
        self.assertEqual(a.wait('^registration '),
                         'registration state=unregistered reason=terminated_by_network expires=0')
        self.assertEqual(a.cmd('dial number=' + NUMBER), 'error cmd=dial reason=not_registered')
        self.assertEqual(a.wait('^registration '), 'registration state=registering reason=terminated_by_network expires=0')
        self.assertEqual(a.wait('^registration '), 'registration state=registered reason=none expires=4')
        self.assertEqual(self.net.initials, 2)
        self.assertNotIn('deregister', self.stages())              # nothing is said to a network that ended it
        until(lambda: self.net.sub and len(self.net.answers) >= 3, what='the reg event again')
        # calls work on the new registration, in both directions
        self.net.grant_again = 600000
        self.dial(a)
        a.wait('^call id=2 state=active ')
        self.assertEqual(a.cmd('hangup id=2'), 'ok cmd=hangup')
        a.wait('^call id=2 state=ended ')
        self.next_call()
        self.next_id()
        self.incoming(a)
        self.ids -= 1
        self.end_incoming(a)
        # the REGISTER again is refused
        a.wait('^registration state=registered reason=none expires=600000$')
        self.net.again, self.net.grant_again = '403', None
        self.assertEqual(a.cmd('deregister'), 'ok cmd=deregister')
        self.assertEqual(a.wait('^registration '), 'registration state=unregistered reason=deregistered expires=0')
        until(lambda: self.stages()[-1] == 'deregister')
        time.sleep(1.5)
        self.assertEqual(self.net.initials, 2)                     # told to stay away: nothing is tried
        self.net.grant = 2
        self.assertEqual(a.cmd('set imei=490154203237518'), 'ok cmd=set')       # the example of TS 23.003
        self.net.instance = 'urn:gsma:imei:49015420-323751-0'
        self.assertEqual(a.cmd('register'), 'ok cmd=register')
        a.wait('^registration state=registered reason=none expires=2$')
        self.assertEqual(a.wait('^registration state=unregistered '),
                         'registration state=unregistered reason=refresh_failed expires=0')
        self.net.again, self.net.grant = '200', 600000
        a.wait(REGISTERED)
        self.assertEqual(self.net.initials, 4)
        out = self.finish()
        ds = [d['type'] for d in fake_ims.xfrm_read(self.xlog)]
        self.assertEqual((ds.count('newsa'), ds.count('delsa'), ds.count('newpolicy'), ds.count('delpolicy')),
                         (16, 16, 16, 16))                         # every SA and policy of the four registrations removed
        self.lines_in(out, 'IMSD registration lost reason=terminated_by_network', 'IMSD retry in_s=1',
                      'IMSD registration lost reason=deregistered', 'IMSD registration lost reason=refresh_failed',
                      'IMSD registration lost reason=stopping')

    def test_new_challenge_inside_the_registration_and_calls_after_it(self):
        a = self.launch(grant=4, grant_again=600000, again='401', notify='tcp')
        a.wait('^registration state=registered reason=none expires=600000$')
        self.assertEqual(self.stages(), ['initial', 'protected', 'refresh', 'reauth'])
        self.assertEqual(self.card.auth_results, ['ok', 'ok'])
        time.sleep(0.3)
        self.incoming(a, over='tcp')                               # to the same server port, inside the new SAs
        self.assertEqual(a.cmd('answer id=1'), 'ok cmd=answer')
        self.wait_codes([100, 180, 200])
        self.net.do(self.net.mt_ack)
        until(lambda: len(self.net.sound_packets()) > 10, what='RTP')
        self.assertEqual(a.cmd('hangup id=1'), 'ok cmd=hangup')
        a.wait('^call id=1 state=ended ')
        until(lambda: self.net.byes == 1)
        out = self.finish()
        self.assertIn('IMSD refresh outcome=ok status=200 sas=new', out)
        ds = [d['type'] for d in fake_ims.xfrm_read(self.xlog)]
        self.assertEqual((ds.count('newsa'), ds.count('delsa')), (8, 8))

    def test_data_call_goes_down_and_comes_back(self):
        a = self.launch()
        self.dial(a)
        a.wait('^call id=1 state=active ')
        self.write_env(state='down')
        a.wait('^call id=1 state=ended direction=mo .* cause=registration_lost ')
        self.assertEqual(a.wait('^registration '), 'registration state=unregistered reason=ims_data_call_down expires=0')
        self.assertEqual(len(self.control_log()), 22)              # the sound card is closed
        time.sleep(2.5)
        self.assertEqual(self.net.initials, 1)
        first = a.mark()
        a.cmd('status')
        self.assertIn('datacall state=down', a.since(first))
        self.write_env()
        a.wait(REGISTERED)
        self.assertEqual(self.net.initials, 2)
        self.next_call()
        self.dial(a)
        a.wait('^call id=2 state=active ')
        out = self.finish()
        self.assertIn('IMSD registration lost reason=ims_data_call_down', out)
        self.assertEqual(self.stages().count('deregister'), 1)

    def test_usage(self):
        for args in (['-u', 'relative'], ['-E', '12,,3'], ['-E', 'x'], ['-B', '0'], ['-O', 'root'], ['-X', ''],
                     ['-c', 'file'], ['-s', 'Bad Name'], ['-M', '601'], ['-6'], ['-k'], ['--nothing']):
            p = subprocess.run([TOOL] + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
            out = p.stdout.decode()
            self.assertEqual((p.returncode, p.stderr), (2, b''), args)
            self.assertTrue(out.startswith('IMSD usage [-u SOCKET | -s INIT_SOCKET_NAME]'), out)
            self.assertTrue(out.endswith('IMSD RESULT rc=2 usage\n'), out)

    def test_emergency_list_of_the_option(self):
        a = self.launch('-E', '555,17')
        b = self.client()
        self.assertEqual(b.wait('^emergency '), 'emergency numbers=555,17')
        self.assertEqual(a.cmd('dial number=555'), 'error cmd=dial reason=emergency_not_supported')
        self.assertEqual(a.cmd('dial number=17'), 'error cmd=dial reason=emergency_not_supported')
        self.finish()
        self.assertEqual(self.net.log, ['SUBSCRIBE'])


def main():
    global TOOL
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    work = os.path.abspath(sys.argv.pop(1))
    test_ims_reg.WORK = os.path.join(work, 'imsd')
    os.makedirs(test_ims_reg.WORK, exist_ok=True)
    TOOL = os.path.join(work, 'imsd-host')
    cc = os.environ.get('CC', 'cc')
    codecs = os.path.join(work, 'codecs')                     # the speech codecs of third_party/, for the computer
    if not os.path.isdir(codecs) or not [n for n in os.listdir(codecs) if n.endswith('.o')]:
        subprocess.run(['sh', os.path.join(TOP, 'codecs.sh'), TOP, codecs, cc, '-O2'], check=True)
    objects = sorted(os.path.join(codecs, n) for n in os.listdir(codecs) if n.endswith('.o'))
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-DIMS_REG_HOST', '-o', TOOL,
                    os.path.join(TOP, 'imsd.c')] + objects + ['-lm'], check=True)
    unittest.main(verbosity=2)


if __name__ == '__main__':
    main()
