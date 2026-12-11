# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""The other side of ims-reg's host test: a card behind the simulated QMUX device, a DNS server and
a P-CSCF/S-CSCF, all on loopback. Never copied to a phone.

- Card: tools/modem-sim's simulated modem (fake_modem.DeviceModem, one QMUX message per datagram,
  client IDs, an unrelated indication before every answer) with the UIM messages ims-reg uses:
  card status (a USIM and, unless told otherwise, an ISIM), read transparent, read record and
  authenticate. Authenticate runs Milenage with the keys of TS 35.208 test set 1, checks MAC-A
  and the sequence number, and answers RES, CK and IK, or AUTS, or SW 9862.
- DNS: NAPTR, SRV and A for the test home domain (MCC 001, MNC 01), with name compression.
- P-CSCF: answers the first REGISTER with 401 (AKAv1-MD5 challenge, Security-Server), checks the
  protected REGISTER (source port, Security-Verify, digest response, the SAs already requested)
  and answers 200 with Authentication-Info, then answers the de-REGISTER.
Identifier-shaped values are made at run time; the source holds none.
"""

import base64
import hashlib
import os
import re
import select
import socket
import struct
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'modem-sim', 'hosttest'))
import fake_modem  # noqa: E402
import milenage  # noqa: E402

SET1, SET2 = milenage.TEST_SETS
MCC, MNC = '001', '01'
DOMAIN = 'ims.mnc0%s.mcc%s.3gppnetwork.org' % (MNC, MCC)
MSIN = fake_modem.planted(4, 10)
IMSI = MCC + MNC + MSIN
PHONE = fake_modem.planted(6, 11)
IMPI = IMSI + '@' + DOMAIN
IMPU_ISIM = 'sip:+' + PHONE + '@' + DOMAIN
IMPU_TEMP = 'sip:' + IMSI + '@' + DOMAIN
USIM_AID = bytes.fromhex('a0000000871002') + bytes(range(1, 10))
ISIM_AID = bytes.fromhex('a0000000871004') + bytes(range(11, 20))
OPAQUE = 'b' + fake_modem.planted(2, 6)
LOOPBACK = '127.0.0.1'


def bcd(digits):
    digits += 'F' * (len(digits) % 2)
    return bytes(int(digits[i + 1] + digits[i], 16) for i in range(0, len(digits), 2))


def pcscf_record(kind, address, size=48):
    """One record of EF_P-CSCF (TS 31.103 4.2.8): 80, length, address type, address, FF padding."""
    body = bytes([kind]) + address
    return (bytes([0x80, len(body)]) + body).ljust(size, b'\xff')


def tlv(t, value):
    return struct.pack('<BH', t, len(value)) + value


def tlvs_of(body):
    out, i = [], 0
    while i + 3 <= len(body):
        t, n = body[i], struct.unpack('<H', body[i + 1:i + 3])[0]
        out.append((t, body[i + 3:i + 3 + n]))
        i += 3 + n
    if i != len(body):
        raise AssertionError('the TLVs do not fill the request')
    return out


class Card(fake_modem.DeviceModem):
    """The modem's UIM service with a USIM (and an ISIM) and Milenage keys of TS 35.208 set 1."""

    def __init__(self, image, path, isim=True, sqn_ms=0, isim_files=True, kc=True, domain=DOMAIN,
                 pcscf_records=None, ist=b'\x02\x00'):
        super().__init__(image, path)
        self.isim, self.isim_files, self.kc = isim, isim_files, kc
        self.domain, self.pcscf_records, self.ist = domain, pcscf_records, ist
        self.sqn_ms = sqn_ms
        self.mil = milenage.Milenage(SET1['k'], SET1['opc'])
        self.uim = []           # (message, file or context, target type)
        self.auth_results = []  # 'ok', 'sync', 'mac'

    def files(self):
        imsi = bytes([8, int(IMSI[0]) << 4 | 9]) + bcd(IMSI[1:])
        ad = bytes([0x00, 0x00, 0x00, len(MNC)])
        text = lambda s: bytes([0x80, len(s)]) + s.encode()           # noqa: E731
        impu = text(IMPU_ISIM)
        files = {(0, 0x6F07): imsi, (0, 0x6FAD): ad}       # transparent: bytes; linear fixed: a list
        if self.isim_files:
            files[(4, 0x6F02)] = text(IMPI)
            files[(4, 0x6F03)] = text(self.domain)
            files[(4, 0x6F04)] = [impu + b'\xff' * (64 - len(impu))]
            files[(4, 0x6F07)] = self.ist
            if self.pcscf_records is not None:
                recs = self.pcscf_records                   # bytes: a card that made the file transparent
                files[(4, 0x6F09)] = recs if isinstance(recs, bytes) else list(recs)
        return files

    def card_status(self):
        def app(kind, aid, state):
            return bytes([kind, state, 0, 0, 0, 0, len(aid)]) + aid + bytes([0, 2, 3, 10, 1, 3, 10])
        apps = [app(2, USIM_AID, 7)] + ([app(5, ISIM_AID, 1)] if self.isim else [])
        slot = bytes([1, 0, 3, 10, 0, len(apps)]) + b''.join(apps)
        return fake_modem.result_ok() + tlv(0x10, struct.pack('<4H', 0, 0xFFFF, 0xFFFF, 0xFFFF) + b'\x01' + slot)

    def target(self, value):
        if len(value) < 2 or len(value) != 2 + value[1]:
            raise AssertionError('target TLV')
        kind, aid = value[0], value[2:]
        if kind == 0 and not aid:
            return 0
        if kind == 4 and aid == ISIM_AID and self.isim:
            return 4
        raise AssertionError('unknown target %d' % kind)

    def service(self, svc, msg, body=b''):
        if svc != 11 or msg not in (0x002F, 0x0020, 0x0021, 0x0034):
            return super().service(svc, msg, body)
        if msg == 0x002F:
            if body:
                raise AssertionError('card status with TLVs')
            self.uim.append((msg, None, None))
            return self.card_status()
        t = dict(tlvs_of(body))
        if msg == 0x0034:
            return self.authenticate(t)
        if sorted(t) != [1, 2, 3]:
            raise AssertionError('read TLVs %r' % sorted(t))
        target = self.target(t[1])
        fid, plen = struct.unpack('<HB', t[2][:3])
        if t[2][3:] != b'\x00\x3f\xff\x7f' or plen != 4:
            raise AssertionError('path')
        where, length = struct.unpack('<HH', t[3])
        self.uim.append((msg, fid, target))
        data = self.files().get((target, fid))
        if length != 0:
            raise AssertionError('a read of part of a file')
        if data is None:
            return fake_modem.result_fail(0x0028) + tlv(0x10, b'\x6a\x82')            # file not found
        if isinstance(data, list) != (msg == 0x0021):
            return fake_modem.result_fail(0x0028) + tlv(0x10, b'\x69\x81')            # wrong structure
        if isinstance(data, list):
            if not 1 <= where <= len(data):
                return fake_modem.result_fail(0x0028) + tlv(0x10, b'\x6a\x83')        # no such record
            data = data[where - 1]
        elif where:
            raise AssertionError('a read from an offset')
        return fake_modem.result_ok() + tlv(0x10, b'\x90\x00') + tlv(0x11, struct.pack('<H', len(data)) + data)

    def authenticate(self, t):
        if sorted(t) != [1, 2]:
            raise AssertionError('authenticate TLVs %r' % sorted(t))
        target = self.target(t[1])
        context, n = t[2][0], struct.unpack('<H', t[2][1:3])[0]
        data = t[2][3:]
        self.uim.append((0x0034, context, target))
        if n != len(data) or n != 34 or data[0] != 16 or data[17] != 16:
            raise AssertionError('authenticate data')
        if context != (0x0B if target == 4 else 0x03):
            raise AssertionError('context %d for target %d' % (context, target))
        rand, autn = data[1:17], data[18:34]
        res, ck, ik, ak, _ = self.mil.f2345(rand)
        sqn = bytes(a ^ b for a, b in zip(autn[:6], ak))
        if self.mil.f1(rand, sqn, autn[6:8])[0] != autn[8:]:
            self.auth_results.append('mac')
            return fake_modem.result_fail(0x0010) + tlv(0x10, b'\x98\x62')
        if int.from_bytes(sqn, 'big') <= self.sqn_ms:
            self.auth_results.append('sync')
            auts = self.mil.auts(rand, self.sqn_ms.to_bytes(6, 'big'))
            return fake_modem.result_ok() + tlv(0x10, b'\x90\x00') + tlv(0x11, struct.pack('<H', 16) + b'\xdc\x0e' + auts)
        self.sqn_ms = int.from_bytes(sqn, 'big')
        self.auth_results.append('ok')
        content = b'\xdb' + bytes([len(res)]) + res + b'\x10' + ck + b'\x10' + ik
        if self.kc and target == 0:
            content += b'\x08' + bytes(range(8))
        return fake_modem.result_ok() + tlv(0x10, b'\x90\x00') + tlv(0x11, struct.pack('<H', len(content)) + content)


# ------------------------------------------------------------------------------------------------
# DNS

def dns_name(name):
    return b''.join(bytes([len(p)]) + p.encode() for p in name.split('.')) + b'\x00'


class Dns(threading.Thread):
    """Answers NAPTR, SRV and A on loopback for the test home domain only. mode: 'normal', 'tcp-only'
    (NAPTR offers SIP+D2T only), 'no-naptr' (NXDOMAIN for NAPTR), 'drop-first' (the first query gets
    no answer), 'empty' (NXDOMAIN for everything)."""

    def __init__(self, sip_port, mode='normal'):
        super().__init__(daemon=True)
        self.sip_port, self.mode = sip_port, mode
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind((LOOPBACK, 0))
        self.port = self.sock.getsockname()[1]
        self.queries = []
        self.halt = threading.Event()
        self.error = None

    def records(self, name, qtype):
        """(answers, additional) as (name, type, rdata) lists; None for NXDOMAIN."""
        target = 'pcscf1.' + DOMAIN
        if self.mode == 'empty':
            return None
        if qtype == 35 and name == DOMAIN and self.mode != 'no-naptr':
            def naptr(order, service, repl):
                return struct.pack('>HH', order, 50) + b'\x01s' + bytes([len(service)]) + service + b'\x00' + dns_name(repl)
            udp = naptr(10, b'SIP+D2U', '_sip._udp.pcscf.' + DOMAIN)
            tcp = naptr(20, b'SIP+D2T', '_sip._tcp.pcscf.' + DOMAIN)
            tls = naptr(5, b'SIPS+D2T', '_sips._tcp.pcscf.' + DOMAIN)
            return [(name, 35, tls)] + ([(name, 35, tcp)] if self.mode == 'tcp-only' else [(name, 35, tcp), (name, 35, udp)]), []
        if qtype == 33 and name in ('_sip._udp.pcscf.' + DOMAIN, '_sip._tcp.pcscf.' + DOMAIN,
                                    '_sip._udp.' + DOMAIN):
            far = struct.pack('>HHH', 20, 100, 1) + dns_name('pcscf9.' + DOMAIN)
            near = struct.pack('>HHH', 10, 5, self.sip_port) + dns_name(target)
            return [(name, 33, far), (name, 33, near)], [(target, 1, socket.inet_aton(LOOPBACK))]
        if qtype == 1 and name in (target, DOMAIN):
            return [(name, 1, socket.inet_aton(LOOPBACK))], []
        return None

    def answer(self, q):
        qid, flags, qd = struct.unpack('>HHH', q[:6])
        i, labels = 12, []
        while q[i]:
            labels.append(q[i + 1:i + 1 + q[i]].decode())
            i += 1 + q[i]
        qtype = struct.unpack('>H', q[i + 1:i + 3])[0]
        question = q[12:i + 5]
        name = '.'.join(labels).lower()
        self.queries.append((name, qtype))
        found = self.records(name, qtype)
        if found is None:
            return struct.pack('>HHHHHH', qid, 0x8183, 1, 0, 0, 0) + question
        answers, extra = found
        out = struct.pack('>HHHHHH', qid, 0x8180, 1, len(answers), 0, len(extra)) + question
        for n, t, rd in answers:          # the owner name points at the question
            out += b'\xc0\x0c' + struct.pack('>HHIH', t, 1, 60, len(rd)) + rd
        for n, t, rd in extra:            # the target's name points into the SRV answer
            at = out.find(dns_name(n))
            owner = struct.pack('>H', 0xC000 | at) if at >= 0 else dns_name(n)
            out += owner + struct.pack('>HHIH', t, 1, 60, len(rd)) + rd
        return out

    def run(self):
        self.sock.settimeout(0.05)
        try:
            while not self.halt.is_set():
                try:
                    q, peer = self.sock.recvfrom(512)
                except socket.timeout:
                    continue
                if self.mode == 'drop-first' and not self.queries:
                    self.queries.append(('dropped', 0))
                    continue
                self.sock.sendto(self.answer(q), peer)
        except Exception as error:  # reported by the test
            self.error = repr(error)

    def stop(self):
        self.halt.set()
        self.join(5)
        self.sock.close()


# ------------------------------------------------------------------------------------------------
# SIP

COMPACT = {'v': 'via', 'f': 'from', 't': 'to', 'i': 'call-id', 'm': 'contact', 'l': 'content-length',
           'k': 'supported'}


class Msg:
    def __init__(self, raw):
        head, _, self.body = raw.partition(b'\r\n\r\n')
        lines = head.decode('ascii').split('\r\n')
        self.first = lines[0]
        self.headers = []
        for line in lines[1:]:
            name, _, value = line.partition(':')
            name = name.strip().lower()
            self.headers.append((COMPACT.get(name, name), value.strip()))
        self.raw = raw

    def get(self, name):
        return [v for n, v in self.headers if n == name]

    def one(self, name):
        values = self.get(name)
        if len(values) != 1:
            raise AssertionError('%s: %d values' % (name, len(values)))
        return values[0]


def params(value):
    """name=value pairs of a header (quoted values unquoted)."""
    out = {}
    for m in re.finditer(r'([\w.+-]+)\s*=\s*("(?:[^"\\]|\\.)*"|[^,;\s]+)', value):
        v = m.group(2)
        out[m.group(1).lower()] = v[1:-1] if v.startswith('"') else v
    return out


def md5hex(*parts):
    return hashlib.md5(b':'.join(p if isinstance(p, bytes) else p.encode() for p in parts)).hexdigest()


def digest(username, realm, password, method, uri, nonce, nc=None, cnonce=None, qop=None):
    ha1 = md5hex(username, realm, password)
    ha2 = md5hex(method, uri) if qop != 'auth-int' else md5hex(method, uri, hashlib.md5(b'').hexdigest())
    if qop:
        return md5hex(ha1, nonce, nc, cnonce, qop, ha2)
    return md5hex(ha1, nonce, ha2)


class Pcscf(threading.Thread):
    """The network side. mode: 'ok', 'forbidden' (403 to the protected REGISTER), 'silent' (never
    answers), 'hold' (no answer to the protected REGISTER), '423', '513', 'no-challenge',
    'provisional' (100 before each final answer), 'mac' (a challenge made with another key).
    server: the Security-Server entries as (alg, ealg, q) tuples."""

    def __init__(self, card, xfrm_log, impi, impu, mode='ok', server=(('hmac-sha-1-96', 'aes-cbc', None),),
                 instance=None, home=DOMAIN):
        super().__init__(daemon=True)
        self.card, self.xfrm_log, self.mode, self.home = card, xfrm_log, mode, home
        self.impi, self.impu, self.server, self.instance = impi, impu, server, instance
        self.udp, self.tcp, self.port = self.bind_pair()
        self.ps, self.ps_tcp, self.port_ps = self.bind_pair()
        self.pc = self.bind(socket.SOCK_DGRAM, 0)
        self.port_pc = self.pc.getsockname()[1]
        self.spi_pc, self.spi_ps = 0x1000 + os.getpid() % 1000, 0x2000 + os.getpid() % 1000
        self.mil = milenage.Milenage(SET1['k'], SET1['opc'] if mode != 'mac' else SET2['opc'])
        self.conns = {}          # TCP connection -> (kind, buffer)
        self.seen = []           # (stage, transport, source port) of each request
        self.errors = []
        self.client = None       # Security-Client parameters
        self.challenges = []     # (rand, xres, ck, ik)
        self.done_423 = False
        self.sas_at_protected = None
        self.halt = threading.Event()
        self.error = None

    @classmethod
    def bind_pair(cls):
        """A UDP and a TCP socket on the same free port."""
        for _ in range(50):
            udp = cls.bind(socket.SOCK_DGRAM, 0)
            port = udp.getsockname()[1]
            try:
                return udp, cls.bind(socket.SOCK_STREAM, port), port
            except OSError:
                udp.close()
        raise OSError('no port free for both UDP and TCP')

    @staticmethod
    def bind(kind, port):
        s = socket.socket(socket.AF_INET, kind)
        if kind == socket.SOCK_STREAM:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind((LOOPBACK, port))
        if kind == socket.SOCK_STREAM:
            s.listen(4)
        return s

    def check(self, cond, what):
        if not cond:
            self.errors.append(what)

    def security_server(self):
        out = []
        for alg, ealg, q in self.server:
            entry = 'ipsec-3gpp'
            if q is not None:
                entry += ';q=%s' % q
            entry += ';prot=esp;mod=trans;spi-c=%d;spi-s=%d;port-c=%d;port-s=%d;alg=%s;ealg=%s' % (
                self.spi_pc, self.spi_ps, self.port_pc, self.port_ps, alg, ealg)
            out.append(entry)
        return ', '.join(out)

    def new_challenge(self, rand, sqn):
        res, ck, ik, _, _ = self.mil.f2345(rand)
        self.challenges.append((rand, res, ck, ik))
        nonce = base64.b64encode(rand + self.mil.autn(rand, sqn, SET1['amf']) + b'srv').decode()
        return nonce

    def reply(self, req, code, reason, extra=()):
        lines = ['SIP/2.0 %d %s' % (code, reason)]
        for name in ('via', 'from', 'to', 'call-id', 'cseq'):
            for v in req.get(name):
                if name == 'to' and code > 100:
                    v += ';tag=net1'
                if name == 'via':
                    v += ';received=' + LOOPBACK
                lines.append('%s: %s' % ({'via': 'Via', 'from': 'From', 'to': 'To', 'call-id': 'Call-ID',
                                          'cseq': 'CSeq'}[name], v))
        lines += list(extra)
        lines.append('Content-Length: 0')
        return ('\r\n'.join(lines) + '\r\n\r\n').encode()

    def check_common(self, req, stage):
        uri = 'sip:' + self.home
        self.check(req.first == 'REGISTER %s SIP/2.0' % uri, stage + ': request line')
        self.check(req.one('from').startswith('<%s>;tag=' % self.impu), stage + ': From')
        self.check(req.one('to') == '<%s>' % self.impu, stage + ': To')
        self.check(req.one('max-forwards') == '70', stage + ': Max-Forwards')
        sup = [s.strip() for s in req.one('supported').split(',')]
        self.check('path' in sup and 'sec-agree' in sup, stage + ': Supported')
        self.check(req.one('require') == 'sec-agree' and req.one('proxy-require') == 'sec-agree', stage + ': Require')
        self.check(req.one('content-length') == '0' and not req.body, stage + ': no body')
        contact = req.one('contact')
        self.check('+g.3gpp.icsi-ref="urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel"' in contact, stage + ': ICSI')
        inst = re.search(r'\+sip\.instance="<([^>]+)>"', contact)
        want = self.instance or r'urn:uuid:[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}'
        self.check(inst is not None and re.fullmatch(want, inst.group(1)) is not None, stage + ': +sip.instance')
        sc = req.one('security-client')
        entries = [e.strip() for e in sc.split(',')]
        algs = set()
        for e in entries:
            p = dict(kv.split('=', 1) for kv in e.split(';')[1:])
            self.check(e.startswith('ipsec-3gpp;') and p.get('prot', 'esp') == 'esp' and p.get('mod', 'trans') == 'trans',
                       stage + ': Security-Client mechanism')
            algs.add((p.get('alg'), p.get('ealg')))
            mine = {k: int(p[k]) for k in ('spi-c', 'spi-s', 'port-c', 'port-s')}
            if self.client is None:
                self.client = mine
            self.check(mine == self.client, stage + ': Security-Client parameters change')
        self.check(algs == {('hmac-sha-1-96', 'aes-cbc'), ('hmac-sha-1-96', 'null'), ('hmac-md5-96', 'aes-cbc'),
                            ('hmac-md5-96', 'null')}, stage + ': Security-Client algorithms')
        return contact

    def check_digest(self, req, stage, password, nc):
        auth = req.one('authorization')
        self.check(auth.startswith('Digest '), stage + ': Digest')
        p = params(auth[7:])
        rand, xres, ck, ik = self.challenges[-1]
        self.check(p.get('username') == self.impi and p.get('realm') == self.home and p.get('uri') == 'sip:' + self.home,
                   stage + ': username, realm, uri')
        self.check(p.get('algorithm') == 'AKAv1-MD5' and p.get('qop') == 'auth' and p.get('nc') == nc,
                   stage + ': algorithm, qop, nc (%s)' % p.get('nc'))
        self.check(p.get('opaque') == OPAQUE and p.get('nonce') == self.nonce, stage + ': opaque, nonce')
        want = digest(self.impi, self.home, password, 'REGISTER', 'sip:' + self.home, self.nonce, nc, p.get('cnonce'), 'auth')
        self.check(p.get('response') == want, stage + ': digest response')
        return p

    def handle(self, req, where, transport, src_port, send):
        cseq = req.one('cseq')
        expires = int(req.one('expires'))
        via = req.one('via')
        contact = None
        if self.mode == 'silent':
            self.seen.append(('ignored', transport, src_port))
            return
        if where == 'unprotected':
            auth = params(req.one('authorization')[7:])
            if expires == 0:
                stage = 'deregister-unprotected'
            elif 'auts' in auth:
                stage = 'resync'
            else:
                stage = 'initial'
            self.seen.append((stage, transport, src_port))
            contact = self.check_common(req, stage)
            self.check(re.fullmatch(r'SIP/2\.0/%s 127\.0\.0\.1:%d;branch=z9hG4bK[0-9a-f]{16};rport'
                                    % (transport.upper(), src_port), via) is not None or transport == 'tcp', stage + ': Via')
            if stage == 'initial':
                self.check(auth == {'username': self.impi, 'realm': self.home, 'uri': 'sip:' + self.home, 'nonce': '',
                                    'response': '', 'algorithm': 'AKAv1-MD5'}, stage + ': Authorization')
                self.check(cseq.endswith(' REGISTER'), stage + ': CSeq')
                if self.mode == '423' and not self.done_423:
                    self.done_423 = True
                    self.check(expires == 600000, stage + ': Expires 600000')
                    return send(self.reply(req, 423, 'Interval Too Brief', ['Min-Expires: 3600']))
                if self.mode == '423':
                    self.check(expires == 3600, stage + ': Expires after 423')
                if self.mode == '513' and transport == 'udp':
                    return send(self.reply(req, 513, 'Message Too Large'))
                if self.mode == 'no-challenge':
                    return send(self.reply(req, 200, 'OK', ['Contact: %s;expires=%d' % (contact.split(';')[0], expires)]))
                if self.mode == 'provisional':
                    send(self.reply(req, 100, 'Trying'))
                self.nonce = self.new_challenge(SET1['rand'], SET1['sqn'])
            elif stage == 'resync':
                self.check_digest(req, stage, b'', '00000001')
                auts = base64.b64decode(auth['auts'])
                sqn_ms = self.mil.sqn_of_auts(self.challenges[-1][0], auts)
                self.check(sqn_ms is not None, stage + ': AUTS MAC-S')
                sqn = ((int.from_bytes(sqn_ms or bytes(6), 'big') + 32) & 0xFFFFFFFFFFFF).to_bytes(6, 'big')
                self.nonce = self.new_challenge(SET2['rand'], sqn)
            else:
                self.check(expires == 0 and contact.endswith(';expires=0'), stage + ': Expires 0')
                return send(self.reply(req, 200, 'OK'))
            return send(self.reply(req, 401, 'Unauthorized', [
                'WWW-Authenticate: Digest realm="%s",nonce="%s",algorithm=AKAv1-MD5,qop="auth,auth-int",opaque="%s"'
                % (self.home, self.nonce, OPAQUE), 'Security-Server: ' + self.security_server()]))
        # protected port
        stage = 'deregister' if expires == 0 else 'protected'
        self.seen.append((stage, transport, src_port))
        contact = self.check_common(req, stage)
        c = self.client or {}
        self.check(src_port == c.get('port-c'), stage + ': sent from the protected client port')
        self.check(re.fullmatch(r'SIP/2\.0/%s 127\.0\.0\.1:%d;branch=z9hG4bK[0-9a-f]{16};rport'
                                % (transport.upper(), c.get('port-s', 0)), via) is not None, stage + ': Via port-s')
        self.check(re.match(r'<sip:[^@>]+@127\.0\.0\.1:%d(;transport=tcp)?>' % c.get('port-s', 0), contact) is not None,
                   stage + ': Contact port-s')
        self.check(req.one('security-verify') == self.security_server(), stage + ': Security-Verify')
        rand, xres, ck, ik = self.challenges[-1]
        if stage == 'protected':
            if self.sas_at_protected is None:
                self.sas_at_protected = xfrm_counts(self.xfrm_log)
            p = self.check_digest(req, stage, xres, '00000001')
            if self.mode == 'forbidden':
                return send(self.reply(req, 403, 'Forbidden'))
            if self.mode == 'hold':
                return None
            if self.mode == 'provisional':
                send(self.reply(req, 100, 'Trying'))
            rspauth = digest(self.impi, self.home, xres, '', 'sip:' + self.home, self.nonce, '00000001', p.get('cnonce'),
                             'auth')
            uri = contact.split(';+sip')[0]
            return send(self.reply(req, 200, 'OK', [
                'Contact: <sip:192.0.2.9:5060>;expires=100, %s;expires=%d' % (uri, expires),
                'P-Associated-URI: <%s>, <tel:+%s>' % (self.impu, PHONE),
                'Path: <sip:pcscf.%s;lr>' % DOMAIN,
                'X-Net-2: odd',
                'Authentication-Info: rspauth="%s",qop=auth,cnonce="%s",nc=00000001' % (rspauth, p.get('cnonce'))]))
        self.check(contact.split('>', 1)[1].endswith(';expires=0'), stage + ': Contact expires=0')
        self.check_digest(req, stage, xres, '00000002')
        return send(self.reply(req, 200, 'OK'))

    def serve_tcp(self, conn, where):
        kind, buf = self.conns[conn]
        data = conn.recv(65536)
        if not data:
            del self.conns[conn]
            conn.close()
            return
        buf += data
        while b'\r\n\r\n' in buf:
            head, _, rest = buf.partition(b'\r\n\r\n')
            m = re.search(rb'(?im)^content-length\s*:\s*(\d+)', head)
            n = int(m.group(1)) if m else 0
            if len(rest) < n:
                break
            raw, buf = head + b'\r\n\r\n' + rest[:n], rest[n:]
            self.handle(Msg(raw), kind, 'tcp', conn.getpeername()[1], lambda b, c=conn: c.sendall(b))
        self.conns[conn] = (kind, buf)

    def run(self):
        try:
            while not self.halt.is_set():
                socks = [self.udp, self.tcp, self.ps, self.ps_tcp, self.pc] + list(self.conns)
                ready, _, _ = select.select(socks, [], [], 0.05)
                for s in ready:
                    if s in (self.tcp, self.ps_tcp):
                        conn, _ = s.accept()
                        self.conns[conn] = ('unprotected' if s is self.tcp else 'protected', b'')
                    elif s in self.conns:
                        self.serve_tcp(s, self.conns[s][0])
                    else:
                        data, peer = s.recvfrom(65536)
                        where = 'unprotected' if s is self.udp else 'protected' if s is self.ps else 'client-port'
                        self.check(where != 'client-port', 'a request on the P-CSCF client port')
                        self.handle(Msg(data), where, 'udp', peer[1], lambda b, s=s, p=peer: s.sendto(b, p))
        except Exception as error:  # reported by the test
            import traceback
            self.error = traceback.format_exc()
            del error

    def stop(self):
        self.halt.set()
        self.join(5)
        for s in [self.udp, self.tcp, self.ps, self.ps_tcp, self.pc] + list(self.conns):
            s.close()


# ------------------------------------------------------------------------------------------------
# The XFRM requests ims-reg's host build writes (one hex line each)

NAMES = {0x10: 'newsa', 0x11: 'delsa', 0x13: 'newpolicy', 0x14: 'delpolicy'}


def selector(b, o=0):
    dport, dmask, sport, smask = struct.unpack_from('>HHHH', b, o + 32)
    family, = struct.unpack_from('<H', b, o + 40)
    ifindex, user = struct.unpack_from('<iI', b, o + 48)
    return dict(dst=socket.inet_ntoa(b[o:o + 4]), src=socket.inet_ntoa(b[o + 16:o + 20]), dport=dport, dmask=dmask,
                sport=sport, smask=smask, family=family, plen_d=b[o + 42], plen_s=b[o + 43], proto=b[o + 44],
                ifindex=ifindex, user=user, rest_zero=b[o + 4:o + 16] == bytes(12) and b[o + 20:o + 32] == bytes(12))


def attrs(b, o):
    out = {}
    while o + 4 <= len(b):
        n, t = struct.unpack_from('<HH', b, o)
        out[t] = b[o + 4:o + n]
        o += (n + 3) & ~3
    return out


def decode(line):
    b = bytes.fromhex(line.split()[1])
    length, kind, flags, seq, pid = struct.unpack_from('<IHHII', b)
    if length != len(b):
        raise AssertionError('netlink length')
    p, d = b[16:], {'type': NAMES.get(kind, kind), 'flags': flags, 'seq': seq}
    if kind == 0x10:
        d['sel'] = selector(p)
        d['dst'] = socket.inet_ntoa(p[56:60])
        d['spi'], = struct.unpack_from('>I', p, 72)
        d['proto'] = p[76]
        d['src'] = socket.inet_ntoa(p[80:84])
        d['lft'] = struct.unpack_from('<8Q', p, 96)
        d['reqid'], = struct.unpack_from('<I', p, 208)
        d['family'], = struct.unpack_from('<H', p, 212)
        d['mode'], d['replay'], d['saflags'] = p[214], p[215], p[216]
        a = attrs(p, 224)
        auth, crypt = a[20], a[2]
        d['auth'] = (auth[:64].rstrip(b'\0').decode(),) + struct.unpack_from('<II', auth, 64) + (auth[72:],)
        d['enc'] = (crypt[:64].rstrip(b'\0').decode(),) + struct.unpack_from('<I', crypt, 64) + (crypt[68:],)
        d['attrs'] = sorted(a)
    elif kind == 0x13:
        d['sel'] = selector(p)
        d['lft'] = struct.unpack_from('<8Q', p, 56)
        d['priority'], d['index'] = struct.unpack_from('<II', p, 152)
        d['dir'], d['action'], d['pflags'], d['share'] = p[160], p[161], p[162], p[163]
        a = attrs(p, 168)
        t = a[5]
        d['attrs'] = sorted(a)
        d['tmpl'] = dict(dst=socket.inet_ntoa(t[0:4]), spi=struct.unpack_from('>I', t, 16)[0], proto=t[20],
                         family=struct.unpack_from('<H', t, 24)[0], src=socket.inet_ntoa(t[28:32]),
                         reqid=struct.unpack_from('<I', t, 44)[0], mode=t[48], share=t[49], optional=t[50],
                         algos=struct.unpack_from('<III', t, 52), size=len(t))
    elif kind == 0x14:
        d['sel'] = selector(p)
        d['index'], = struct.unpack_from('<I', p, 56)
        d['dir'] = p[60]
        d['size'] = len(p)
    elif kind == 0x11:
        d['dst'] = socket.inet_ntoa(p[0:4])
        d['spi'], = struct.unpack_from('>I', p, 16)
        d['family'], = struct.unpack_from('<H', p, 20)
        d['proto'] = p[22]
        d['size'] = len(p)
    return d


def xfrm_read(path):
    if not os.path.exists(path):
        return []
    with open(path) as f:
        return [decode(line) for line in f if line.startswith('NL ')]


def xfrm_counts(path):
    counts = {}
    for d in xfrm_read(path):
        counts[d['type']] = counts.get(d['type'], 0) + 1
    return counts


# ------------------------------------------------------------------------------------------------
# The policy rule and table entry requests (rtnetlink) the host build writes (one hex line each)

RT_NAMES = {24: 'newentry', 25: 'delentry', 32: 'newrule', 33: 'delrule'}


def rtnl_read(path):
    if not os.path.exists(path):
        return []
    out = []
    with open(path) as f:
        for line in f:
            b = bytes.fromhex(line.split()[1])
            length, kind, flags, seq, pid = struct.unpack_from('<IHHII', b)
            if length != len(b):
                raise AssertionError('netlink length')
            out.append({'type': RT_NAMES.get(kind, kind), 'flags': flags, 'hdr': b[16:28], 'attrs': attrs(b[16:], 12)})
    return out
