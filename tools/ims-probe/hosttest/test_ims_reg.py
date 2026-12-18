#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of tools/ims-probe: ims-reg built for the computer (cc -DIMS_REG_HOST) against
fake_ims.py's card, DNS server and P-CSCF on loopback.

    python3 -I tools/ims-probe/hosttest/test_ims_reg.py WORKDIR

WORKDIR receives the host build and the scratch files; the card's socket goes to a short temporary
folder (TMPDIR). No phone, no Docker.
"""

import base64
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import fake_ims  # noqa: E402
import milenage  # noqa: E402
from fake_ims import fake_modem  # noqa: E402

WORK = None
TOOL = None
SET1, SET2 = milenage.TEST_SETS
INF = 0xFFFFFFFFFFFFFFFF
# Hangul Jamo, Compatibility Jamo and Syllables, as tools/ci/check-wording.py has them.
HANGUL = '[%s-%s%s-%s%s-%s]' % tuple(chr(c) for c in (0x1100, 0x11FF, 0x3131, 0x318E, 0xAC00, 0xD7A3))


def secrets():
    """Values that must never be printed: identities, addresses, card and challenge values."""
    out = [fake_ims.IMSI, fake_ims.MSIN, fake_ims.PHONE, fake_ims.IMPI, fake_ims.IMPU_ISIM, fake_ims.IMPU_TEMP,
           fake_ims.DOMAIN, 'mnc001', '3gppnetwork', fake_ims.LOOPBACK, '192.0.2', fake_ims.OPAQUE, 'example.net',
           'pcscf1', 'nowhere', 'other.example', 'node7', fake_ims.LOOPBACK6_LONG, '::1',
           fake_ims.ISIM_AID.hex(), fake_ims.USIM_AID.hex(),
           fake_ims.pani_value(), 'utran', 'e-utran', fake_ims.MCC + fake_ims.MNC]
    for t in (SET1, SET2):
        for key in ('rand', 'f2', 'f3', 'f4'):
            out += [t[key].hex(), base64.b64encode(t[key]).decode()[:12]]
    return out


class RegTest(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(WORK, self.id().rsplit('.', 1)[-1])
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.sockdir = tempfile.mkdtemp(prefix='imsr-')
        self.uim = os.path.join(self.sockdir, 'uim')
        self.xlog = os.path.join(self.dir, 'xfrm.log')
        self.rlog = os.path.join(self.dir, 'rtnl.log')
        self.env = os.path.join(self.dir, 'ims.env')
        self.write_env()
        self.card = self.dns = self.pcscf = None

    def tearDown(self):
        shutil.rmtree(self.sockdir, ignore_errors=True)

    def write_env(self, state='up', iface='rmnet1', dns=True, pco=()):
        lines = ['STATE=' + state, 'PORT=/dev/smdcntl1', 'IFACE=' + iface, 'MODE=started', 'PROFILE=3',
                 'APN=ims.example', 'FAMILY=4', 'MTU=1400', 'IPV4=' + fake_ims.LOOPBACK, 'PREFIX4=30', 'GATEWAY4=']
        if dns:
            lines.append('DNS4=%s,%s' % (fake_ims.LOOPBACK, fake_ims.LOOPBACK))
        lines += list(pco)          # the P-CSCF lines qmi-query data -I writes
        with open(self.env, 'w') as f:
            f.write('\n'.join(lines + ['UPDATED=1']) + '\n')

    # --- the other side -----------------------------------------------------------------
    def start(self, card=None, dns='normal', pcscf=None, usim_identity=False):
        image = fake_modem.Image(os.path.join(self.dir, 'smem.bin'), os.path.join(self.dir, 'ipc.bin'))
        self.card = fake_ims.Card(image, self.uim, **(card or {}))
        kw = dict(pcscf or {})
        kw.setdefault('home', (card or {}).get('domain', fake_ims.DOMAIN))
        isim_ids = (card or {}).get('isim', True) and (card or {}).get('isim_files', True) and not usim_identity
        impu = fake_ims.IMPU_ISIM if isim_ids else fake_ims.IMPU_TEMP
        self.pcscf = fake_ims.Pcscf(self.card, self.xlog, fake_ims.IMPI, impu, **kw)
        self.dns = fake_ims.Dns(self.pcscf.port, dns)
        for t in (self.card, self.pcscf, self.dns):
            t.start()

    def stop(self):
        for t in (self.card, self.pcscf, self.dns):
            if t:
                t.stop()
        self.assertIsNone(self.card.error)
        self.assertIsNone(self.dns.error)
        self.assertIsNone(self.pcscf.error)

    def command(self, *args, host=True):
        cmd = [TOOL, '-d', 'unix:' + self.uim, '-e', self.env]
        if host:
            cmd += ['--dns-port', str(self.dns.port), '--xfrm-log', self.xlog, '--rtnl-log', self.rlog,
                    '-P', str(self.pcscf.port)]
        return cmd + list(args)

    def check_output(self, rc, out, err):
        self.assertEqual(err, b'')
        lines = out.splitlines()
        self.assertTrue(lines, 'no output')
        for line in lines:
            self.assertTrue(line.startswith('IMSR '), line)
        self.assertTrue(lines[-1].startswith('IMSR RESULT rc=%d ' % rc), out)
        self.assertIsNone(re.search(r'\d{7}', out), 'a run of seven digits')
        self.assertIsNone(re.search(r'\d+\.\d+\.\d+\.\d+', out), 'an address')
        self.assertNotIn('@', out)
        for value in secrets():
            self.assertNotIn(value, out)
            self.assertNotIn(value.lower(), out.lower())

    def run_tool(self, *args, timeout=90):
        p = subprocess.run(self.command(*args), stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        out = p.stdout.decode('ascii')
        self.check_output(p.returncode, out, p.stderr)
        return p.returncode, out

    def register(self, *args, card=None, dns='normal', pcscf=None, rc=0, usim_identity=False):
        self.start(card, dns, pcscf, usim_identity)
        try:
            got, out = self.run_tool(*args)
        finally:
            self.stop()
        self.assertEqual(got, rc, out)
        self.assertEqual(self.pcscf.errors, [], out)
        return out

    def lines_in(self, out, *lines):
        for line in lines:
            self.assertIn(line + '\n', out)

    def check_policy(self, kinds=('newentry', 'newrule', 'delrule', 'delentry')):
        """The rule "from <IMS address> lookup 9050 pref 9050" and the table's default entry through
        the IMS interface (index 7 in the host build), added with CREATE|EXCL and removed."""
        ds = fake_ims.rtnl_read(self.rlog)
        self.assertEqual([d['type'] for d in ds], list(kinds))
        table = struct.pack('<I', 9050)
        for d in ds:
            add = d['type'].startswith('new')
            self.assertEqual(d['flags'], 0x605 if add else 0x005)
            if d['type'].endswith('entry'):
                self.assertEqual(d['hdr'], bytes([2, 0, 0, 0, 0, 4, 253, 1, 0, 0, 0, 0]))
                self.assertEqual(d['attrs'], {15: table, 4: struct.pack('<I', 7)})
            else:
                self.assertEqual(d['hdr'], bytes([2, 0, 32, 0, 0, 0, 0, 1, 0, 0, 0, 0]))
                self.assertEqual(d['attrs'], {2: socket.inet_aton(fake_ims.LOOPBACK), 6: table, 15: table})

    def stages(self):
        return [s for s, _, _ in self.pcscf.seen]

    def uim_messages(self):
        return [msg for svc, _, msg in self.card.requests]

    # --- the XFRM requests -----------------------------------------------------------------
    def check_xfrm(self, challenge, alg='hmac-sha-1-96', ealg='aes-cbc', timeout_s=60, created=(4, 4),
                   removed=True):
        rand = challenge['rand']
        _, ck, ik, _, _ = milenage.Milenage(SET1['k'], SET1['opc']).f2345(rand)
        ds = fake_ims.xfrm_read(self.xlog)
        n_sa, n_pol = created
        kinds = [d['type'] for d in ds]
        want = ['newsa'] * n_sa + ['newpolicy'] * n_pol
        if removed:
            want += ['delpolicy'] * (n_pol - (1 if n_pol < 4 else 0)) + ['delsa'] * n_sa
        self.assertEqual(kinds, want)
        seqs = [d['seq'] for d in ds]
        self.assertEqual(seqs, list(range(seqs[0], seqs[0] + len(seqs))) if seqs else [])
        self.assertTrue(all(d['flags'] == 5 for d in ds))
        c, p, lo = self.pcscf.client, self.pcscf, fake_ims.LOOPBACK
        plan = [  # (out, spi, sport, dport): TS 33.203 7.1
            (1, p.spi_ps, c['port-c'], p.port_ps), (1, p.spi_pc, c['port-s'], p.port_pc),
            (0, c['spi-c'], p.port_ps, c['port-c']), (0, c['spi-s'], p.port_pc, c['port-s'])]
        lft = (INF, INF, INF, INF, 0, timeout_s + 300, 0, 0)
        auth = ('hmac(sha1)', 160, 96, ik + bytes(4)) if alg == 'hmac-sha-1-96' else ('hmac(md5)', 128, 96, ik)
        enc = ('cbc(aes)', 128, ck) if ealg == 'aes-cbc' else ('ecb(cipher_null)', 0, b'')
        sas = ds[:n_sa]
        pols = ds[n_sa:n_sa + n_pol]
        reqids = set()
        for d, (out, spi, sport, dport) in zip(sas, plan):
            self.assertEqual((d['dst'], d['src'], d['spi'], d['proto'], d['family'], d['mode'], d['replay']),
                             (lo, lo, spi, 50, 2, 0, 32))
            self.assertEqual(d['lft'], lft)
            self.assertEqual(d['auth'], auth)
            self.assertEqual(d['enc'], enc)
            self.assertEqual(d['attrs'], [2, 20])
            s = d['sel']
            self.assertEqual((s['dst'], s['src'], s['plen_d'], s['plen_s'], s['family'], s['dport'], s['sport'],
                              s['proto'], s['rest_zero']), (lo, lo, 32, 32, 2, 0, 0, 0, True))
            reqids.add(d['reqid'])
        self.assertEqual(len(reqids), n_sa)
        for d, sa, (out, spi, sport, dport) in zip(pols, sas, plan):
            s = d['sel']
            self.assertEqual((s['sport'], s['dport'], s['smask'], s['dmask'], s['proto'], s['plen_d'], s['plen_s'],
                              s['family'], s['ifindex'], s['user']), (sport, dport, 0xFFFF, 0xFFFF, 0, 32, 32, 2, 0, 0))
            self.assertEqual((d['dir'], d['action'], d['priority'], d['lft'], d['attrs']), (out, 0, 1000, lft, [5]))
            t = d['tmpl']
            self.assertEqual((t['dst'], t['src'], t['spi'], t['reqid'], t['proto'], t['mode'], t['family'],
                              t['optional'], t['algos'], t['size']),
                             (sa['dst'], sa['src'], spi, sa['reqid'], 50, 0, 2, 0, (0xFFFFFFFF,) * 3, 64))
        if removed:
            dels = ds[n_sa + n_pol:]
            dpols, dsas = dels[:len(dels) - n_sa], dels[len(dels) - n_sa:]
            for d, made in zip(dpols, pols):
                self.assertEqual((d['sel'], d['dir'], d['index'], d['size']), (made['sel'], made['dir'], 0, 64))
            for d, made in zip(dsas, sas):
                self.assertEqual((d['dst'], d['spi'], d['family'], d['proto'], d['size']),
                                 (made['dst'], made['spi'], 2, 50, 24))

    # --- registrations ---------------------------------------------------------------------
    def test_isim_registration(self):
        out = self.register()
        self.assertEqual(self.uim_messages(), [0x22, 0x2F, 0x20, 0x20, 0x21, 0x20, 0x21, 0x34, 0x23])
        self.assertEqual(self.card.uim, [(0x2F, None, None), (0x20, 0x6F02, 4), (0x20, 0x6F03, 4), (0x21, 0x6F04, 4),
                                         (0x20, 0x6F07, 4), (0x21, 0x6F09, 4), (0x34, 0x0B, 4)])
        self.check_policy()
        self.assertEqual(self.card.auth_results, ['ok'])
        self.assertEqual(self.card.held, set())
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.assertEqual(self.dns.queries, [(fake_ims.DOMAIN, 35), ('_sip._udp.pcscf.' + fake_ims.DOMAIN, 33)])
        self.assertEqual(self.pcscf.sas_at_protected, {'newsa': 4, 'newpolicy': 4})
        self.assertEqual(self.pcscf.challenges[0][1], SET1['f2'])       # the card's RES is TS 35.208 f2
        self.check_xfrm(SET1)
        self.lines_in(out, 'IMSR env state=up iface=match ipv4=yes dns_servers=2 mtu=1400',
                      'IMSR card status=ok apps=2 usim=yes isim=yes', 'IMSR identity source=isim impu_scheme=sip',
                      'IMSR identity instance=uuid_urn aka_app=isim',
                      'IMSR ist bytes=2 pcscf_address=no gba=yes pcscf_local_breakout=no sm_over_ip=no',
                      'IMSR pcscf_ef read=absent records=0 fqdn=0 ipv4=0 ipv6=0 other=0',
                      'IMSR policy outcome=ok pref=9050 table=9050',
                      'IMSR pcscf source=home_domain found_by=naptr transport=udp port=%d' % self.pcscf.port,
                      'IMSR policy_cleanup rule=removed table_entry=removed',
                      'IMSR challenge www_authenticate=1 algorithm=akav1-md5 qop=auth nonce_bytes=35 server_data=yes '
                      'opaque=yes realm=home_domain',
                      'IMSR secagree server_offers=1 chosen=ipsec-3gpp alg=hmac-sha-1-96 ealg=aes-cbc server_port_c=%d '
                      'server_port_s=%d' % (self.pcscf.port_pc, self.pcscf.port_ps),
                      'IMSR registered expires=600000 expires_from=contact contacts=2 associated_uris=2 rspauth=ok',
                      'IMSR deregister outcome=ok', 'IMSR cleanup states_removed=4 policies_removed=4 remove_errors=0',
                      'IMSR uim release=ok other_packets=9', 'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR dns source=home_domain naptr=noerror naptr_records=3 naptr_usable=2 srv=noerror srv_records=2 '
                              r'a=not_asked a_records=1 queries=2 retries=0 ms=\d+\n')
        self.assertRegex(out, r'IMSR aka app=isim context=ims outcome=ok res_bytes=8 ms=\d+\n')
        self.assertRegex(out, r'IMSR xfrm outcome=ok states=4 policies=4 mode=transport auth=hmac-sha-1-96 '
                              r'enc=aes-cbc ms=\d+\n')
        self.assertRegex(out, r'IMSR answer stage=initial status=401 word=unauthorized ms=\d+ retransmits=0 '
                              r'provisional=0\n')
        self.assertRegex(out, r'IMSR answer stage=protected status=200 word=ok ms=\d+ retransmits=0 provisional=0\n')
        self.assertNotIn('IMSR headers', out)
        self.assertNotIn('IMSR pani', out)          # without -N: no NAS message, no header, no line

    def test_usim_only(self):
        out = self.register('-u', usim_identity=True)
        self.assertEqual(self.uim_messages(), [0x22, 0x20, 0x20, 0x34, 0x23])
        self.assertEqual(self.card.uim, [(0x20, 0x6F07, 0), (0x20, 0x6FAD, 0), (0x34, 0x03, 0)])
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.check_xfrm(SET1)
        self.lines_in(out, 'IMSR identity source=usim_imsi imsi_digits=15 mnc_digits=2 mnc_digits_from=ef_ad',
                      'IMSR identity instance=uuid_urn aka_app=usim', 'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR aka app=usim context=3g outcome=ok res_bytes=8 ms=\d+\n')
        self.assertNotIn('IMSR card', out)

    def test_no_isim_application(self):
        out = self.register(card={'isim': False})
        self.assertEqual(self.card.uim, [(0x2F, None, None), (0x20, 0x6F07, 0), (0x20, 0x6FAD, 0), (0x34, 0x03, 0)])
        self.lines_in(out, 'IMSR card status=ok apps=1 usim=yes isim=no', 'IMSR RESULT rc=0 registered')

    def test_isim_files_unusable(self):
        out = self.register(card={'isim_files': False})
        self.assertEqual(self.card.uim, [(0x2F, None, None), (0x20, 0x6F02, 4), (0x20, 0x6F07, 0), (0x20, 0x6FAD, 0),
                                         (0x20, 0x6F07, 4), (0x21, 0x6F09, 4), (0x34, 0x0B, 4)])
        self.lines_in(out, 'IMSR identity isim_files=unusable fallback=usim', 'IMSR ist read=absent',
                      'IMSR RESULT rc=0 registered')

    def test_sync_failure(self):
        out = self.register(card={'sqn_ms': 0xFFFFFFFFFF00})
        self.assertEqual(self.card.auth_results, ['sync', 'ok'])
        self.assertEqual(self.stages(), ['initial', 'resync', 'protected', 'deregister'])
        self.check_xfrm(SET2)
        self.assertRegex(out, r'IMSR aka app=isim context=ims outcome=sync_failure ms=\d+\n')
        self.assertRegex(out, r'IMSR send stage=resync transport=(udp|tcp)( tcp_because=size)? protected=no bytes=\d+ '
                              r'cseq=2 expires=600000\n')
        self.lines_in(out, 'IMSR RESULT rc=0 registered')

    def test_mac_failure(self):
        out = self.register(pcscf={'mode': 'mac'}, rc=8)
        self.assertEqual(self.card.auth_results, ['mac'])
        self.assertEqual(self.stages(), ['initial'])
        self.assertEqual(fake_ims.xfrm_read(self.xlog), [])
        self.assertRegex(out, r'IMSR aka app=isim context=ims outcome=mac_failure ms=\d+\n')
        self.lines_in(out, 'IMSR uim release=ok other_packets=9', 'IMSR RESULT rc=8 aka_failed')
        self.check_policy()

    def test_md5_null_chosen_by_q(self):
        server = (('hmac-sha-1-96', 'aes-cbc', '0.1'), ('hmac-md5-96', 'null', '0.5'), ('hmac-md5-96', 'des-ede3-cbc', '0.9'))
        out = self.register(pcscf={'server': server})
        self.check_xfrm(SET1, alg='hmac-md5-96', ealg='null')
        self.lines_in(out, 'IMSR secagree server_offers=3 chosen=ipsec-3gpp alg=hmac-md5-96 ealg=null server_port_c=%d '
                           'server_port_s=%d' % (self.pcscf.port_pc, self.pcscf.port_ps))

    def test_tcp_from_naptr(self):
        out = self.register(dns='tcp-only')
        self.assertEqual([t for _, t, _ in self.pcscf.seen], ['tcp', 'tcp', 'tcp'])
        self.assertEqual(self.dns.queries[1], ('_sip._tcp.pcscf.' + fake_ims.DOMAIN, 33))
        self.check_xfrm(SET1)
        self.lines_in(out, 'IMSR pcscf source=home_domain found_by=naptr transport=tcp port=%d' % self.pcscf.port)

    def test_udp_forced(self):
        out = self.register('-T', 'udp')
        self.assertEqual([t for _, t, _ in self.pcscf.seen], ['udp', 'udp', 'udp'])
        sizes = [int(n) for n in re.findall(r'IMSR send stage=\w+ transport=udp protected=\w+ bytes=(\d+)', out)]
        self.assertEqual(len(sizes), 3)

    def test_size_rule(self):
        # Without -T the protected REGISTER, with Security-Verify, goes over TCP when longer than 1300 bytes.
        out = self.register()
        m = re.search(r'IMSR send stage=protected transport=(\w+)( tcp_because=size)? protected=yes bytes=(\d+)', out)
        self.assertIsNotNone(m, out)
        self.assertEqual(m.group(1) == 'tcp', int(m.group(3)) > 1300)
        self.assertEqual(m.group(2) is not None, int(m.group(3)) > 1300)
        self.assertEqual(self.pcscf.seen[1][1], m.group(1))

    def test_pcscf_option_skips_dns(self):
        self.start()
        try:
            rc, out = self.run_tool('-p', '%s:%d' % (fake_ims.LOOPBACK, self.pcscf.port))
        finally:
            self.stop()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.pcscf.errors, [])
        self.assertEqual(self.dns.queries, [])
        self.lines_in(out, 'IMSR pcscf source=option found_by=option transport=udp port=%d' % self.pcscf.port,
                      'IMSR RESULT rc=0 registered')
        self.assertNotIn((0x21, 0x6F09, 4), self.card.uim)        # EF_P-CSCF is not read with -p
        self.check_policy()

    def test_dns_without_naptr(self):
        out = self.register(dns='no-naptr')
        self.assertEqual(self.dns.queries, [(fake_ims.DOMAIN, 35), ('_sip._udp.' + fake_ims.DOMAIN, 33)])
        self.lines_in(out, 'IMSR pcscf source=home_domain found_by=srv transport=udp port=%d' % self.pcscf.port)
        self.assertRegex(out, r'IMSR dns source=home_domain naptr=nxdomain naptr_records=0 ')

    def test_dns_retry(self):
        out = self.register(dns='drop-first')
        self.assertRegex(out, r'IMSR dns source=home_domain naptr=noerror .* queries=3 retries=1 ms=\d+\n')

    def test_interval_too_brief(self):
        out = self.register(pcscf={'mode': '423'})
        self.assertEqual(self.stages(), ['initial', 'initial', 'protected', 'deregister'])
        self.assertRegex(out, r'IMSR send stage=initial transport=udp protected=no bytes=\d+ cseq=2 expires=3600\n')
        self.lines_in(out, 'IMSR registered expires=3600 expires_from=contact contacts=2 associated_uris=2 rspauth=ok')

    def test_too_large_switches_to_tcp(self):
        self.register(pcscf={'mode': '513'})
        self.assertEqual([(s, t) for s, t, _ in self.pcscf.seen],
                         [('initial', 'udp'), ('initial', 'tcp'), ('protected', 'tcp'), ('deregister', 'tcp')])

    # --- the TCP connection closed by the other side ------------------------------------------------
    def check_reconnected(self, out, reason=None):
        # The de-REGISTER arrives on a second connection to the protected server port, from the
        # protected client port (the P-CSCF checks the source port of every protected request).
        self.assertEqual(self.pcscf.accepted.count('protected'), 2, out)
        self.assertEqual([(s, t) for s, t, _ in self.pcscf.seen][-2:], [('protected', 'tcp'), ('deregister', 'tcp')])
        self.assertEqual(self.pcscf.seen[-1][2], self.pcscf.seen[-2][2])
        # The reason depends on when the close is seen: before the write, at it or after it.
        reason = reason or re.search(r'reason=(closed_by_peer|send_failed|receive_failed) ', out).group(1)
        self.lines_in(out, 'IMSR reconnect stage=deregister reason=%s outcome=connected' % reason,
                      'IMSR deregister outcome=ok', 'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR answer stage=deregister status=200 word=ok ms=\d+ retransmits=0 provisional=0\n')
        self.assertRegex(out, r'IMSR counts .* registered=yes deregistered=yes kept=no\n')
        self.check_xfrm(SET1)
        self.check_policy()

    def test_tcp_closed_by_peer_after_200(self):
        # What a P-CSCF did on the phone: the 200 to the protected REGISTER (TCP by the size rule),
        # then the connection closed. The de-REGISTER must still be delivered.
        out = self.register(pcscf={'tcp_close': 'after-200'})
        self.assertRegex(out, r'IMSR send stage=protected transport=tcp tcp_because=size protected=yes ')
        self.check_reconnected(out)

    def test_tcp_closed_by_peer_after_200_all_tcp(self):
        out = self.register('-T', 'tcp', pcscf={'tcp_close': 'after-200'})
        self.assertEqual(self.pcscf.accepted, ['unprotected', 'protected', 'protected'])
        self.check_reconnected(out)

    def test_tcp_closed_by_peer_on_the_deregister(self):
        # The connection is still open when the de-REGISTER is written and closed before an answer:
        # the same request goes again on a new connection.
        out = self.register(pcscf={'tcp_close': 'on-deregister'})
        self.assertEqual(self.pcscf.dropped, 1)
        self.assertRegex(out, r'IMSR reconnect stage=deregister reason=(closed_by_peer|receive_failed) '
                              r'outcome=connected\n')
        m = re.search(r'reason=(\w+) outcome=connected', out)
        self.check_reconnected(out, m.group(1))
        self.assertEqual(len(re.findall(r'IMSR send stage=deregister ', out)), 1)

    def test_tcp_reconnect_refused_says_why(self):
        # No new connection is taken: the answer line names the step and the errno.
        out = self.register(pcscf={'tcp_close': 'gone'})
        self.assertEqual(self.stages(), ['initial', 'protected'])
        self.lines_in(out, 'IMSR deregister outcome=no_answer', 'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR reconnect stage=deregister reason=(closed_by_peer|send_failed|receive_failed) '
                              r'outcome=failed\n')
        self.assertRegex(out, r'IMSR answer stage=deregister status=send_failed step=connect error=ECONNREFUSED '
                              r'ms=\d+ retransmits=0 provisional=0\n')
        self.assertRegex(out, r'IMSR counts .* registered=yes deregistered=no kept=no\n')
        self.check_xfrm(SET1)

    def test_tcp_connection_kept_when_open(self):
        out = self.register('-T', 'tcp')
        self.assertEqual(self.pcscf.accepted, ['unprotected', 'protected'])
        self.assertNotIn('IMSR reconnect', out)

    # --- -P: the SIP port of a P-CSCF that comes without one ----------------------------------------
    # command() gives every run -P with the P-CSCF's port, so the tests of the PCO's address and
    # name, of EF_P-CSCF and of the A answer (port=<that port> in their pcscf line) cover -P too.
    def test_sip_port_option_for_an_address_without_a_port(self):
        # -p with an address only takes the port of -P (command() gives -P the P-CSCF's port).
        self.start()
        try:
            rc, out = self.run_tool('-p', fake_ims.LOOPBACK)
        finally:
            self.stop()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.pcscf.errors, [])
        self.lines_in(out, 'IMSR pcscf source=option found_by=option transport=udp port=%d' % self.pcscf.port)

    def test_sip_port_option_loses_to_a_port_in_p(self):
        # The last -P counts (here a port nothing listens on); the port of -p is used all the same,
        # whichever comes first.
        for args in (['-P', '9', '-p', '%s:%d' % (fake_ims.LOOPBACK, 0)], ['-p', '%s:%d' % (fake_ims.LOOPBACK, 0), '-P', '9']):
            self.start()
            try:
                args = [a.replace(':0', ':%d' % self.pcscf.port) for a in args]
                rc, out = self.run_tool(*args)
            finally:
                self.stop()
            self.assertEqual(rc, 0, out)
            self.assertEqual(self.pcscf.errors, [])
            self.lines_in(out, 'IMSR pcscf source=option found_by=option transport=udp port=%d' % self.pcscf.port)

    def test_sip_port_default_is_5060(self):
        # No -P: port 5060, where nothing answers on the loopback address (the run is cut short).
        self.start()
        try:
            cmd = [a for a in self.command('-t', '5', '-p', fake_ims.LOOPBACK)]
            at = cmd.index('-P')
            del cmd[at:at + 2]
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        finally:
            self.stop()
        out = p.stdout.decode('ascii')
        self.check_output(p.returncode, out, p.stderr)
        self.lines_in(out, 'IMSR pcscf source=option found_by=option transport=udp port=5060')
        self.assertEqual(self.pcscf.requests, [])

    def test_provisional_answers(self):
        out = self.register(pcscf={'mode': 'provisional'})
        self.assertRegex(out, r'IMSR answer stage=initial status=401 word=unauthorized ms=\d+ retransmits=0 provisional=1\n')
        self.assertRegex(out, r'IMSR answer stage=protected status=200 word=ok ms=\d+ retransmits=0 provisional=1\n')

    def test_forbidden(self):
        out = self.register(pcscf={'mode': 'forbidden'}, rc=7)
        self.assertEqual(self.stages(), ['initial', 'protected'])
        self.check_xfrm(SET1)
        self.assertRegex(out, r'IMSR answer stage=protected status=403 word=forbidden ')
        self.lines_in(out, 'IMSR cleanup states_removed=4 policies_removed=4 remove_errors=0', 'IMSR RESULT rc=7 rejected')
        self.assertNotIn('stage=deregister', out)

    def test_no_answer_times_out(self):
        start = time.time()
        out = self.register('-t', '5', pcscf={'mode': 'silent'}, rc=6)
        self.assertLess(time.time() - start, 20)
        m = re.search(r'IMSR answer stage=initial status=none ms=\d+ retransmits=(\d+) provisional=0\n', out)
        self.assertIsNotNone(m, out)
        self.assertGreaterEqual(int(m.group(1)), 3)
        self.assertEqual(fake_ims.xfrm_read(self.xlog), [])
        self.lines_in(out, 'IMSR uim release=ok other_packets=8', 'IMSR RESULT rc=6 no_answer')
        self.check_policy()
        self.assertEqual(self.card.held, set())

    def test_signal_removes_everything(self):
        self.start(pcscf={'mode': 'hold'})
        try:
            p = subprocess.Popen(self.command(), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            seen = []
            for line in p.stdout:
                seen.append(line.decode())
                if line.startswith(b'IMSR send stage=protected'):
                    time.sleep(0.3)
                    p.send_signal(signal.SIGTERM)
                    break
            rest, err = p.communicate(timeout=30)
        finally:
            self.stop()
        out = ''.join(seen) + rest.decode()
        self.check_output(p.returncode, out, err)
        self.assertEqual(p.returncode, 11, out)
        self.check_xfrm(SET1)
        self.assertEqual(self.card.held, set())
        self.lines_in(out, 'IMSR answer stage=protected status=interrupted ms=0 retransmits=0 provisional=0',
                      'IMSR cleanup states_removed=4 policies_removed=4 remove_errors=0', 'IMSR uim release=ok other_packets=9',
                      'IMSR policy_cleanup rule=removed table_entry=removed', 'IMSR RESULT rc=11 interrupted')
        self.check_policy()

    def test_xfrm_failure_removes_what_was_made(self):
        out = self.register('--xfrm-fail', '6', rc=9)
        self.assertEqual(self.stages(), ['initial'])
        self.check_xfrm(SET1, created=(4, 2))
        self.lines_in(out, 'IMSR cleanup states_removed=4 policies_removed=1 remove_errors=0', 'IMSR RESULT rc=9 xfrm_failed')
        self.assertRegex(out, r'IMSR xfrm outcome=failed step=policy errno=17 states=4 policies=1 ')
        self.check_policy()

    def test_keep(self):
        out = self.register('-k')
        self.assertEqual(self.stages(), ['initial', 'protected'])
        self.check_xfrm(SET1)
        self.assertRegex(out, r'IMSR counts sip_ignored=0 dns_queries=2 total_ms=\d+ registered=yes deregistered=no kept=yes\n')

    def test_registered_without_challenge(self):
        out = self.register(pcscf={'mode': 'no-challenge'})
        self.assertEqual(self.stages(), ['initial', 'deregister-unprotected'])
        self.assertEqual(fake_ims.xfrm_read(self.xlog), [])
        self.lines_in(out, 'IMSR registered challenge=none', 'IMSR deregister outcome=ok', 'IMSR RESULT rc=0 registered')

    def test_imei_instance(self):
        digits = fake_modem.planted(3, 15)
        path = os.path.join(self.dir, 'imei')
        with open(path, 'w') as f:
            f.write(digits + '\n')
        want = re.escape('urn:gsma:imei:%s-%s-0' % (digits[:8], digits[8:14]))
        out = self.register('-m', path, pcscf={'instance': want})
        self.lines_in(out, 'IMSR identity instance=imei_urn aka_app=isim')
        for part in (digits, digits[:8], digits[8:14]):
            self.assertNotIn(part, out)

    def test_verbose_names_only(self):
        out = self.register('-v')
        self.lines_in(out, 'IMSR headers stage=initial names=via,from,to,call-id,cseq,www-authenticate,security-server,'
                           'content-length',
                      'IMSR headers stage=protected names=via,from,to,call-id,cseq,contact,p-associated-uri,path,other,'
                      'authentication-info,content-length')

    def test_verbose_values_of_a_refusal(self):
        # -v on a 403: the status line and one line per header field. Values that say why print;
        # values that could name the subscriber or a network node are hidden or print as '#'.
        refusal = ['Warning: 399 node7.%s "ICSCF(EXAMPLE REFUSAL)", 399 192.0.2.7 "second"' % fake_ims.DOMAIN,
                   'Reason: SIP;cause=403;text="Example refusal for %s"' % fake_ims.PHONE,
                   'Server: ExampleCore/7 (build 12)',
                   'Retry-After: 120 (maintenance)',
                   'P-Associated-URI: <%s>' % fake_ims.IMPU_ISIM,
                   'Path: <sip:node7.%s;lr>' % fake_ims.DOMAIN,
                   'P-Charging-Vector: icid-value=abc%s' % fake_ims.PHONE,
                   'Error-Info: <sip:help@other.example>',
                   'WWW-Authenticate: Digest realm="%s",nonce="bm9uY2U=",algorithm=AKAv1-MD5,qop="auth,auth-int",'
                   'stale=FALSE' % fake_ims.DOMAIN,
                   'Security-Server: ipsec-3gpp;q=0.1;alg=hmac-sha-1-96;ealg=aes-cbc;spi-c=1234;port-c=5062, tls;q=0.2',
                   'X/Odd: value']
        out = self.register('-v', pcscf={'mode': 'forbidden-initial', 'refusal': refusal}, rc=7)
        self.assertEqual(self.stages(), ['initial'])
        got = [line for line in out.splitlines() if line.startswith(('IMSR status', 'IMSR header '))]
        want = ['IMSR status stage=initial code=403 reason=Forbidden (Example Refusal)',
                'IMSR header stage=initial name=via value=hidden bytes=%d',
                'IMSR header stage=initial name=from value=hidden bytes=%d',
                'IMSR header stage=initial name=to value=hidden bytes=%d',
                'IMSR header stage=initial name=call-id value=hidden bytes=32',
                'IMSR header stage=initial name=cseq value=1 REGISTER',
                'IMSR header stage=initial name=warning value=399 # "ICSCF(EXAMPLE REFUSAL)", 399 # "second"',
                'IMSR header stage=initial name=reason value=SIP;cause=403;text="Example refusal for #"',
                'IMSR header stage=initial name=server value=ExampleCore/7 (build 12)',
                'IMSR header stage=initial name=retry-after value=120 (maintenance)',
                'IMSR header stage=initial name=p-associated-uri value=hidden bytes=%d',
                'IMSR header stage=initial name=path value=hidden bytes=%d',
                'IMSR header stage=initial name=p-charging-vector value=hidden bytes=%d',
                'IMSR header stage=initial name=error-info value=hidden bytes=%d',
                'IMSR header stage=initial name=www-authenticate scheme=Digest algorithm=AKAv1-MD5 qop=auth,auth-int '
                'stale=FALSE bytes=%d',
                'IMSR header stage=initial name=security-server mechanisms=ipsec-3gpp/hmac-sha-1-96/aes-cbc,tls bytes=%d',
                'IMSR header stage=initial name=other value=hidden bytes=5',
                'IMSR header stage=initial name=content-length value=0']
        self.assertEqual(len(got), len(want), out)
        for g, w in zip(got, want):
            self.assertRegex(g, '^' + re.escape(w).replace('%d', r'\d+') + '$')
        self.lines_in(out, 'IMSR headers stage=initial names=via,from,to,call-id,cseq,warning,reason,server,retry-after,'
                           'p-associated-uri,path,p-charging-vector,error-info,www-authenticate,security-server,other,'
                           'content-length', 'IMSR RESULT rc=7 rejected')
        self.assertEqual([u for u in self.card.uim if u[0] == 0x34], [])      # no challenge was run on the card

    def test_verbose_words_that_print_as_a_mark(self):
        # Each word of a shown value that could hold an identifier prints as '#'.
        refusal = ['Warning: 399 a.b "x" 1.2.3.4 2001:db8::5 user@host 1234567 123456 v1.2 end. '
                   + 'w' * 65 + ' caf\u00e9']
        out = self.register('-v', pcscf={'mode': 'forbidden-initial', 'refusal': refusal}, rc=7)
        self.lines_in(out, 'IMSR header stage=initial name=warning value=399 # "x" # # # # 123456 # end. # #')

    def test_user_agent_option(self):
        out = self.register('-A', 'Example-UA/1.0 (test build)', pcscf={'agent': 'Example-UA/1.0 (test build)'})
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.assertNotIn('Example-UA', out)

    def test_no_user_agent_by_default(self):
        self.register()
        self.assertTrue(all(r.get('user-agent') == [] for r in self.pcscf.requests))
        self.assertEqual(len(self.pcscf.requests), 3)

    def test_domain_option(self):
        # -D: the Request-URI, the realm and uri of the Authorization and the domain of From and To
        # (the fake checks each against its home and IMPU); the user part and the IMPI stay.
        domain = 'ims.other.example'
        impu = fake_ims.IMPU_ISIM.split('@')[0] + '@' + domain
        self.start(pcscf={'home': domain})
        self.pcscf.impu = impu
        try:
            rc, out = self.run_tool('-D', domain, '-p', '%s:%d' % (fake_ims.LOOPBACK, self.pcscf.port))
        finally:
            self.stop()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.pcscf.errors, [], out)
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.lines_in(out, 'IMSR domain home_domain=from_option impu=rewritten', 'IMSR RESULT rc=0 registered')
        first = self.pcscf.requests[0]
        self.assertEqual(first.first, 'REGISTER sip:%s SIP/2.0' % domain)
        self.assertEqual(first.one('to'), '<%s>' % impu)
        auth = fake_ims.params(first.one('authorization')[7:])
        self.assertEqual((auth['username'], auth['realm'], auth['uri']), (fake_ims.IMPI, domain, 'sip:' + domain))

    def test_domain_option_asks_dns_for_that_domain(self):
        self.start(pcscf={'home': 'ims.other.example'})
        self.pcscf.impu = fake_ims.IMPU_ISIM.split('@')[0] + '@ims.other.example'
        try:
            rc, out = self.run_tool('-D', 'ims.other.example', '-t', '5')
        finally:
            self.stop()
        # The fake DNS knows only the card's domain: the option's domain is asked first and gives
        # nothing, then the default domain from the IMSI gives the P-CSCF.
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.dns.queries[0], ('ims.other.example', 35))
        self.assertIn('IMSR pcscf source=default_domain ', out)
        self.assertEqual(self.pcscf.errors, [], out)

    # --- IPv6 ---------------------------------------------------------------------------------------
    V6_ENV = ['IPV6=' + fake_ims.LOOPBACK6_LONG, 'PREFIX6=64']

    def check_policy6(self):
        ds = fake_ims.rtnl_read(self.rlog)
        self.assertEqual([d['type'] for d in ds], ['newentry', 'newrule', 'delrule', 'delentry'])
        table = struct.pack('<I', 9050)
        for d in ds:
            if d['type'].endswith('entry'):
                self.assertEqual(d['hdr'], bytes([10, 0, 0, 0, 0, 4, 253, 1, 0, 0, 0, 0]))
                self.assertEqual(d['attrs'], {15: table, 4: struct.pack('<I', 7)})
            else:
                self.assertEqual(d['hdr'], bytes([10, 0, 128, 0, 0, 0, 0, 1, 0, 0, 0, 0]))
                self.assertEqual(d['attrs'], {2: socket.inet_pton(socket.AF_INET6, fake_ims.LOOPBACK6), 6: table, 15: table})

    def test_ipv6_pcscf_from_pco_stops_after_the_challenge(self):
        # -6: the PCO's IPv6 P-CSCF from the call's IPv6 address, over UDP; Via and Contact carry
        # the address in brackets (the fake checks both); the rule and table entry are IPv6; after
        # the 401 the run stops: nothing is run on the card, no SA is made.
        self.write_env(dns=False, pco=self.V6_ENV + ['PCSCF4=192.0.2.7', 'PCSCF6=bad,::1,2001:db8::5', 'PCSCF_FQDN='])
        out = self.register('-6', '-T', 'udp', pcscf={'v6': True}, rc=13)
        self.assertEqual([(s, t) for s, t, _ in self.pcscf.seen], [('initial', 'udp')])
        req = self.pcscf.requests[0]
        self.assertRegex(req.one('via'), r'^SIP/2\.0/UDP \[0:0:0:0:0:0:0:1\]:\d+;branch=')
        self.assertRegex(req.one('contact'), r'^<sip:[^@>]+@\[0:0:0:0:0:0:0:1\]:\d+>;')
        self.assertEqual(len(req.one('security-client').split(',')), 4)
        self.lines_in(out, 'IMSR ipv6 register_over=ipv6 address=yes pcscf6=2 after_401=stops_no_sas_over_ipv6',
                      'IMSR pco pcscf4=1 pcscf6=2 fqdn=0 ipv6=used',
                      'IMSR pcscf source=pco entry=ipv6 found_by=direct transport=udp port=%d' % self.pcscf.port,
                      'IMSR policy outcome=ok family=ipv6 pref=9050 table=9050',
                      'IMSR ipv6 after_401=stopped reason=sas_over_ipv6_not_implemented',
                      'IMSR RESULT rc=13 unsupported')
        self.assertRegex(out, r'IMSR answer stage=initial status=401 word=unauthorized ')
        self.assertRegex(out, r'IMSR secagree server_offers=1 chosen=ipsec-3gpp ')
        self.assertEqual([u for u in self.card.uim if u[0] == 0x34], [])
        self.assertEqual(fake_ims.xfrm_read(self.xlog), [])
        self.assertEqual(self.dns.queries, [])
        self.check_policy6()

    def test_ipv6_pcscf_option_over_tcp_refused(self):
        # -p [IPV6]:PORT, over TCP, a 403 read back with -v.
        self.write_env(dns=False, pco=self.V6_ENV)
        self.start(pcscf={'v6': True, 'mode': 'forbidden-initial', 'refusal': ['Warning: 399 node7.example "why"']})
        try:
            rc, out = self.run_tool('-v', '-T', 'tcp', '-p', '[%s]:%d' % (fake_ims.LOOPBACK6, self.pcscf.port))
        finally:
            self.stop()
        self.assertEqual(rc, 7, out)
        self.assertEqual(self.pcscf.errors, [], out)
        self.assertEqual([(s, t) for s, t, _ in self.pcscf.seen], [('initial', 'tcp')])
        req = self.pcscf.requests[0]
        self.assertRegex(req.one('via'), r'^SIP/2\.0/TCP \[0:0:0:0:0:0:0:1\];branch=')
        self.assertRegex(req.one('contact'), r'^<sip:[^@>]+@\[0:0:0:0:0:0:0:1\]:\d+;transport=tcp>;')
        self.lines_in(out, 'IMSR pcscf source=option entry=ipv6 found_by=option transport=tcp port=%d' % self.pcscf.port,
                      'IMSR header stage=initial name=warning value=399 # "why"', 'IMSR RESULT rc=7 rejected')
        self.check_policy6()

    def test_ipv6_registered_without_challenge(self):
        # A bare IPv6 address for -p needs the default port, so the bracket form is used; a 200
        # without a challenge is followed by the de-REGISTER, also over IPv6.
        self.write_env(dns=False, pco=self.V6_ENV)
        self.start(pcscf={'v6': True, 'mode': 'no-challenge'})
        try:
            rc, out = self.run_tool('-p', '[0:0:0:0:0:0:0:1]:%d' % self.pcscf.port)
        finally:
            self.stop()
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.pcscf.errors, [], out)
        self.assertEqual(self.stages(), ['initial', 'deregister-unprotected'])
        self.check_policy6()

    def test_ipv6_needs_address_and_pcscf(self):
        for pco, args, word in ((['PCSCF6=::1'], ['-6'], 'no_ipv6_address_in_the_settings_file'),
                                (self.V6_ENV + ['PCSCF6='], ['-6'], 'no_ipv6_pcscf_in_the_settings_file'),
                                (['PCSCF4=192.0.2.7'], ['-p', '[::1]:5060'], 'no_ipv6_address_in_the_settings_file')):
            self.write_env(pco=pco)
            self.start()
            try:
                rc, out = self.run_tool(*args)
            finally:
                self.stop()
            self.assertEqual(rc, 3, out)
            self.assertIn(' stopped=%s\n' % word, out)
            self.assertEqual(self.pcscf.seen, [])                # no falling back to IPv4
            self.assertEqual(fake_ims.rtnl_read(self.rlog), [])

    def test_ipv6_cleanup_only(self):
        p = subprocess.run([TOOL, '-C', '-6', '--rtnl-log', self.rlog], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        self.assertEqual(p.returncode, 0, p.stdout)
        ds = fake_ims.rtnl_read(self.rlog)
        self.assertEqual([(d['type'], d['hdr'][0], d['hdr'][2]) for d in ds], [('delrule', 10, 0), ('delentry', 10, 0)])

    # --- P-Access-Network-Info (-N) -----------------------------------------------------------------
    def check_pani_hidden(self, out, value, *parts):
        """Neither the header value nor its parts in the output or in any file the run wrote."""
        for v in (value, value.split('=')[1]) + parts:
            self.assertNotIn(v, out)
            self.assertNotIn(v.lower(), out.lower())
        for name in os.listdir(self.dir):
            with open(os.path.join(self.dir, name), 'rb') as f:
                data = f.read()
            for v in (value, value.split('=')[1]):
                self.assertNotIn(v.encode(), data, name)
                self.assertNotIn(v.encode().hex().encode(), data, name)

    def nas_requests(self):
        """(service, message) of the CTL and NAS requests of the run, in order."""
        return [(svc, msg) for svc, _, msg in self.card.requests if svc in (0, 3)]

    def test_pani_header(self):
        tac, cell = 0x1a2b, 0x0123456
        want = fake_ims.pani_value(tac=tac, cell=cell)
        self.assertEqual(want, '3GPP-E-UTRAN-FDD; utran-cell-id-3gpp=' + fake_ims.MCC + fake_ims.MNC + '1a2b' + '0123456')
        out = self.register('-N', card={'lte': fake_ims.lte_info(tac=tac, cell=cell)}, pcscf={'pani': want})
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])      # each checked for the value
        self.assertEqual(self.nas_requests(), [(0, 0x22), (0, 0x22), (3, 0x4D), (0, 0x23), (0, 0x23)])
        self.assertEqual(self.uim_messages()[6:11], [0x21, 0x22, 0x4D, 0x23, 0x34])  # after the identity, before AKA
        self.assertEqual(self.card.held, set())
        self.lines_in(out, 'IMSR pani sent=yes reason=ok', 'IMSR RESULT rc=0 registered')
        self.assertLess(out.index('IMSR pani '), out.index('IMSR send stage=initial'))
        self.assertNotIn('IMSR nas', out)
        self.check_xfrm(SET1)
        self.check_pani_hidden(out, want, '1a2b', '0123456', str(cell))

    def test_pani_three_digit_mnc(self):
        tac, cell, mnc = 0x0042, 0x00000ab, '012'
        want = fake_ims.pani_value(mnc=mnc, tac=tac, cell=cell)
        self.assertEqual(want, '3GPP-E-UTRAN-FDD; utran-cell-id-3gpp=' + fake_ims.MCC + mnc + '0042' + '00000ab')
        out = self.register('-N', card={'lte': fake_ims.lte_info(mnc=mnc, tac=tac, cell=cell)}, pcscf={'pani': want})
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.lines_in(out, 'IMSR pani sent=yes reason=ok', 'IMSR RESULT rc=0 registered')
        self.check_pani_hidden(out, want, fake_ims.MCC + mnc, '00000ab')

    def test_pani_field_invalid(self):
        # A valid flag at 0, or a cell ID wider than 28 bits: no header, the run goes on.
        for kw in ({'cell_valid': 0}, {'network_valid': 0}, {'tac_valid': 0}, {'cell': 0x10000000}):
            with self.subTest(**kw):
                out = self.register('-N', card={'lte': fake_ims.lte_info(**kw)})
                self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
                self.assertEqual(self.nas_requests(), [(0, 0x22), (0, 0x22), (3, 0x4D), (0, 0x23), (0, 0x23)])
                self.assertEqual(self.card.held, set())
                self.lines_in(out, 'IMSR pani sent=no reason=field_invalid', 'IMSR RESULT rc=0 registered')
                self.check_pani_hidden(out, fake_ims.pani_value(), '1a2b', '0123456')

    def test_pani_no_lte_info(self):
        # No TLV 0x19, or one shorter than 29 bytes.
        for lte in (None, fake_ims.lte_info()[:28]):
            with self.subTest(lte=lte):
                out = self.register('-N', card={'lte': lte})
                self.assertEqual(self.card.held, set())
                self.lines_in(out, 'IMSR pani sent=no reason=no_lte_info', 'IMSR RESULT rc=0 registered')

    def test_pani_no_nas_client(self):
        out = self.register('-N', card={'lte': fake_ims.lte_info(), 'nas_client': False})
        self.assertEqual(self.nas_requests(), [(0, 0x22), (0, 0x22), (0, 0x23)])   # no get system info, no release
        self.lines_in(out, 'IMSR pani sent=no reason=no_nas_client', 'IMSR RESULT rc=0 registered')

    # --- where the P-CSCF comes from --------------------------------------------------------------
    def test_pcscf_from_pco_first(self):
        # The PCO's IPv4 address comes before the ISIM's EF_P-CSCF (not read then) and DNS; no DNS
        # server is needed for it. IPv6 and names are counted only.
        recs = [fake_ims.pcscf_record(0, ('nowhere.' + fake_ims.DOMAIN).encode())]
        self.write_env(dns=False, pco=['PCSCF4=0.0.0.0,%s,192.0.2.7,bad' % fake_ims.LOOPBACK, 'PCSCF6=2001:db8:0:0:0:0:0:5',
                                       'PCSCF_FQDN=pcscf1.%s,bad name' % fake_ims.DOMAIN])
        out = self.register(card={'pcscf_records': recs, 'ist': b'\x01'})
        self.assertEqual(self.dns.queries, [])
        self.assertEqual([u for u in self.card.uim if u[1] == 0x6F09], [])
        self.assertNotIn('IMSR pcscf_ef', out)
        self.assertEqual(self.stages(), ['initial', 'protected', 'deregister'])
        self.lines_in(out, 'IMSR env state=up iface=match ipv4=yes dns_servers=0 mtu=1400',
                      'IMSR pco pcscf4=2 pcscf6=1 fqdn=1 ipv6=not_used',
                      'IMSR pcscf source=pco entry=ipv4 found_by=direct transport=udp port=%d' % self.pcscf.port,
                      'IMSR RESULT rc=0 registered')
        self.check_policy()

    def test_pcscf_from_pco_name(self):
        # Only a name by PCO: asked of the call's DNS servers (an A question), before the ISIM and DNS.
        self.write_env(pco=['PCSCF4=', 'PCSCF6=', 'PCSCF_FQDN=nowhere.%s,pcscf1.%s' % (fake_ims.DOMAIN, fake_ims.DOMAIN)])
        out = self.register()
        self.assertEqual(self.dns.queries, [('nowhere.' + fake_ims.DOMAIN, 1), ('pcscf1.' + fake_ims.DOMAIN, 1)])
        self.lines_in(out, 'IMSR pco pcscf4=0 pcscf6=0 fqdn=2 ipv6=none',
                      'IMSR pcscf source=pco entry=fqdn found_by=a transport=udp port=%d' % self.pcscf.port,
                      'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR dns source=pco entry=1 .* a=nxdomain a_records=0 queries=1 ')
        self.assertRegex(out, r'IMSR dns source=pco entry=2 .* a=noerror a_records=1 queries=2 ')   # counted over the run

    def test_pcscf_empty_pco_lines(self):
        # Empty PCO lists (the network gave none): no pco line, the order as before.
        self.write_env(pco=['PCSCF4=', 'PCSCF6=', 'PCSCF_FQDN='])
        out = self.register()
        self.assertNotIn('IMSR pco', out)
        self.lines_in(out, 'IMSR pcscf source=home_domain found_by=naptr transport=udp port=%d' % self.pcscf.port)

    def test_pcscf_option_before_pco(self):
        self.write_env(pco=['PCSCF4=192.0.2.7'])
        self.start()
        try:
            rc, out = self.run_tool('-p', '%s:%d' % (fake_ims.LOOPBACK, self.pcscf.port))
        finally:
            self.stop()
        self.assertEqual(rc, 0, out)
        self.assertNotIn('IMSR pco', out)
        self.lines_in(out, 'IMSR pcscf source=option found_by=option transport=udp port=%d' % self.pcscf.port)

    def test_pcscf_from_isim_ef_fqdn(self):
        recs = [fake_ims.pcscf_record(2, bytes(16)), fake_ims.pcscf_record(0, ('pcscf1.' + fake_ims.DOMAIN).encode()),
                fake_ims.pcscf_record(1, socket.inet_aton(fake_ims.LOOPBACK))]
        out = self.register(card={'pcscf_records': recs, 'ist': b'\x01'})
        self.assertEqual(self.dns.queries, [('pcscf1.' + fake_ims.DOMAIN, 1)])
        self.assertEqual([u for u in self.card.uim if u[1] == 0x6F09], [(0x21, 0x6F09, 4)] * 4)
        self.lines_in(out, 'IMSR ist bytes=1 pcscf_address=yes gba=no pcscf_local_breakout=no sm_over_ip=no',
                      'IMSR pcscf_ef read=records records=3 fqdn=1 ipv4=1 ipv6=1 other=0',
                      'IMSR pcscf source=isim_ef entry=fqdn found_by=a transport=udp port=%d' % self.pcscf.port,
                      'IMSR RESULT rc=0 registered')
        self.assertRegex(out, r'IMSR dns source=isim_ef entry=1 naptr=not_asked naptr_records=0 naptr_usable=0 '
                              r'srv=not_asked srv_records=0 a=noerror a_records=1 queries=1 retries=0 ms=\d+\n')
        self.check_policy()

    def test_pcscf_from_isim_ef_ipv4_after_unknown_fqdn(self):
        recs = [fake_ims.pcscf_record(0, ('nowhere.' + fake_ims.DOMAIN).encode()),
                fake_ims.pcscf_record(1, socket.inet_aton(fake_ims.LOOPBACK))]
        out = self.register(card={'pcscf_records': recs, 'ist': b'\x01'})
        self.assertEqual(self.dns.queries, [('nowhere.' + fake_ims.DOMAIN, 1)])
        self.assertRegex(out, r'IMSR dns source=isim_ef entry=1 .* a=nxdomain a_records=0 queries=1 ')
        self.lines_in(out, 'IMSR pcscf_ef read=records records=2 fqdn=1 ipv4=1 ipv6=0 other=0',
                      'IMSR pcscf source=isim_ef entry=ipv4 found_by=direct transport=udp port=%d' % self.pcscf.port)

    def test_pcscf_from_isim_ef_ipv4_text(self):
        recs = [fake_ims.pcscf_record(7, b'odd'), fake_ims.pcscf_record(1, fake_ims.LOOPBACK.encode())]
        out = self.register(card={'pcscf_records': recs})
        self.assertEqual(self.dns.queries, [])
        self.lines_in(out, 'IMSR pcscf_ef read=records records=2 fqdn=0 ipv4=1 ipv6=0 other=1',
                      'IMSR pcscf source=isim_ef entry=ipv4 found_by=direct transport=udp port=%d' % self.pcscf.port)

    def test_pcscf_ef_on_a_transparent_card(self):
        ef = (fake_ims.pcscf_record(0, ('nowhere.' + fake_ims.DOMAIN).encode(), 0) +
              fake_ims.pcscf_record(1, socket.inet_aton(fake_ims.LOOPBACK), 0))
        out = self.register(card={'pcscf_records': ef})
        self.assertEqual([u for u in self.card.uim if u[1] == 0x6F09], [(0x21, 0x6F09, 4), (0x20, 0x6F09, 4)])
        self.lines_in(out, 'IMSR pcscf_ef read=transparent records=0 fqdn=1 ipv4=1 ipv6=0 other=0',
                      'IMSR pcscf source=isim_ef entry=ipv4 found_by=direct transport=udp port=%d' % self.pcscf.port)

    def test_default_domain_after_home_domain(self):
        home = 'ims.example.net'
        out = self.register(card={'domain': home})
        self.assertEqual(self.dns.queries, [(home, 35), ('_sip._udp.' + home, 33), ('_sip._tcp.' + home, 33), (home, 1),
                                            (fake_ims.DOMAIN, 35), ('_sip._udp.pcscf.' + fake_ims.DOMAIN, 33)])
        self.assertEqual(self.card.uim[5:9], [(0x21, 0x6F09, 4), (0x20, 0x6F07, 0), (0x20, 0x6FAD, 0), (0x34, 0x0B, 4)])
        self.assertRegex(out, r'IMSR dns source=home_domain naptr=nxdomain .* a=nxdomain a_records=0 queries=4 ')
        self.lines_in(out, 'IMSR pcscf source=default_domain found_by=naptr transport=udp port=%d' % self.pcscf.port,
                      'IMSR RESULT rc=0 registered')

    def test_no_pcscf_found(self):
        out = self.register(card={'domain': 'ims.example.net'}, dns='empty', rc=5)
        self.assertEqual(len(self.dns.queries), 8)
        self.assertEqual(self.pcscf.seen, [])
        self.assertRegex(out, r'IMSR dns source=home_domain naptr=nxdomain ')
        self.assertRegex(out, r'IMSR dns source=default_domain naptr=nxdomain ')
        self.lines_in(out, 'IMSR pcscf source=none', 'IMSR RESULT rc=5 dns_failed')
        self.check_policy()

    # --- the policy rule and table entry ---------------------------------------------------------
    def test_table_entry_left_by_an_earlier_run(self):
        out = self.register('--rtnl-fail', '1', rc=3)
        self.check_policy(['newentry'])
        self.assertEqual((self.dns.queries, self.pcscf.seen), ([], []))
        self.lines_in(out, 'IMSR policy outcome=failed step=table_entry errno=17 '
                           'hint=left_by_an_earlier_run_remove_with_-C pref=9050 table=9050', 'IMSR RESULT rc=3 setup_failed')
        self.assertEqual(self.card.held, set())

    def test_rule_failure_removes_the_entry(self):
        out = self.register('--rtnl-fail', '2', rc=3)
        self.check_policy(['newentry', 'newrule', 'delentry'])
        self.lines_in(out, 'IMSR policy outcome=failed step=rule errno=17 pref=9050 table=9050',
                      'IMSR policy_cleanup table_entry=removed')

    def test_cleanup_only(self):
        p = subprocess.run([TOOL, '-C', '--rtnl-log', self.rlog], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        out = p.stdout.decode()
        self.check_output(p.returncode, out, p.stderr)
        self.assertEqual(p.returncode, 0)
        self.lines_in(out, 'IMSR cleanup_only rule=removed table_entry=removed pref=9050 table=9050', 'IMSR RESULT rc=0 cleaned')
        ds = fake_ims.rtnl_read(self.rlog)
        table = struct.pack('<I', 9050)
        self.assertEqual([(d['type'], d['flags'], d['hdr'], d['attrs']) for d in ds],
                         [('delrule', 5, bytes([2, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0]), {6: table, 15: table}),
                          ('delentry', 5, bytes([2, 0, 0, 0, 0, 4, 253, 1, 0, 0, 0, 0]), {15: table, 4: struct.pack('<I', 7)})])

    # --- refusals ----------------------------------------------------------------------------
    def test_settings_refused(self):
        for state, iface, dns, args in (('down', 'rmnet1', True, ()), ('up', 'rmnet0', True, ()), ('up', 'rmnet1', False, ()),
                                        ('up', 'rmnet1', True, ('-i', 'rmnet2'))):
            self.write_env(state, iface, dns)
            self.start()
            try:
                rc, out = self.run_tool(*args)
            finally:
                self.stop()
            self.assertEqual(rc, 3, out)
            self.assertEqual(self.card.requests, [])
            self.assertEqual(self.pcscf.seen, [])
            self.assertFalse(os.path.exists(self.rlog))

    def test_device_missing(self):
        self.start()
        try:
            cmd = self.command()
            cmd[2] = 'unix:' + self.uim + '-none'
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
        finally:
            self.stop()
        out = p.stdout.decode()
        self.check_output(p.returncode, out, p.stderr)
        self.assertEqual(p.returncode, 3)
        self.lines_in(out, 'IMSR RESULT rc=3 setup_failed')

    def test_usage(self):
        bad = [[], ['-t', '4'], ['-t', '601'], ['-x', '59'], ['-T', 'sctp'], ['-i', 'rmnet/1'], ['-i', ''],
               ['-p', '300.1.1.1'], ['-p', '10.0.0.1:0'], ['-p', '10.0.0.1:70000'], ['-e', 'relative.env'],
               ['-d', '/dev/smdcntl2'], ['-m', 'imei'], ['--xfrm-fail', '0'], ['-k', 'extra'], ['-t'],
               ['--rtnl-fail', '0'], ['-P', '0'], ['-P', '65536'], ['-P', 'sip'], ['-P'], ['--rtnl-log', 'relative'], ['-N', 'extra'],
               ['-p', '[::1'], ['-p', '[::1]:0'], ['-p', '[::1]x'], ['-p', '1::2::3'], ['-p', '1:2:3:4:5:6:7:8:9'],
               ['-p', '1:2:3:4:5:6:7'], ['-p', '::'], ['-p', '12345::1'], ['-p', '::g'], ['-6', '-p', '10.0.0.1'],
               ['-A', ''], ['-A', 'a\r\nVia: x'], ['-A', 'x' * 129], ['-A', ' lead'], ['-D', 'bad_domain'],
               ['-D', '-v'], ['-D', 'a@b'], ['-D', 'x' * 254], ['-D']]
        for args in bad:
            p = subprocess.run([TOOL] + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            out = p.stdout.decode()
            self.assertEqual(p.returncode, 2, (args, out))
            self.check_output(2, out, p.stderr)

    # --- rules of the source -----------------------------------------------------------------
    def test_source_rules(self):
        src = ''
        for name in ('ims-common.h', 'ims-reg.c', 'ims-call.c'):       # the programs and what they share
            with open(os.path.join(TOP, name)) as f:
                src += f.read()
        body = re.sub(r'//[^\n]*', '', src)
        allow = re.search(r'ALLOW\[\] = \{(.*?)\};', body, re.S).group(1)
        self.assertEqual(re.findall(r'\{ (SVC_\w+), (\w+) \}', allow),
                         [('SVC_CTL', 'CTL_GET_CLIENT_ID'), ('SVC_CTL', 'CTL_RELEASE_CLIENT_ID'),
                          ('SVC_UIM', 'UIM_GET_CARD_STATUS'), ('SVC_UIM', 'UIM_READ_TRANSPARENT'),
                          ('SVC_UIM', 'UIM_READ_RECORD'), ('SVC_UIM', 'UIM_AUTHENTICATE'),
                          ('SVC_NAS', 'NAS_GET_SYS_INFO')])
        self.assertEqual(re.findall(r'#define (?:CTL|UIM|NAS)_[A-Z_]+ (0x\w+)', body),
                         ['0x0022', '0x0023', '0x0020', '0x0021', '0x002F', '0x0034', '0x004D'])
        self.assertEqual(re.findall(r'#define SVC_\w+ (0x\w+)', body), ['0x00', '0x03', '0x0B'])
        self.assertIn('return nas_sends && tl == 0;', body)                  # NAS only with -N, no TLVs
        self.assertEqual(len(re.findall(r'\bq_send\(', body)), 2)            # definition, q_ask
        self.assertEqual(len(re.findall(r'\bwrite\(q_fd', body)), 1)         # only q_send writes to the device
        self.assertEqual(len(re.findall(r'\bnl_talk\(\)', body)), 4)      # the four XFRM request builders
        self.assertEqual(len(re.findall(r'\brt_talk\(\)', body)), 2)      # the rule and the table entry
        self.assertEqual(len(re.findall(r'\bnl_talk_on\(int', body)), 2)  # host and phone definitions
        self.assertIsNone(re.search(r'SO_BINDTODEVICE', body))             # answers come in on rmnet0
        self.assertIsNone(re.search(r'\b(?:printf|fprintf|sprintf|snprintf|puts|perror)\(', body))
        for name in os.listdir(TOP) + ['hosttest/' + n for n in os.listdir(HERE)]:
            path = os.path.join(TOP, name)
            if not os.path.isfile(path) or not name.endswith(('.c', '.h', '.py', '.sh', '.md')):
                continue
            with open(path, encoding='utf-8') as f:
                text = f.read()
            self.assertIn('SPDX-License-Identifier: Apache-2.0', text, name)
            self.assertIn('Copyright The bb2droid Authors', text, name)
            for word in ('tr' + 'ack', 'ro' + 'ute', 'ses' + 'sion'):
                self.assertIsNone(re.search(word, text, re.I), (name, word))
            self.assertIsNone(re.search(HANGUL, text), name)

    def test_milenage_vectors(self):
        milenage.self_check()


def main():
    global WORK, TOOL
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    WORK = os.path.abspath(sys.argv.pop(1))
    os.makedirs(WORK, exist_ok=True)
    TOOL = os.path.join(WORK, 'ims-reg-host')
    cc = os.environ.get('CC', 'cc')
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-DIMS_REG_HOST', '-o', TOOL,
                    os.path.join(TOP, 'ims-reg.c')], check=True)
    unittest.main(verbosity=2)


if __name__ == '__main__':
    main()
