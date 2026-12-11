<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# ims-probe: one IMS registration attempt

A developer tool, published as is and unsupported. Nothing in Android depends on it. It answers one
question on the phone: with the IMS packet data call up, does the network accept an IMS (VoLTE)
registration from this phone, and if not, where does it stop? It registers once, reports the
outcome, de-registers and removes everything it set up. It does not keep a registration, place
calls or handle any request from the network.

| File | Purpose |
|---|---|
| `ims-reg.c` | The program (C, one file). Static 32-bit ARM build for the phone; `-DIMS_REG_HOST` builds it for a computer |
| `build.sh` | Builds `out/ims-reg` with the NDK (r23c, bionic linked in statically), twice, and checks the two are the same bytes |
| `hosttest/run.sh` | The host test (macOS and Linux) |
| `hosttest/test_ims_reg.py` | The tests: the host build against `hosttest/fake_ims.py` |
| `hosttest/fake_ims.py` | The other side on loopback: the card behind the simulated QMUX device of `tools/modem-sim/hosttest/fake_modem.py`, a DNS server, a P-CSCF |
| `hosttest/milenage.py` | AES-128 and Milenage (TS 35.206) for the simulated card and network, checked against TS 35.208 test sets 1 and 2 |

## On the phone

Root shell, with the IMS packet data call up on its own QMUX device and interface, started by
qmi-query (`tools/modem-sim/qmi-query.c`) with its settings written to their own file, and the
internet interface rmnet0 up (see the limitation below):

```sh
qmi-query data -d /dev/smdcntl1 -a APN -I -f 4 -i rmnet1 -H 600 -o /data/local/modem/qmi-ims.env &
ims-reg -d /dev/smdcntl2 -e /data/local/modem/qmi-ims.env -i rmnet1 -t 60
```

(APN: the carrier's IMS APN. `-I` starts the call on a non-persistent profile that asks the
network for the P-CSCF by PCO, as stock BB10 does, and writes the addresses to the settings file
as `PCSCF4`, `PCSCF6` and `PCSCF_FQDN`; it needs the boot word `q20_modem_allow=ims`. Without
`-I` the call is started by APN name and the network gives no P-CSCF.) The kernel must let UIM authenticate (0x0034) through on
`/dev/smdcntl2`; until it does, the run stops at AKA with `IMSR uim write=failed errno=1` and
`rc=10 refused`. After a run that was killed (SIGKILL), `ims-reg -C -i rmnet1` removes the policy
rule and table entry it left; its SAs and policies expire by themselves (below).

| Option | Meaning | Default |
|---|---|---|
| `-d DEV` | The QMUX device for UIM, `/dev/smdcntlN` only | `/dev/smdcntl2` |
| `-e FILE` | The IMS call's settings file (STATE, IFACE, IPV4, DNS4, MTU; PCSCF4, PCSCF6, PCSCF_FQDN from `qmi-query data -I`), a plain name in `/data/local/modem/` | `/data/local/modem/qmi-data.env` |
| `-i IFACE` | The IMS call's interface; must match the file's IFACE | `rmnet1` |
| `-p IPV4[:PORT]` | The P-CSCF; skips the search below (the PCO addresses too, and the EF_P-CSCF read) | search, port 5060 or from SRV |
| `-T udp\|tcp` | Transport. Without it: UDP, TCP when a request is longer than 1300 bytes (RFC 3261 18.1.1), when DNS offers only TCP or after a 513 | auto |
| `-t S` | The whole run, 5 to 600 s; de-REGISTER and clean-up get a few seconds more | 60 |
| `-x S` | Expires asked for, 60 to 600000 (a 423 is followed once with its Min-Expires) | 600000 |
| `-m FILE` | A file whose first line is the IMEI: `+sip.instance` becomes the IMEI URN. Without it a random UUID URN | UUID |
| `-u` | USIM only: no card status, no ISIM; identity from the IMSI, AKA in the 3G context | ISIM when present |
| `-k` | Keep the registration: no de-REGISTER (the SAs, policies, rule and table entry are still removed) | de-REGISTER |
| `-v` | Add the header field names of every answer | off |
| `-C` | Only remove a policy rule and table entry left by a killed run, then exit (one rule per call: repeat until `rule=absent`) | |

One run, in order:

1. **Identity** from the ISIM: IMPI (EF 6F02), home domain (EF 6F03), first IMPU (EF 6F04, record
   1); also the ISIM service table (EF_IST 6F07, printed as flags only) and the P-CSCF addresses
   (EF_P-CSCF 6F09, TS 31.103 4.2.8: linear fixed, so read record 1, 2, ...; read transparent only
   when the card answers that the structure is wrong). Without an ISIM, or when its files cannot be
   read: the IMPI, temporary IMPU and home domain from the USIM's IMSI (EF 6F07) and network code
   length (EF_AD 6FAD), TS 23.003.
2. **Uplink**: for the length of the run, a policy rule `from <IMS address> lookup 9050 pref 9050`
   and in table 9050 one default entry through the IMS interface (rtnetlink). Android's own rules
   would otherwise send packets from the IMS address out of rmnet0. Sockets are bound to the IMS
   address only, never to an interface (see the limitation).
3. **P-CSCF**, the first that gives one: the P-CSCF the network gave by PCO, from the settings
   file (`PCSCF4`: the first IPv4 address as it is, port 5060; then the `PCSCF_FQDN` names by an A
   question; `PCSCF6` is counted only, as the registration runs over IPv4; with a `PCSCF4` address
   EF_P-CSCF is not read and no DNS server is needed); the EF_P-CSCF entries in record order (an IPv4 entry as
   it is, four octets or dotted text; an FQDN by an A question; IPv6 entries are skipped), port
   5060; the home domain by DNS NAPTR, SRV, A (RFC 3263); the 3GPP default domain
   (`ims.mncXXX.mccYYY.3gppnetwork.org` from the IMSI) when the home domain came from the ISIM and
   differs. DNS goes to the IMS call's DNS servers.
4. **REGISTER** without protection with sec-agree (TS 24.229, TS 33.203, RFC 3329).
5. On **401**: AKA on the card (IMS AKA context on the ISIM, 3G context on the USIM; one sync
   failure answered with `auts`), the digest response with RES as the password (RFC 3310), four
   ESP transport-mode SAs and four policies through XFRM netlink, then REGISTER again, protected,
   from the protected client port to the P-CSCF's protected server port. The SAs are in place
   before this second REGISTER leaves (TS 33.203 7.2).
6. On **200** a de-REGISTER over the same SAs; then everything is removed and closed.

### Limitation: the downlink arrives on rmnet0

The modem sends the IMS call's downlink on DMUX channel 0, so answers from the DNS servers and the
P-CSCF (ESP included) arrive on the rmnet0 interface while the uplink leaves on rmnet1. Linux
delivers them by address, which is why the program never binds a socket to an interface and its
XFRM policies name no interface. So rmnet0 must be up, and a strict reverse-path filter on rmnet0
(`rp_filter` 1) may drop the answers: the `iface` line reports both.

## Output

One item per line, `IMSR <step> key=value ...`, the last line `IMSR RESULT rc=<n> <word>`. A
successful run on the host test:

```
IMSR start timeout_s=60 transport=auto pcscf_given=no usim_only=no keep=no
IMSR env state=up iface=match ipv4=yes dns_servers=2 mtu=1400
IMSR card status=ok apps=2 usim=yes isim=yes
IMSR identity source=isim impu_scheme=sip
IMSR ist bytes=2 pcscf_address=no gba=yes pcscf_local_breakout=no sm_over_ip=no
IMSR pcscf_ef read=absent records=0 fqdn=0 ipv4=0 ipv6=0 other=0
IMSR identity instance=uuid_urn aka_app=isim
IMSR policy outcome=ok pref=9050 table=9050
IMSR sockets bound=ok protected_port_c=59985 protected_port_s=56461
IMSR dns source=home_domain naptr=noerror naptr_records=3 naptr_usable=2 srv=noerror srv_records=2 a=not_asked a_records=1 queries=2 retries=0 ms=1
IMSR pcscf source=home_domain found_by=naptr transport=udp port=57791
IMSR send stage=initial transport=udp protected=no bytes=1246 cseq=1 expires=600000
IMSR answer stage=initial status=401 word=unauthorized ms=1 retransmits=0 provisional=0
IMSR challenge www_authenticate=1 algorithm=akav1-md5 qop=auth nonce_bytes=35 server_data=yes opaque=yes realm=home_domain
IMSR secagree server_offers=1 chosen=ipsec-3gpp alg=hmac-sha-1-96 ealg=aes-cbc server_port_c=54852 server_port_s=52353
IMSR aka app=isim context=ims outcome=ok res_bytes=8 ms=0
IMSR xfrm outcome=ok states=4 policies=4 mode=transport auth=hmac-sha-1-96 enc=aes-cbc ms=0
IMSR send stage=protected transport=tcp tcp_because=size protected=yes bytes=1531 cseq=2 expires=600000
IMSR answer stage=protected status=200 word=ok ms=1 retransmits=0 provisional=0
IMSR registered expires=600000 expires_from=contact contacts=2 associated_uris=2 rspauth=ok
IMSR send stage=deregister transport=tcp protected=yes bytes=1536 cseq=3 expires=0
IMSR answer stage=deregister status=200 word=ok ms=0 retransmits=0 provisional=0
IMSR deregister outcome=ok
IMSR cleanup states_removed=4 policies_removed=4 remove_errors=0
IMSR policy_cleanup rule=removed table_entry=removed
IMSR uim release=ok other_packets=9
IMSR counts sip_ignored=0 dns_queries=2 total_ms=3 registered=yes deregistered=yes kept=no
IMSR RESULT rc=0 registered
```

On the phone a line follows `env`: `IMSR iface present=yes rp_filter=N downlink_iface=rmnet0
downlink_up=yes downlink_rp_filter=N all_rp_filter=N`. The `pcscf` line says where the P-CSCF came
from (`pco` or `isim_ef` with `entry=ipv4|fqdn`, `home_domain`, `default_domain`, `option`;
`none` when nothing gave one), each DNS attempt has its own `dns` line with its `source`. When the
settings file has P-CSCF lines that are not empty, `IMSR pco pcscf4=N pcscf6=N fqdn=N ipv6=none|not_used`
gives their counts, never the addresses.

Never printed or written anywhere: the IMSI, IMPI, IMPU, home domain, phone numbers, DNS names, IP
addresses (also those of EF_P-CSCF and the PCO), the card's AIDs, RAND, AUTN, RES, CK, IK, AUTS, nonces and
digest values, SPIs, the instance ID, the IMEI, reason phrases and message bodies. Every printed
value is a word from the source or a number of at most six digits (a longer one prints as `#`).
With `-v`, header field names are printed only when made of letters and `-` (anything else prints
as `other`).

| rc | Word | Meaning |
|---|---|---|
| 0 | `registered` | 200 to the protected REGISTER (or to the first one, with `challenge=none`); `-C`: `cleaned` |
| 2 | `usage` | Bad arguments |
| 3 | `setup_failed` | Settings file, interface, sockets, the QMUX device, or the rule or table entry (`policy` line; `errno=17` on the table entry: left by a killed run, use `-C`) |
| 4 | `uim_failed` | No identity, or the card did not answer |
| 5 | `dns_failed` | No P-CSCF from the PCO, EF_P-CSCF, the home domain or the default domain |
| 6 | `no_answer` | No final answer in time (RFC 3261 timer F, or `-t`) |
| 7 | `rejected` | A final answer other than 401 and 200 (its `status` is on the `answer` line) |
| 8 | `aka_failed` | MAC failure, a second sync failure, or an answer of the card that cannot be used |
| 9 | `xfrm_failed` | An SA or policy could not be added (`errno` on the `xfrm` line) |
| 10 | `refused` | A message not on the allow-list (never sent), or the kernel refused it (EPERM) |
| 11 | `interrupted` | SIGINT, SIGTERM, SIGHUP or SIGQUIT |
| 12 | `protocol_error` | No AKAv1-MD5 challenge or no usable Security-Server in the 401 |

## What it changes

- **Modem**: the only messages it writes to the QMUX device are those of the allow-list in the
  source: CTL get client ID (UIM only) and release client ID (its own), UIM get card status, UIM
  read transparent, UIM read record (EF_IMPU and EF_P-CSCF, both linear fixed in TS 31.103) and UIM
  authenticate. Nothing writes to the card or changes the modem; authenticate moves the card's
  sequence number, as every AKA does. Card status is needed for the ISIM's AID. `-u` leaves out
  card status and read record.
- **Kernel, rtnetlink**: one IPv4 rule (preference 9050, source the IMS address /32, table 9050)
  and one default entry in table 9050 (protocol static, scope link, through the IMS interface),
  added with CREATE|EXCL (an entry already there stops the run: nothing is replaced) and removed at
  the end by preference, source and table, and by table and interface.
- **Kernel, XFRM**: four SAs (ESP, transport mode, SPIs: its own two from Security-Client, the
  P-CSCF's two from Security-Server) and four policies (selectors: the IMS address, the P-CSCF
  address and one pair of protected ports each, any interface). Adding refuses to replace (EEXIST
  stops the run); removing goes by SPI and by selector, so nothing else is touched. Each SA and
  policy also has a hard lifetime of `-t` plus 300 s, so a killed run leaves nothing for long.
- **Network**: a registration of at most the run's length, unless `-k`.

| SA | From | To | SPI |
|---|---|---|---|
| out | UE port-c | P-CSCF port-s | P-CSCF spi-s |
| out | UE port-s | P-CSCF port-c | P-CSCF spi-c |
| in | P-CSCF port-s | UE port-c | UE spi-c |
| in | P-CSCF port-c | UE port-s | UE spi-s |

Keys (TS 33.203 Annex H): hmac-md5-96 IK, hmac-sha-1-96 IK followed by 32 zero bits, aes-cbc CK,
null no key (`ecb(cipher_null)`).

## Build and host test

```sh
tools/ims-probe/build.sh              # out/ims-reg, .sha256, .uue (needs local/android-ndk-r23c)
sh tools/ims-probe/hosttest/run.sh    # no phone; macOS or Linux, python3, cc
```

The ARM build checks the program's XFRM and rtnetlink message layouts and numbers against the
NDK's `<linux/xfrm.h>`, `<linux/rtnetlink.h>` and `<linux/fib_rules.h>` at compile time. The host
build writes each XFRM and rtnetlink request as hex to a file instead of sending it, and the tests
decode them and compare keys, SPIs, ports, selectors, templates, the rule and the table entry
with the values expected for the Milenage test vectors.

The ARM program cannot be started under qemu on an arm64 Docker host: bionic's 32-bit start-up
sets the PER_LINUX32 personality, which an arm64 kernel without 32-bit support refuses. A 32-bit
ARM kernel, as on the phone, accepts it (every 32-bit Android process does this).

## Not covered

IPv6 (the IMS call is IPv4 here; IPv6 EF_P-CSCF entries and PCO addresses are skipped),
P-Access-Network-Info, the reg event subscription, AKAv2-MD5, TLS, re-registration, and answering
requests from the network (they are counted as `sip_ignored`). The UIM authenticate layout (target
TLV 0x01; TLV 0x02 = context, 16-bit length, data) follows the public QMI UIM definitions; libqmi
does not model this message.
