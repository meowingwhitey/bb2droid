#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Copies qmi-query to the Linux test shell over the USB serial port, runs its read-only
"channels" command and, only when --approved is given, the one approved query line.

    python3 -I tools/modem-sim/serial-query.py [--port DEV] [--wait-port S]
        [--approved 'query [-c DATAn_CNTL] [-t MS] [ITEM...]'] [--then-reboot]

The test shell is the root shell that the test initramfs (kernel q20_android_test_defconfig,
booted without an Android ramdisk) opens on the USB serial gadget; keep it from restarting into
BB10 with q20init.halt on the kernel command line (as for tools/modem-probe). This script waits
for the port, copies out/qmi-query.uue into /tmp on the phone (RAM), decodes it with busybox
uudecode, checks sha256sum against out/qmi-query.sha256, runs "/tmp/qmi-query channels", and
then, if --approved names a line, checks that the line is a query of the program's grammar and
runs exactly "/tmp/qmi-query <line>". --then-reboot sends "reboot -f" at the end, which restarts
the phone into BB10 through a watchdog bite.

Only the program's own QMIQ lines go to standard output (the program masks identifiers itself);
progress goes to standard error. Nothing is written to a file. Do not run a serial watcher
(tools/serial, tools/host-run/watch.sh) or tools/modem-probe/serial-run.py on the same port at
the same time.
"""

import argparse
import os
import re
import select
import sys
import termios
import time

HERE = os.path.dirname(os.path.abspath(__file__))
UUE = os.path.join(HERE, 'out', 'qmi-query.uue')
SUM = os.path.join(HERE, 'out', 'qmi-query.sha256')
REMOTE = '/tmp/qmi-query'
CHANNELS = ['DATA%d_CNTL' % n for n in (5, 6, 7, 8, 9, 12, 13, 14, 15, 16)]
ITEMS = ['version', 'opmode', 'caps', 'serving', 'signal', 'card', 'pkt', 'bearer', 'runtime', 'profiles',
         'dataformat']


def say(text):
    sys.stderr.write('[%s] %s\n' % (time.strftime('%H:%M:%S'), text))
    sys.stderr.flush()


def approved_words(line):
    """The words of an approved line, or None when it is not a query of the program's grammar."""
    words = line.split()
    if not words or words[0] != 'query':
        return None
    i, items = 1, []
    while i < len(words):
        w = words[i]
        if w == '-c' and i + 1 < len(words) and words[i + 1] in CHANNELS:
            i += 2
        elif w == '-t' and i + 1 < len(words) and re.fullmatch(r'\d{3,5}', words[i + 1]) \
                and 200 <= int(words[i + 1]) <= 10000:
            i += 2
        elif w in ITEMS and w not in items:
            items.append(w)
            i += 1
        else:
            return None
    return words


class Port:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[3] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.buffer = b''

    def send(self, data):
        if isinstance(data, str):
            data = data.encode('ascii')
        end = time.time() + 60
        while data:
            try:
                done = os.write(self.fd, data[:256])
            except BlockingIOError:
                done = 0
            if time.time() > end:
                raise OSError('the serial port takes no more input')
            data = data[done:]
            time.sleep(0.02)

    def lines(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            ready, _, _ = select.select([self.fd], [], [], 0.5)
            if not ready:
                continue
            data = os.read(self.fd, 65536)
            if not data:
                raise OSError('the serial port closed')
            self.buffer += data
            while b'\n' in self.buffer:
                line, self.buffer = self.buffer.split(b'\n', 1)
                yield line.decode('ascii', 'replace').replace('\r', '')

    def wait_for(self, wanted, timeout):
        for line in self.lines(timeout):
            if line.strip() == wanted:
                return True
        return False


def upload(port, text, want):
    port.send('\n')
    port.send('echo MS-HELLO\n')
    if not port.wait_for('MS-HELLO', 20):
        raise RuntimeError('the shell does not answer')
    port.send('stty -echo; echo MS-UPLOAD; cat > %s.uue; stty echo; echo MS-UPLOADED\n' % REMOTE)
    if not port.wait_for('MS-UPLOAD', 20):
        raise RuntimeError('the shell did not start the copy')
    port.send(text)
    port.send(b'\x04')
    if not port.wait_for('MS-UPLOADED', 120):
        raise RuntimeError('the copy did not finish')
    port.send('rm -f %s; uudecode -o %s %s.uue && chmod 755 %s && sha256sum %s; echo MS-SUM\n'
              % (REMOTE, REMOTE, REMOTE, REMOTE, REMOTE))
    got = None
    for line in port.lines(30):
        words = line.split()
        if len(words) == 2 and words[1] == REMOTE:
            got = words[0]
        if line.strip() == 'MS-SUM':
            break
    if got != want:
        raise RuntimeError('the program on the phone differs (sha256 %s, expected %s)' % (got, want))


def run(port, words, timeout):
    port.send('%s %s; echo MS-RC $?\n' % (REMOTE, ' '.join(words)))
    say('sent: qmi-query %s' % ' '.join(words))
    for line in port.lines(timeout):
        if line.startswith('QMIQ '):
            sys.stdout.write(line + '\n')
            sys.stdout.flush()
        elif line.startswith('MS-RC '):
            say('qmi-query %s finished, %s' % (words[0], line))
            return
    raise RuntimeError('no end of qmi-query %s within %d s' % (words[0], timeout))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--port', default='/dev/cu.usbmodemQ20TEST1')
    ap.add_argument('--wait-port', type=int, default=600, help='seconds to wait for the port')
    ap.add_argument('--approved', help='the approved query line, e.g. "query version opmode"')
    ap.add_argument('--then-reboot', action='store_true', help='send "reboot -f" at the end')
    args = ap.parse_args()
    query = None
    if args.approved is not None:
        query = approved_words(args.approved)
        if query is None:
            ap.error('--approved: not a query of the program (see README.md)')
    with open(UUE, 'rb') as f:
        text = f.read()
    with open(SUM) as f:
        want = f.read().split()[0]
    if b'\x04' in text or not text.startswith(b'begin-base64 ') or not text.endswith(b'====\n'):
        sys.exit('out/qmi-query.uue is not a uuencode base64 file: run build.sh')
    say('waiting for %s' % args.port)
    end = time.time() + args.wait_port
    while not os.path.exists(args.port):
        if time.time() > end:
            sys.exit('no port %s after %d s' % (args.port, args.wait_port))
        time.sleep(0.5)
    time.sleep(1)
    port = Port(args.port)
    say('port open')
    try:
        upload(port, text, want)
        say('qmi-query copied to %s, sha256 checked' % REMOTE)
        run(port, ['channels'], 60)
        if query:
            run(port, query, 120)
        if args.then_reboot:
            port.send('reboot -f\n')
            say('reboot -f sent')
    except (RuntimeError, OSError) as error:
        sys.stdout.flush()
        sys.exit('serial-query.py: %s' % error)
    return 0


if __name__ == '__main__':
    sys.exit(main())
