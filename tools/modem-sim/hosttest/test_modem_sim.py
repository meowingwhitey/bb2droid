#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of tools/modem-sim: qmi-query (host build) against fake_modem.py, and
bb10-sim-status.sh against a made-up PPS tree under sh, ksh and dash (those found).

    python3 -I tools/modem-sim/hosttest/test_modem_sim.py WORKDIR

WORKDIR receives the host build and the scratch files. No phone, no Docker.
"""

import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import fake_modem  # noqa: E402

WORK = None
TOOL = None
SEVEN_DIGITS = re.compile(r'\d{7}')
ALL_ITEMS = ['version', 'opmode', 'caps', 'serving', 'signal', 'syssel', 'sysinfo', 'siginfo', 'card', 'pkt', 'bearer', 'runtime', 'profiles',
             'dataformat']


def no_identifiers(test, text):
    test.assertIsNone(SEVEN_DIGITS.search(text), 'a run of seven digits in the output')
    for value in fake_modem.PLANTED:
        for part in (value, value[:7], value[-7:]):
            test.assertNotIn(part, text)


class QueryTest(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(WORK, self.id().rsplit('.', 1)[-1])
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.smem = os.path.join(self.dir, 'smem.bin')
        self.ipc = os.path.join(self.dir, 'ipc.bin')

    def image(self, **kw):
        return fake_modem.Image(self.smem, self.ipc, **kw)

    def run_tool(self, *args, timeout=60):
        p = subprocess.run([TOOL, '--smem', self.smem, '--ipc', self.ipc] + list(args),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        out = p.stdout.decode('ascii')
        self.assertEqual(p.stderr, b'')
        for line in out.splitlines():
            self.assertTrue(line.startswith('QMIQ '), line)
        self.assertTrue(out.splitlines()[-1].startswith('QMIQ RESULT rc=%d ' % p.returncode), out)
        return p.returncode, out

    def with_modem(self, *args, channel='DATA5_CNTL', mode='normal', start_at=0, stale=False, image=None):
        image = image or self.image()
        modem = fake_modem.Modem(image, channel=channel, mode=mode, start_at=start_at)
        if stale:
            modem.stale()
        before = image.snapshot()
        modem.start()
        try:
            rc, out = self.run_tool(*args)
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        after = image.snapshot()
        allowed = image.allowed_offsets(channel)
        changed = [i for i in range(len(before)) if before[i] != after[i]]
        self.assertEqual([i for i in changed if i not in allowed], [], 'a write outside the channel')
        no_identifiers(self, out)
        return rc, out, modem

    def expected_requests(self, items=ALL_ITEMS):
        seq, clients = [], {}
        svc_of = {'version': (0, [0x21]), 'opmode': (2, [0x2D]), 'caps': (2, [0x20]), 'serving': (3, [0x24]),
                  'signal': (3, [0x20]), 'syssel': (3, [0x34]), 'sysinfo': (3, [0x4D]), 'siginfo': (3, [0x4F]),
                  'card': (11, [0x2F]), 'pkt': (1, [0x22]), 'bearer': (1, [0x44]),
                  'runtime': (1, [0x2D]), 'profiles': (1, [0x2A, 0x2B, 0x2B, 0x49]), 'dataformat': (0x1A, [0x21])}
        nxt = 5
        for it in items:
            svc, msgs = svc_of[it]
            if svc and svc not in clients:
                seq.append((0, 0, 0x22))
                clients[svc] = nxt
                nxt += 1
            seq += [(svc, clients.get(svc, 0), msg) for msg in msgs]
        seq += [(0, 0, 0x23)] * len(clients)
        return seq

    def test_all_items(self):
        rc, out, modem = self.with_modem('query')
        self.assertEqual(rc, 0, out)
        self.assertEqual(modem.requests, self.expected_requests())
        self.assertGreaterEqual(modem.notifies, 1)
        for line in ('QMIQ version service=nas id=3 major=1 minor=25',
                     'QMIQ version service=other id=224 major=2 minor=9',
                     'QMIQ opmode mode=online hardware_restricted=no',
                     'QMIQ caps max_tx_kbps=50000 max_rx_kbps=100000 data=cs_and_ps sim=supported radios=gsm,umts,lte',
                     'QMIQ serving registration=registered cs=attached ps=attached network=3gpp radios=lte roaming=off data_caps=11 mcc=1 mnc=1',
                     'QMIQ signal dbm=-85 radio=lte lte_rsrq_db=-10 lte_snr_tenth_db=120 lte_rsrp_dbm=-95',
                     'QMIQ syssel mode=gsm,umts,lte,0x001c selection=automatic domain_pref=cs_ps',
                     'QMIQ syssel small 0x0011=1c.00 0x0016=00 0x0018=02.00.00.00 0x001f=01.00.00.00',
                     'QMIQ sysinfo rat=wcdma status=service true_status=service domain=cs_ps capability=cs_ps '
                     'roaming=off forbidden=no reject=none net=00101',
                     'QMIQ sysinfo rat=lte status=none true_status=none domain=ps capability=ps roaming=off '
                     'forbidden=no reject_domain=ps reject_cause=15 net=00101',
                     'QMIQ sysinfo small 0x0013=02.02.00 0x0014=00.00.00 0x0027=00.00.00.00',
                     'QMIQ siginfo wcdma_rssi=-70 wcdma_ecio_half_db=-10 lte_rssi=-60 lte_rsrq=-9 lte_rsrp=-95 '
                     'lte_snr_tenth_db=120',
                     'QMIQ card slots=1',
                     'QMIQ card slot=1 state=present upin=not_initialized upin_retries=3 upuk_retries=10 error=0 apps=1',
                     'QMIQ card slot=1 app=1 type=usim state=ready perso_state=0 perso_feature=0 universal_pin=no pin1=enabled_verified pin1_retries=3 puk1_retries=10 pin2=enabled_not_verified',
                     'QMIQ pkt status=connected',
                     'QMIQ bearer network=3gpp rat_mask=0x0040 so_mask=0x0000',
                     'QMIQ runtime profile=2 name=internet pdp=ipv4 apn=internet.example username=set ip_family=4 '
                     'ipv4=set ipv4_prefix=30 ipv4_gateway=set dns4_1=set dns4_2=set mtu=1500',
                     'QMIQ profiles count=2', 'QMIQ profile type=0 index=1 name=default',
                     'QMIQ profile type=0 index=2 name=#',
                     'QMIQ profile_settings name=default pdp=ipv4v6 apn=internet.example auth=none username=set password=set',
                     'QMIQ profile_settings name=default pdp=ipv4v6 apn=# auth=none username=set password=set',
                     'QMIQ default_profile index=1', 'QMIQ dataformat qos_header=no link=raw_ip',
                     'QMIQ release service=dms id=5 result=ok', 'QMIQ release service=uim id=7 result=ok',
                     'QMIQ release service=wds id=8 result=ok', 'QMIQ release service=wda id=9 result=ok',
                     'QMIQ RESULT rc=0 ok'):
            self.assertIn(line + '\n', out)
        self.assertIn('QMIQ skip svc=3 client=1 type=4 msg=0x0051', out)

    def test_items_in_order_and_other_channel(self):
        rc, out, modem = self.with_modem('query', '-c', 'DATA12_CNTL', 'card', 'signal', channel='DATA12_CNTL')
        self.assertEqual(rc, 0, out)
        self.assertEqual(modem.requests, self.expected_requests(['card', 'signal']))

    def test_stale_packets_and_wrap(self):
        rc, out, modem = self.with_modem('query', 'serving', stale=True, start_at=fake_modem.FIFO - 30)
        self.assertEqual(rc, 0, out)
        self.assertIn('QMIQ stale packets=3 skipped_bytes=5013\n', out)
        self.assertIn('mcc=1 mnc=1', out)

    def test_qmi_failure(self):
        rc, out, modem = self.with_modem('query', mode='nas-fail')
        self.assertEqual(rc, 10, out)
        self.assertIn('QMIQ serving result=failure error=16\n', out)
        self.assertIn('QMIQ signal dbm=-85', out)
        self.assertIn('QMIQ release service=nas', out)

    def test_silent_modem(self):
        rc, out, modem = self.with_modem('query', '-t', '200', 'version', 'opmode', mode='silent')
        self.assertEqual(rc, 7, out)
        self.assertEqual(modem.requests, [(0, 0, 0x21), (0, 0, 0x22)])
        self.assertIn('QMIQ version outcome=no_answer', out)

    def test_channel_not_open_writes_nothing(self):
        image = self.image(closed=True)
        with open(self.ipc, 'rb') as f:
            before, ipc_before = image.snapshot(), f.read()
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 5, out)
        self.assertIn('apps=opened modem=closed', out)
        self.assertEqual(image.snapshot(), before)
        with open(self.ipc, 'rb') as f:
            self.assertEqual(f.read(), ipc_before)

    def test_desync_writes_no_request(self):
        image = self.image()
        modem = fake_modem.Modem(image)
        modem.put_raw(b'\x30' * 64)
        modem.stop()
        before = image.snapshot()
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 6, out)
        self.assertIn('desync_before_first_question', out)
        self.assertEqual(image.snapshot(), before)

    def test_channels_is_read_only(self):
        image = self.image()
        modem = fake_modem.Modem(image)
        modem.stale()
        modem.stop()
        before = image.snapshot()
        os.chmod(self.smem, stat.S_IRUSR)
        os.remove(self.ipc)
        rc, out = self.run_tool('channels')
        self.assertEqual(rc, 0, out)
        self.assertEqual(image.snapshot(), before)
        self.assertIn('QMIQ channel name=DATA5_CNTL cid=7 xfer=packet fifo=8192 apps=opened modem=opened '
                      'to_modem_waiting=0 from_modem_waiting=5142', out)
        self.assertIn('QMIQ channel name=DS cid=0 xfer=stream', out)
        self.assertEqual(out.count('QMIQ channel '), 14)
        no_identifiers(self, out)
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 3, out)

    def run_data(self, mode, *args):
        image = self.image()
        env = os.path.join(self.dir, 'data.env')
        modem = fake_modem.Modem(image, mode=mode)
        seen = []

        def watch():
            for _ in range(400):
                if os.path.exists(env):
                    with open(env) as f:
                        text = f.read()
                    if 'STATE=up' in text and not seen:
                        seen.append(text)
                        with open(env + '.stop', 'w') as f:
                            f.write('')
                        return
                time.sleep(0.01)
        modem.start()
        watcher = threading.Thread(target=watch)
        watcher.start()
        try:
            rc, out = self.run_tool('data', '-o', env, '-P', '1', '-H', '8', *args)
        finally:
            watcher.join()
            modem.stop()
        self.assertIsNone(modem.error)
        no_identifiers(self, out)
        with open(env) as f:
            final = f.read()
        return rc, out, modem, (seen[0] if seen else ''), final

    def test_data_binds_to_existing_call(self):
        rc, out, modem, up, final = self.run_data('normal', '-a', 'internet.example', '-i', 'rmnet0')
        self.assertEqual(rc, 0, out)
        self.assertIn('QMIQ data profile=1 apn=internet.example match=yes', out)
        self.assertIn('QMIQ data pkt=connected was=unknown', out)
        self.assertIn('QMIQ dataformat qos_header=no link=raw_ip', out)
        self.assertIn('QMIQ data stop=file', out)
        self.assertNotIn('stop_call', out)                       # BB10's call is left alone
        sent = [m for svc, _, m in modem.requests if svc == 1]
        self.assertNotIn(0x20, sent)
        self.assertNotIn(0x21, sent)
        for line in ('STATE=up', 'PORT=DATA5_CNTL', 'IFACE=rmnet0', 'MODE=bound', 'PROFILE=2', 'APN=internet.example',
                     'FAMILY=4', 'MTU=1500', 'IPV4=10.123.45.17', 'PREFIX4=30', 'GATEWAY4=10.123.45.18',
                     'DNS4=210.220.163.82,210.220.163.83'):
            self.assertIn(line + '\n', up)
        self.assertIn('STATE=down\n', final)
        self.assertIn('QMIQ release service=wds', out)

    def test_data_starts_and_stops_its_call(self):
        rc, out, modem, up, final = self.run_data('nocall', '-p', '1', '-f', '4')
        self.assertEqual(rc, 0, out)
        sent = [m for svc, _, m in modem.requests if svc == 1]
        self.assertEqual(sent[:3], [0x4D, 0x22, 0x20])
        self.assertIn(0x21, sent)
        self.assertIn('QMIQ data start=ok', out)
        self.assertIn('QMIQ data stop_call result=ok', out)
        self.assertIn('MODE=started\n', up)
        self.assertFalse(modem.call_up)

    def test_data_sync_then_start(self):
        rc, out, modem, up, final = self.run_data('normal', '-p', '1', '-s')
        self.assertEqual(rc, 0, out)
        self.assertEqual(modem.requests[0], (0, 0, 0x27))
        self.assertIn('QMIQ data sync result=ok', out)
        self.assertIn('MODE=started\n', up)

    def test_data_ims_profile(self):
        # -I: profiles read, a non-persistent profile made and set up, the call started on it, the
        # P-CSCF lists in the settings file only, the call stopped and the profile deleted.
        rc, out, modem, up, final = self.run_data('nocall', '-I', '-a', 'ims', '-f', '4', '-i', 'rmnet1')
        self.assertEqual(rc, 0, out)
        sent = [m for svc, _, m in modem.requests if svc == 1]
        self.assertEqual(sent[:7], [0x22, 0x2A, 0x2B, 0x2B, 0x27, 0x28, 0x4D])
        self.assertEqual(sent[-2:], [0x21, 0x29])
        self.assertEqual(modem.profile_bodies[0], (0x27, bytes([0x01, 1, 0, 0, 0x8F, 1, 0, 0])))
        self.assertEqual(modem.profile_bodies[1], (0x28, bytes([0x01, 2, 0, 0, 3, 0x11, 1, 0, 0, 0x14, 3, 0]) + b'ims' +
                                                   bytes([0x1F, 1, 0, 1, 0x22, 1, 0, 1])))
        self.assertEqual(modem.profile_bodies[2], (0x29, bytes([0x01, 2, 0, 0, 3])))
        self.assertEqual(modem.foreign, [])                     # the stored profiles were never named
        self.assertEqual(modem.made, {})                         # deleted at the end
        self.assertEqual(modem.call_profile, 3)
        self.assertFalse(modem.call_up)
        for line in ('STATE=up', 'MODE=started', 'PROFILE=3', 'APN=ims', 'PCSCF4=10.200.0.5,10.200.0.6',
                     'PCSCF6=2001:db8:0:0:0:0:0:5', 'PCSCF_FQDN=pcscf1.ims.example'):
            self.assertIn(line + '\n', up)
        self.assertNotIn('bad', up)                              # a name with other characters is left out
        self.assertNotIn('PCSCF', final)                         # down: no addresses
        self.lines_in(out, 'QMIQ data ims_profile=created index=3 persistent=no',
                      'QMIQ data ims_profile=set index=3 pdp=ipv4 pcscf_by_pco=yes imcn=yes',
                      'QMIQ data use_profile=3', 'QMIQ data start=ok',
                      'QMIQ data ims_profile=deleted index=3 result=ok')
        self.assertRegex(out, r'QMIQ runtime profile=3 .*pcscf_by_pco=yes pcscf4=2 pcscf6=1 pcscf_names=2 imcn=yes')
        for addr in ('10.200', '2001', 'db8', 'pcscf1', 'ims.example'):
            self.assertNotIn(addr, out)                          # addresses go to the file only

    def test_data_ims_pdp_types(self):
        for args, pdp, word in ((['-f', '6'], 2, 'ipv6'), ([], 3, 'ipv4v6')):
            for leftover in ('data.env', 'data.env.stop'):
                if os.path.exists(os.path.join(self.dir, leftover)):
                    os.remove(os.path.join(self.dir, leftover))
            rc, out, modem, up, final = self.run_data('nocall', '-I', '-a', 'ims', *args)
            self.assertEqual(rc, 0, out)
            self.assertEqual(modem.profile_bodies[1][1][5:9], bytes([0x11, 1, 0, pdp]))
            self.assertIn('QMIQ data ims_profile=set index=3 pdp=%s ' % word, out)
            self.assertEqual(modem.made, {})

    def ims_refused(self, mode, apn):
        image = self.image()
        env = os.path.join(self.dir, 'refused.env')
        modem = fake_modem.Modem(image, mode=mode)
        modem.start()
        try:
            rc, out = self.run_tool('data', '-o', env, '-P', '1', '-H', '3', '-I', '-a', apn)
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        no_identifiers(self, out)
        self.assertEqual(modem.profile_bodies, [])                # no profile made or changed
        self.assertFalse([m for s, _, m in modem.requests if s == 1 and m in (0x20, 0x21, 0x4D)])
        self.assertFalse(os.path.exists(env))                    # no settings file either
        return rc, out

    def test_data_ims_refuses_a_stored_apn(self):
        for apn in ('internet.example', 'INTERNET.Example'):
            rc, out = self.ims_refused('nocall', apn)
            self.assertEqual(rc, 8, out)
            self.assertIn('QMIQ data ims_profile=refused stored_profile=1\n', out)
            self.assertIn('QMIQ RESULT rc=8 apn_in_stored_profile', out)

    def test_data_ims_refuses_when_a_call_is_up(self):
        rc, out = self.ims_refused('normal', 'ims')
        self.assertEqual(rc, 8, out)
        self.assertIn('QMIQ data ims_profile=refused reason=call_up_on_port', out)
        self.assertIn('QMIQ RESULT rc=8 call_already_up', out)

    def test_data_ims_modify_failure_deletes_the_profile(self):
        image = self.image()
        env = os.path.join(self.dir, 'fail.env')
        modem = fake_modem.Modem(image, mode='ims-modify-fail')
        modem.start()
        try:
            rc, out = self.run_tool('data', '-o', env, '-P', '1', '-H', '3', '-I', '-a', 'ims')
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        self.assertEqual(rc, 10, out)
        self.assertEqual([m for m, _ in modem.profile_bodies], [0x27, 0x28, 0x29])
        self.assertEqual(modem.made, {})
        self.assertNotIn(0x20, [m for s, _, m in modem.requests if s == 1])
        self.lines_in(out, 'QMIQ data ims_profile=modify_failed index=3 pdp=ipv4v6 pcscf_by_pco=yes imcn=yes',
                      'QMIQ data ims_profile=deleted result=ok', 'QMIQ RESULT rc=10 ims_profile_failed')

    def test_data_ims_usage(self):
        for args in (['data', '-I', '-p', '1'], ['data', '-I'], ['data', '-p', '1', '-I'], ['query', '-I']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))

    def lines_in(self, out, *lines):
        for line in lines:
            self.assertIn(line + '\n', out)

    def test_device_transport(self):
        image = self.image()
        sock = os.path.join(self.dir, 'dev.sock')
        if len(sock) > 100:                      # Unix socket paths are short
            sock = os.path.join('/tmp', 'qmiq-%d.sock' % os.getpid())
        modem = fake_modem.DeviceModem(image, sock)
        before = image.snapshot()
        modem.start()
        try:
            rc, out = self.run_tool('query', '-d', 'unix:' + sock, 'version', 'pkt', 'runtime', 'dataformat')
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        self.assertEqual(rc, 0, out)
        self.assertIn('QMIQ port device=unix:' + sock, out)
        self.assertIn('QMIQ pkt status=connected', out)
        self.assertIn('QMIQ dataformat qos_header=no link=raw_ip', out)
        self.assertEqual(image.snapshot(), before)           # shared memory not touched
        self.assertEqual(modem.requests[-1], (0, 0, 0x23))  # clients given back
        no_identifiers(self, out)
        for p in (sock, sock + '.client'):
            if os.path.exists(p):
                os.remove(p)

    def kernel_root(self, proc=True, device=False):
        # A folder standing for "/" of a kernel with the QMUX driver: /proc/q20_modem, and the device as the
        # simulated one (Unix socket paths are short, hence /tmp).
        root = tempfile.mkdtemp(prefix='qk-', dir='/tmp')
        self.addCleanup(shutil.rmtree, root, True)
        os.makedirs(os.path.join(root, 'proc'))
        os.makedirs(os.path.join(root, 'dev'))
        if proc:
            open(os.path.join(root, 'proc', 'q20_modem'), 'w').close()
        return root

    def test_kernel_owns_channel_refuses_shared_memory(self):
        image = self.image()
        before = image.snapshot()
        root = self.kernel_root()
        for args in (['query'], ['query', '-c', 'DATA5_CNTL', 'version'], ['channels'],
                     ['data', '-p', '1', '-o', os.path.join(self.dir, 'k.env')]):
            rc, out = self.run_tool('--kroot', root, *args)
            self.assertEqual(rc, 8, (args, out))
            self.assertIn('QMIQ RESULT rc=8 kernel_owns_channel', out)
        open(os.path.join(root, 'dev', 'smdcntl3'), 'w').close()        # any node is enough
        os.remove(os.path.join(root, 'proc', 'q20_modem'))
        rc, out = self.run_tool('--kroot', root, 'query', '-c', 'DATA8_CNTL', 'version')
        self.assertEqual(rc, 8, out)
        self.assertEqual(image.snapshot(), before)                       # shared memory never touched

    def test_kernel_owns_channel_defaults_to_device(self):
        image = self.image()
        before = image.snapshot()
        root = self.kernel_root()
        modem = fake_modem.DeviceModem(image, os.path.join(root, 'dev', 'smdcntl0'))
        modem.start()
        try:
            rc, out = self.run_tool('--kroot', root, 'query', 'version', 'pkt')
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        self.assertEqual(rc, 0, out)
        self.assertIn('QMIQ port transport=device reason=kernel_owns_channel', out)
        self.assertIn('QMIQ port device=unix:%s/dev/smdcntl0' % root, out)
        self.assertIn('QMIQ pkt status=connected', out)
        self.assertEqual(image.snapshot(), before)

    def test_data_no_effect_backs_off(self):
        # The modem answers "no effect" while the port's status stays disconnected: one start, then the
        # back-off (5 s), never a start per loop.
        image = self.image()
        env = os.path.join(self.dir, 'noeffect.env')
        modem = fake_modem.Modem(image, mode='noeffect')
        modem.start()
        try:
            rc, out = self.run_tool('data', '-o', env, '-P', '1', '-H', '3', '-p', '1')
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        self.assertEqual(rc, 0, out)
        starts = [m for svc, _, m in modem.requests if svc == 1 and m == 0x20]
        self.assertEqual(len(starts), 1, out)
        self.assertLessEqual(len([m for svc, _, m in modem.requests if svc == 1 and m == 0x22]), 6)
        self.assertIn('QMIQ data start=no_effect', out)

    def test_env_file_new_and_private(self):
        # A link planted where the temporary copy goes is removed, not followed; the file is 0640.
        victim = os.path.join(self.dir, 'victim')
        with open(victim, 'w') as f:
            f.write('keep\n')
        env = os.path.join(self.dir, 'data.env')
        os.symlink(victim, env + '.tmp')
        rc, out, modem, up, final = self.run_data('normal', '-p', '1')
        self.assertEqual(rc, 0, out)
        with open(victim) as f:
            self.assertEqual(f.read(), 'keep\n')
        self.assertFalse(os.path.islink(env))
        self.assertEqual(stat.S_IMODE(os.stat(env).st_mode) & 0o137, 0)       # no group write, nothing for others
        self.assertIn('STATE=down\n', final)

    def test_mode_power_cycle_only(self):
        for word, pref in (('lte', 0x10), ('auto', 0x1C)):
            rc, out, modem = self.with_modem('mode', word)
            self.assertEqual(rc, 0, out)
            # exactly the mode preference and change duration 0x00 (until the next power cycle)
            self.assertEqual(modem.mode_requests, [bytes([0x11, 2, 0, pref, 0, 0x17, 1, 0, 0])])
            self.assertIn('QMIQ mode set=ok pref=0x%04x duration=power_cycle\n' % pref, out)
            self.assertIn('QMIQ syssel mode=gsm,umts,lte,0x001c', out)
            self.assertEqual([m for s, c, m in modem.requests if s == 3], [0x33, 0x34])
        for args in (['mode'], ['mode', 'gsm'], ['mode', 'lte', 'extra'], ['mode', '-c', 'DIAG', 'lte'],
                     ['query', 'mode']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))

    def test_radio_low_power_and_online_only(self):
        for word, mode, name in (('lpm', 1, 'low_power'), ('online', 0, 'online')):
            rc, out, modem = self.with_modem('radio', word)
            self.assertEqual(rc, 0, out)
            self.assertEqual(modem.mode_requests, [bytes([0x01, 1, 0, mode])])
            self.assertIn('QMIQ radio set=ok mode=%s\n' % name, out)
            self.assertEqual([m for s, c, m in modem.requests if s == 2], [0x2E, 0x2D])
        for args in (['radio'], ['radio', 'offline'], ['radio', 'reset'], ['radio', 'lpm', 'x'], ['query', 'radio']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))

    def test_watch_prints_changes_only(self):
        rc, out, modem = self.with_modem('watch', '-n', '3', '-i', '100')
        self.assertEqual(rc, 0, out)
        self.assertEqual([m for s, c, m in modem.requests if s == 3], [0x4D] * 3)
        lines = [l for l in out.splitlines() if l.startswith('QMIQ sysinfo rat=')]
        self.assertEqual(len(lines), 2, out)
        self.assertTrue(lines[1].endswith('reject_domain=ps reject_cause=15 net=00101'), lines)
        for args in (['watch', '-n', '0'], ['watch', '-n', '601'], ['watch', '-i', '50'], ['watch', 'x']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))

    def test_query_cannot_send_data_messages(self):
        for item in ('start', 'stop', 'sync'):
            rc, out = self.run_tool('query', item)
            self.assertEqual(rc, 2)

    def test_refusal(self):
        image = self.image()
        before = image.snapshot()
        rc, out = self.run_tool('test-refuse')
        self.assertEqual(rc, 8, out)
        self.assertIn('QMIQ refused svc=2 msg=0x0025', out)
        self.assertEqual(image.snapshot(), before)

    def test_usage(self):
        image = self.image()
        before = image.snapshot()
        for args in (['query', 'imei'], ['query', '-c', 'DIAG'], ['query', '-c', 'IPCRTR'], ['query', '-t', '50'],
                     ['query', '-t', '20000'], ['query', '-c'], ['send'], [], ['channels', 'extra']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))
        self.assertEqual(image.snapshot(), before)

    def test_source_rules(self):
        with open(os.path.join(TOP, 'qmi-query.c')) as f:
            src = f.read()
        body = re.sub(r'//[^\n]*', '', src)
        self.assertEqual(len(re.findall(r'\bsmd_write_packet\(', body)), 2)      # definition, qmi_send
        self.assertEqual(len(re.findall(r'\bqmi_send\(', body)), 3)              # definition, ask, test-refuse
        self.assertEqual(len(re.findall(r'\bwr32\(', body)), 3)                  # definition, two writers
        self.assertEqual(len(re.findall(r'IPC_MODEM_SMD', body)), 2)             # define, notify_modem
        allow = re.search(r'ALLOW\[\] = \{(.*?)\};', body, re.S).group(1)
        self.assertEqual(len(re.findall(r'\{ SVC_', allow)), 18)
        # Only questions: no start or stop network, no profile create, modify or delete, no
        # set data format, no NV or settings write.
        self.assertEqual(re.findall(r'#define (?:CTL|DMS|NAS|UIM|WDS|WDA)_\w+ (0x\w+)', body),
                         ['0x0021', '0x0022', '0x0023', '0x0020', '0x002D', '0x0020', '0x0024', '0x0034',
                          '0x004D', '0x004F', '0x002F',
                          '0x0022', '0x002A', '0x002B', '0x002D', '0x0044', '0x0049', '0x0021'])
        # The profile messages: in their own list, used only while ims_mode is set (data -I), and a
        # profile is only ever created with persistent = 0.
        ims = re.search(r'ALLOW_IMS\[\] = \{(.*?)\};', body, re.S).group(1)
        self.assertEqual(re.findall(r'\{ SVC_WDS, IMS_WDS_(\w+) \}', ims), ['CREATE_PROFILE', 'MODIFY_PROFILE', 'DELETE_PROFILE'])
        self.assertEqual(re.findall(r'#define IMS_WDS_\w+ (0x\w+)', body), ['0x0027', '0x0028', '0x0029'])
        self.assertEqual(len(re.findall(r'\bims_mode\b', body)), 3)              # definition, allowed(), cmd_data
        self.assertEqual(len(re.findall(r'IMS_WDS_CREATE_PROFILE', body)), 3)    # define, list, the one create
        self.assertIn('0x8F, 0x01, 0x00, 0x00 }; // persistent: no', src)


PPS_OBJECTS = {
    'services/cellular/radioctrl/status_public': [
        '@status_public', 'power_status::radio_on_sim_on', 'network_technology::lte',
        'network_service::full', 'num_bars:n:4', 'rssi:n:-85', 'roaming:b:false',
        'serving_network:json:{"mcc":"001","mnc":"01","lte_cell_id":"CELL"}',
        'network_name::Example Operator'],
    'services/cellular/radioctrl/status_private': [
        '@status_private', 'imei::IMEI', 'esn::ESN', 'msisdn::PHONE', 'data_sid:n:12',
        'device_id::A1PHONE'],
    'services/cellular/uicc/card0/status_public': [
        '@status_public', 'uicc_state::ready', 'card_type::usim', 'pin1_state::enabled_verified',
        'pin1_retries:n:3', 'iccid::ICCID', 'imsi_hplmn::00101', 'gid1::0F'],
    'services/cellular/uicc/card0/status_private': [
        '@status_private', 'imsi::IMSI', 'details:json:{"spn":"Example","msin":"PHONE","x":[1,2]}'],
    'services/cds/cnice/status': [
        '@status', 'data_services_status::enabled', 'data_roaming_status::disabled',
        'connections:json:{"msm0":{"state":"connected","ip_address":"10.1.2.3","apn":"internet"}}'],
    'services/cellular/sms/status': ['@status', 'sms_service::ready', 'smsc::+PHONE'],
    'system/modem/controlStatus': ['@controlStatus', 'state::online', 'resets:n:0'],
    'services/cellular/radioctrl/control': ['@control', 'secret::do-not-read'],
}


STUBS = {
    # The phone's commands the script uses, as far as the test needs them. Each logs its arguments.
    'sha256sum': 'exec python3 -c "import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],\'rb\').read()).hexdigest(), sys.argv[1])" "$1"',
    'stat': '[ -n "$STUB_GID" ] && echo "$STUB_GID" || exit 1',
    'chown': 'echo "chown $*" >> "$STUB_LOG"',
    'am': 'echo "am $*" >> "$STUB_LOG"',
    'setprop': 'echo "setprop $*" >> "$STUB_LOG"; [ -n "$STUB_FREE" ] && rmdir "$STUB_FREE" && : > "$STUB_FREE"; exit 0',
    # (the link-layer address is put together at run time: no address-shaped text in the source)
    'ip': ('case "$*" in *link*) echo "5: rmnet0: <POINTOPOINT,UP> mtu 1500 qdisc pfifo_fast state UNKNOWN '
           'link/ether %s brd %s";; *addr*) echo "5: rmnet0    inet 10.123.45.17/30 '
           'brd 10.123.45.19 scope global rmnet0";; esac') % (':'.join(['12', '34', '56', '78', '9a', 'bc']),
                                                                ':'.join(['ff'] * 6)),
}
FAKE_QMI_QUERY = """#!/bin/sh
echo "qmi-query $*" >> "$STUB_LOG"
while [ $# -gt 0 ]; do [ "$1" = -o ] && env=$2; shift; done
printf 'STATE=up\\nIPV4=10.123.45.17\\nPREFIX4=30\\n' > "$env"
echo 'QMIQ RESULT rc=0 ok'
"""


class DataScriptTest(unittest.TestCase):
    """modem-data.sh on the computer with the phone's commands stubbed."""

    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix='mds-', dir='/tmp')
        self.addCleanup(shutil.rmtree, self.dir, True)
        stubs = os.path.join(self.dir, 'stubs')
        os.makedirs(stubs)
        for name, body in STUBS.items():
            path = os.path.join(stubs, name)
            with open(path, 'w') as f:
                f.write('#!/bin/sh\n' + body + '\n')
            os.chmod(path, 0o755)
        self.src = os.path.join(self.dir, 'qmi-query')
        with open(self.src, 'w') as f:
            f.write(FAKE_QMI_QUERY)
        os.chmod(self.src, 0o755)
        with open(self.src, 'rb') as f:
            self.sha = hashlib.sha256(f.read()).hexdigest()
        self.log = os.path.join(self.dir, 'stub.log')
        self.dev = os.path.join(self.dir, 'smdcntl0')
        self.envdir = os.path.join(self.dir, 'modem')
        self.bin = os.path.join(self.dir, 'modem-bin')
        self.env = dict(os.environ, PATH=stubs + os.pathsep + os.environ['PATH'], STUB_LOG=self.log,
                        QMI_BIN_DIR=self.bin, QMI_DATA_ENV=os.path.join(self.envdir, 'qmi-data.env'),
                        QMI_DEVICE=self.dev, STUB_GID='10123')

    def sh(self, *args, **extra):
        env = dict(self.env, **extra)
        p = subprocess.run(['sh', os.path.join(TOP, 'modem-data.sh')] + list(args), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, env=env, timeout=60)
        return p.returncode, p.stdout.decode()

    def logged(self):
        if not os.path.exists(self.log):
            return ''
        with open(self.log) as f:
            return f.read()

    def wait_env(self):
        for _ in range(100):
            if os.path.exists(self.env['QMI_DATA_ENV']):
                return
            time.sleep(0.05)

    def test_install_checks_the_copy(self):
        rc, out = self.sh('install', '0' * 64, self.src)
        self.assertEqual(rc, 1, out)
        self.assertIn('sha256 differs', out)
        self.assertFalse(os.path.exists(os.path.join(self.bin, 'qmi-query')))
        rc, out = self.sh('install', 'not-a-hash', self.src)
        self.assertEqual(rc, 1, out)
        rc, out = self.sh('install', self.sha, self.src)
        self.assertEqual(rc, 0, out)
        self.assertEqual(stat.S_IMODE(os.stat(self.bin).st_mode), 0o700)
        self.assertEqual(stat.S_IMODE(os.stat(os.path.join(self.bin, 'qmi-query')).st_mode), 0o700)

    def test_start_needs_the_installed_program(self):
        rc, out = self.sh('start')
        self.assertEqual(rc, 1, out)
        self.assertIn('not installed', out)
        self.sh('install', self.sha, self.src)
        with open(os.path.join(self.bin, 'qmi-query'), 'a') as f:
            f.write('# changed\n')
        rc, out = self.sh('start')
        self.assertEqual(rc, 1, out)
        self.assertIn('differs from the installed one', out)
        self.assertNotIn('qmi-query', self.logged())

    def test_start_uses_the_device_and_refuses_when_busy(self):
        self.sh('install', self.sha, self.src)
        os.makedirs(self.dev)                    # cannot be opened: stands for a device rild holds
        rc, out = self.sh('start')               # no APN or profile: there is no default
        self.assertEqual(rc, 1, out)
        self.assertIn('usage: start', out)
        rc, out = self.sh('start', '-a', 'internet.example', '-i', 'rmnet0')
        self.assertEqual(rc, 1, out)
        self.assertIn('is busy', out)
        self.assertNotIn('qmi-query', self.logged())
        self.assertNotIn('setprop', self.logged())
        rc, out = self.sh('start', '--stop-rild', '-a', 'internet.example', '-i', 'rmnet0',
                          STUB_FREE=self.dev)    # stopping rild frees it
        self.assertEqual(rc, 0, out)
        self.wait_env()
        log = self.logged()
        self.assertIn('setprop ctl.stop vendor.ril-daemon', log)
        self.assertIn('qmi-query data -o %s -d %s -a internet.example -i rmnet0' % (self.env['QMI_DATA_ENV'], self.dev), log)
        mode = stat.S_IMODE(os.stat(self.envdir).st_mode)
        self.assertEqual(mode & 0o777, 0o750)
        if sys.platform.startswith('linux'):     # BSD drops set-group-ID for a group one is not in
            self.assertTrue(mode & stat.S_ISGID)
        self.assertIn('chown 0:10123 %s' % self.envdir, log)

    def test_start_without_device_and_status_without_addresses(self):
        self.sh('install', self.sha, self.src)
        rc, out = self.sh('start', '-p', '1')
        self.assertEqual(rc, 0, out)
        self.wait_env()
        self.assertIn('qmi-query data -o %s -p 1' % self.env['QMI_DATA_ENV'], self.logged())
        rc, out = self.sh('status')
        self.assertEqual(rc, 0, out)
        self.assertIn('MODEMDATA ipv4=set prefix4=30', out)
        self.assertIn('MODEMDATA addr ipv4 set /30', out)
        self.assertIn('MODEMDATA link 5: rmnet0: <POINTOPOINT,UP> mtu 1500', out)
        for part in ('10.123', '10.x', 'brd', '12:34:56', 'ff:ff'):
            self.assertNotIn(part, out)


class PpsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = os.path.join(WORK, 'pps')
        shutil.rmtree(cls.root, ignore_errors=True)
        subs = {'IMEI': fake_modem.IMEI_LIKE, 'ESN': fake_modem.PHONE_LIKE[:8], 'PHONE': fake_modem.PHONE_LIKE,
                'ICCID': fake_modem.ICCID_LIKE, 'IMSI': fake_modem.IMEI_LIKE, 'CELL': fake_modem.ICCID_LIKE[:9]}
        for path, lines in PPS_OBJECTS.items():
            full = os.path.join(cls.root, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            text = '\n'.join(lines) + '\n'
            for k, v in subs.items():
                text = text.replace(k, v)
            with open(full, 'w') as f:
                f.write(text)
        unreadable = os.path.join(cls.root, 'services/cellular/engineering/status_common')
        os.makedirs(os.path.dirname(unreadable), exist_ok=True)
        with open(unreadable, 'w') as f:
            f.write('@status_common\nmode::x\n')
        os.chmod(unreadable, 0)
        cls.shells = [s for s in ('sh', 'ksh', 'dash') if shutil.which(s)]

    def tree(self):
        out = []
        for d, _, files in sorted(os.walk(self.root)):
            for f in sorted(files):
                p = os.path.join(d, f)
                st = os.stat(p)
                out.append((p, st.st_mtime_ns, st.st_mode))
        return out

    def run_script(self, shell, *args):
        env = dict(os.environ, BB2DROID_PPS_ROOT=self.root)
        with open(os.path.join(TOP, 'bb10-sim-status.sh'), 'rb') as script:
            p = subprocess.run([shell, '-s'] + list(args), stdin=script, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, env=env, timeout=60)
        out = p.stdout.decode('utf-8', 'replace')
        self.assertEqual(p.stderr, b'', (shell, args))
        for line in out.splitlines():
            self.assertTrue(line.startswith('SIMSTAT '), line)
        no_identifiers(self, out)
        return p.returncode, out

    def test_read(self):
        before = self.tree()
        for shell in self.shells:
            rc, out = self.run_script(shell)
            self.assertEqual(rc, 0, out)
            for line in ('services/cellular/radioctrl/status_public power_status=radio_on_sim_on',
                         'services/cellular/radioctrl/status_public rssi=-85',
                         'services/cellular/radioctrl/status_public serving_network.mcc=001',
                         'services/cellular/radioctrl/status_public serving_network.lte_cell_id=#',
                         'services/cellular/radioctrl/status_public network_name=Example Operator',
                         'services/cellular/radioctrl/status_private imei=#',
                         'services/cellular/radioctrl/status_private msisdn=#',
                         'services/cellular/radioctrl/status_private data_sid=#',
                         'services/cellular/radioctrl/status_private device_id=#',
                         'services/cellular/uicc/card0/status_public uicc_state=ready',
                         'services/cellular/uicc/card0/status_public pin1_retries=3',
                         'services/cellular/uicc/card0/status_public iccid=#',
                         'services/cellular/uicc/card0/status_public gid1=#',
                         'services/cellular/uicc/card0/status_private imsi=#',
                         'services/cellular/uicc/card0/status_private details.spn=Example',
                         'services/cellular/uicc/card0/status_private details.msin=#',
                         'services/cds/cnice/status data_services_status=enabled',
                         'services/cds/cnice/status connections.state=connected',
                         'services/cds/cnice/status connections.ip_address=#',
                         'services/cds/cnice/status connections.apn=internet',
                         'services/cellular/sms/status smsc=#',
                         'system/modem/controlStatus state=online',
                         'services/cellular/uicc/card0/status_ons absent',
                         'END rc=0'):
                self.assertIn('SIMSTAT ' + line + '\n', out, shell)
            if os.geteuid() != 0:
                self.assertIn('SIMSTAT services/cellular/engineering/status_common unreadable\n', out)
            self.assertNotIn('do-not-read', out)
        self.assertEqual(self.tree(), before)

    def test_stages(self):
        for shell in self.shells:
            rc, out = self.run_script(shell, 'check')
            self.assertEqual(rc, 0)
            self.assertIn('SIMSTAT check awk self-test ok', out)
            self.assertIn('SIMSTAT check services/cellular/uicc/card0/status_public readable', out)
            rc, out = self.run_script(shell, 'list')
            self.assertEqual(rc, 0)
            self.assertIn('SIMSTAT list services/cellular/radioctrl/status_public', out)
            rc, out = self.run_script(shell, 'watch', '2', '1')
            self.assertEqual(rc, 0)
            self.assertEqual(out.count('uicc_state=ready'), 2)
            rc, out = self.run_script(shell, 'object', 'services/cellular/radioctrl/status_private')
            self.assertEqual(rc, 0)
            self.assertIn('imei=#', out)
            for bad in (['object', 'services/cellular/radioctrl/control'], ['object', 'services/../etc/passwd'],
                        ['object', 'services/networking/x'], ['watch', '0', '1'], ['watch', 'x'], ['write']):
                rc, out = self.run_script(shell, *bad)
                self.assertEqual(rc, 2, (shell, bad, out))

    def test_script_rules(self):
        with open(os.path.join(TOP, 'bb10-sim-status.sh')) as f:
            text = f.read()
        code = '\n'.join(line for line in text.splitlines() if not line.lstrip().startswith('#'))
        for word in ('head', 'printf', 'rmdir', 'rm', 'mv', 'cp', 'tee', 'mkdir', 'touch', 'pps_set'):
            self.assertIsNone(re.search(r'(^|[\s;|&(])%s(\s|$)' % word, code), word)
        shell = re.sub(r"'[^']*'", "''", code)                  # awk programs and quoted text
        shell = re.sub(r'"[^"\n]*"', '""', shell)
        shell = re.sub(r'\s#\s.*', '', shell)                     # trailing comments
        shell = shell.replace('2>/dev/null', '').replace('> /dev/null', '')
        self.assertEqual(re.findall(r'>\s*([^\s&|;]+)', shell), [])


def main():
    global WORK, TOOL
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    WORK = os.path.abspath(sys.argv.pop(1))
    os.makedirs(WORK, exist_ok=True)
    TOOL = os.path.join(WORK, 'qmi-query-host')
    cc = os.environ.get('CC', 'cc')
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-DQMI_QUERY_HOST', '-o', TOOL,
                    os.path.join(TOP, 'qmi-query.c')], check=True)
    unittest.main(verbosity=2)


if __name__ == '__main__':
    main()
