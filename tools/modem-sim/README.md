<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# modem-sim: SIM, network and modem status checks

Developer tools for issue #42 (modem), published as is and unsupported. Nothing in the handoff
or in Android depends on them. They answer, with a SIM in the phone: what does stock BB10 see
(SIM, registration, signal, operator, mobile data), and does the modem still answer status
questions after the handoff, on the control channel BB10 used?

| File | Purpose |
|---|---|
| `bb10-sim-status.sh` | Runs on BB10 as root. Reads the PPS status objects of BB10's radio stack and prints state words and small numbers only. Read-only |
| `qmi-query.c` | A static ARM Linux program (no C library) for the root shell of the test kernel. `channels` reads the state of the QMUX control channels in shared memory, read-only. `query` sends fixed status questions to the modem and prints the answers, masked; `data` binds to or starts a data call; `mode` and `radio` change the mode preference or the operating mode until the modem's next start; `watch` follows the system information. **Every command but `channels` writes to a modem channel: run it only with the maintainer's approval** |
| `build.sh` | Builds `out/qmi-query` (NDK r23c, twice, compared byte for byte) and `out/qmi-query.uue` |
| `modem-data.sh` | Android root shell: runs `qmi-query data` in the background, shows its state, a netd stop-gap network and a ping test |
| `serial-query.py` | Copies `qmi-query` to the test shell over the USB serial port, checks it, runs `channels`, and runs a `query` line only when given with `--approved` |
| `hosttest/` | Host test: a simulated modem, a made-up PPS tree, static checks |

## Identifiers

Both tools print no identifier of a phone, a SIM or a person: no IMEI, IMSI, ICCID, MSISDN,
MEID or ESN, no serial number, no cell, area or position, no address, no operator name from the
modem, no SMS. Every printed value is a word or a number of at most six digits.

- `bb10-sim-status.sh` prints `SIMSTAT <object> <attribute>=<value>`. A value is printed when
  it is a number of at most six digits (sign and three decimals allowed), `true`/`false`, or a
  word of at most 32 characters (a letter, then letters, digits, space and `_ . + / -`) with no
  run of seven digits and no run of eight hexadecimal characters; otherwise `#`. An attribute
  whose name says identifier, number, address, location or secret (the list is in the script's
  header) always prints `#`. JSON values are split into their `"key":value` pairs under the same
  rules. Raw objects are never printed.
- `qmi-query` prints no free text from the modem except APN and profile names that are plain
  words (else `#`). Enumerations print as words of the program, numbers above 999999 print as `#`,
  addresses never, not even in part (only `set` or `none`, and prefix lengths), user names and passwords only as `set` or
  `empty`; the operator name, cell and area codes, the SIM application identifier and the version
  addendum are not decoded at all, and packets that are
  not the expected answer (indications for the clients BB10 had) print only their service,
  client, message number and length.

Raw output is still to be read before it is shared.

## bb10-sim-status.sh

```sh
"$BB2DROID_SSH" 'sh -s check' < tools/modem-sim/bb10-sim-status.sh     # objects present, awk self-test
"$BB2DROID_SSH" 'sh -s' < tools/modem-sim/bb10-sim-status.sh           # read every object once
"$BB2DROID_SSH" 'sh -s watch 6 10' < tools/modem-sim/bb10-sim-status.sh  # six reads, 10 s apart
"$BB2DROID_SSH" 'sh -s list' < tools/modem-sim/bb10-sim-status.sh      # object names in the radio folders
"$BB2DROID_SSH" 'sh -s object services/cellular/sms/status' < tools/modem-sim/bb10-sim-status.sh
```

POSIX sh for BB10's ksh; it uses `echo`, `cat`, `ls`, `awk` and `sleep` only and writes nothing.
The objects and their publishers are those of the radio file system's PPS configuration
(`/radio/etc/pps.conf`):

| Object under `/pps` | Publisher | Expected content |
|---|---|---|
| `services/cellular/radioctrl/status_public`, `status_private`, `status_cell_public`, `status_cell_private` | `cellular-control` | power (`radio_off_sim_off`, `radio_off_sim_on`, `radio_on_sim_on`), network technology and service, serving network (MCC, MNC), signal bars and RSSI, roaming, network name, data connection, cell search |
| `services/cellular/uicc/card0/status_public`, `status_private`, `status_ons` | `cellular-services` | SIM card and application state, PIN state, operator name display |
| `services/cellular/sms/status` | `cellular-services` | SMS service state |
| `services/cds/cnice/status` | `cellular-control` | mobile data: service status, roaming, connections |
| `services/radioctrl/modem0/status_private`, `services/radioctrl/modem0/ssr/ssr_status`, `system/modem/controlStatus` | radio control, restart monitor | modem state and restarts |
| `services/ims/status_public` | `ims_rrm` | IMS state |
| `services/cellular-voice-service/status_private`, `services/cellular/audio/status` | voice service | call and call-audio state |
| `services/cellular/engineering/status_common`, `status_eutra`, `status_utra`, `status_geran` | `cellular-services` | engineering-screen values (cell identities are masked) |

Control objects are never read. `object` accepts only paths under the folders above.

## qmi-query

The test kernel registers no SMD driver, and the handoff leaves BB10's ten QMUX control
channels (`DATA5_CNTL` to `DATA9_CNTL`, `DATA12_CNTL` to `DATA16_CNTL`; BB10 calls them `rmnet0`
to `rmnet9`) open on both sides, BB10's side frozen. `qmi-query` reaches them from user space:
it maps shared memory (`0x80000000`, 2 MiB) through `/dev/mem`, which only the test kernel
(`q20_android_test_defconfig`) has, finds the channel in the SMD channel table (item 13), and
reads and writes its two half-channel headers (item 14 + n) and FIFO (item 338 + n) as Linux
3.4's `smd.c` does: SMD packets with a 20-byte header, `fHEAD`/`fTAIL` flags, and the modem's
SMD interrupt raised by writing `1 << 3` to the APCS IPC register `0x02011008`
(`devices-8960.c`). On the channel it speaks QMUX (the `0x01` interface byte, the five-byte
QMUX header) and QMI.

```
qmi-query channels
qmi-query query [-c DATAn_CNTL | -d /dev/smdcntlN] [-t ms] [ITEM...]
```

| Item | QMI request | Printed |
|---|---|---|
| `version` | CTL get version info (0x0021) | each service the port offers, with its major and minor version |
| `opmode` | DMS get operating mode (0x002D) | online, low power, offline...; offline reason; hardware restriction |
| `caps` | DMS get device capabilities (0x0020) | maximum rates in kbit/s, CS/PS capability, SIM support, radio interfaces |
| `serving` | NAS get serving system (0x0024) | registration, CS and PS attach, 3GPP or 3GPP2, radio interfaces, roaming, data capabilities, MCC and MNC; the list of the other TLVs (type and length only) |
| `signal` | NAS get signal strength (0x0020) | dBm and radio interface; LTE RSRQ, SNR, RSRP |
| `syssel` | NAS get system selection preference (0x0034) | mode preference (GSM, UMTS, LTE, ...), network selection, service domain preference; the other small TLVs as hex |
| `sysinfo` | NAS get system information (0x004D) | per GSM, WCDMA and LTE: service status, domain, capability, roaming, forbidden, registration reject domain and cause, the network code (MCC and MNC digits); the location fields are never read |
| `siginfo` | NAS get signal information (0x004F) | GSM RSSI; WCDMA RSSI and Ec/Io; LTE RSSI, RSRQ, RSRP, SNR |
| `card` | UIM get card status (0x002F) | slots, card state, UPIN state and retries, per application: type, state, personalisation state, PIN1/PIN2 state, PIN1/PUK1 retries |
| `pkt` | WDS get packet service status (0x0022) | the call on this port: disconnected, connected, ... |
| `bearer` | WDS get current data bearer (0x0044) | 3GPP or 3GPP2, RAT mask |
| `runtime` | WDS get runtime settings (0x002D) | profile, PDP type, APN, authentication, IP family, IPv4 as `set` and prefix, gateway set or not, DNS as `set`, IPv6 first 16 bits and prefix, MTU; user name and password only as `set`/`empty` |
| `profiles` | WDS profile list (0x002A), settings of each (0x002B), default profile number (0x0049) | per 3GPP profile: index, name, PDP type, APN, authentication, user name/password `set`/`empty` |
| `dataformat` | WDA get data format (0x0021) | link protocol (`802.3`, `raw_ip`), QoS header, aggregation |

Default: all items, channel `DATA5_CNTL`, 3000 ms per answer (`-t` 200 to 10000). APN and profile
names print only when they are plain words (letters, digits, `.`, `_`, `-`, at most 40 characters,
no run of seven digits), else `#`. `-d /dev/smdcntlN` uses the kernel's QMUX device
(`CONFIG_Q20_MODEM`, boot word `q20_modem=cntl`: one QMUX message per `write` and per `read`)
instead of shared memory. When `/proc/q20_modem` or any `/dev/smdcntlN` exists (checked with
`access()`, never opened), the kernel owns the channels: `/dev/mem` is refused (`channels`, `query`
and `data` with `-c` end with rc 8 `kernel_owns_channel`) and `/dev/smdcntl0` is the default
(`QMIQ port transport=device reason=kernel_owns_channel`).

### data

```
qmi-query data [-c DATAn_CNTL | -d /dev/smdcntlN] (-p N | -a APN [-I]) [-f 4|6] [-i IFACE] [-o ENV]
               [-l auto|keep|ip|ethernet] [-s] [-H seconds] [-P seconds] [-t ms]
```

`-I` (IMS profile, with `-a` only) gets the P-CSCF the way stock BB10 does, without writing the
modem's settings. It needs the kernel's boot word `q20_modem_allow=ims` (patch 0134), which lets
these profile messages through only for a profile the same open device created. Before anything
is changed it reads the profile list and each profile's APN (read only) and stops with rc 8
`apn_in_stored_profile` when a profile already has the APN of `-a` (the modem does not say
whether a profile is persistent, so each one counts as stored; a profile a killed run left counts
too, until the modem's next start), with rc 8 `call_already_up` when a call is up on the port,
and with rc 10 `profiles_unreadable` when the list or a profile cannot be read. Otherwise it
creates a 3GPP profile with persistent = 0 (WDS create profile; the modem drops it at its next
start), sets in it the APN, the PDP type (`-f 4` IPv4, `-f 6` IPv6, none IPv4v6), the P-CSCF
address request via PCO and the IM CN flag (WDS modify profile), and starts the call with that
profile's index. Once the call is up the P-CSCF addresses the network gave go to `ENV` only:
`PCSCF4`, `PCSCF6` and `PCSCF_FQDN`, comma-separated lists (maybe empty; a domain name only when
it is letters, digits, `.` and `-`); the output shows their counts (`pcscf4=`, `pcscf6=`,
`pcscf_names=` of the `runtime` line). At the end the call is stopped and the profile deleted
(WDS delete profile). The three profile messages are on qmi-query's allow-list only in this mode.

Binds to the data call already up on the port (BB10's), or starts one on the profile (`-p`, or the
3GPP profile whose APN is `-a`); writes the call's settings to `ENV` (a plain name in
`/data/local/modem/`, default `/data/local/modem/qmi-data.env`; written through a temporary copy that
is removed first and created new, never through a link, mode 0640: `STATE`, `PORT`, `IFACE`, `MODE` bound/started, `PROFILE`, `APN`,
`FAMILY`, `MTU`, `IPV4`, `PREFIX4`, `GATEWAY4`, `DNS4`, `IPV6`, `PREFIX6`, `GATEWAY6`, `DNS6`; real
addresses, they stay on the phone); with `-i` sets up the interface (link protocol and QoS header
from the WDA data format with `-l auto`, address, netmask, MTU, up); polls the packet status every
`-P` s (10) and starts a call when none is up (after a failure or a "no effect" answer, the next
try waits 5 s, doubling to 60 s); ends on `ENV.stop` or after `-H` s, stopping only a
call it started. `-s` sends CTL sync first (releases every client of the port, so BB10's call
drops). The messages that change the call (CTL sync, WDS start, stop, set IP family) are accepted
only by `data`. `modem-data.sh` runs it on the Android root shell (`install SHA256 [FILE]`: the program
copied into `/data/local/modem-bin`, root 0700, only if the copy's SHA-256 is the one given;
`start [--stop-rild] OPTIONS`: `data`'s options, `-a APN` (the carrier's) or `-p N` required, no default; the installed copy only, after the same check, with `-d /dev/smdcntl0` when the
node exists, refused while the device is busy (rild) unless `--stop-rild`; the settings folder root's,
2750, group the Android-side app's; `status` without any address, `netd-up`, `netd-down`, `ping`,
`stop`). Output lines
start with `QMIQ`; the last is `QMIQ RESULT rc=<n> <word>`:

| rc | Word | Meaning |
|---|---|---|
| 0 | `ok` | every answer decoded |
| 2 | `usage` | wrong arguments (nothing opened) |
| 3 | `open_failed` | `/dev/mem` missing or not mappable (not the test kernel) |
| 4 | `smem_not_recognised`, `channel_not_found`, `channel_not_as_expected`, `channel_not_packet` | shared memory or the channel table is not as expected; nothing written |
| 5 | `channel_not_open` | one half of the channel is not `opened`; nothing written |
| 6 | `desync`, `desync_before_first_question`, `indexes_out_of_range` | the modem's half holds something that is not a packet; no question sent |
| 7 | `no_answer` | the modem did not answer in time |
| 8 | `refused`, `kernel_owns_channel`, `apn_in_stored_profile`, `call_already_up` | a message not on the allow-list (only reachable in the host build's test); `/dev/mem` while the kernel owns the channels, or no `/dev/smdcntl0` then; `data -I`: a profile has the APN, or a call is up on the port (nothing changed) |
| 9 | `no_room` | the FIFO toward the modem is full |
| 10 | `qmi_failure`, `profiles_unreadable`, `ims_profile_failed` | an answer carried a QMI error (printed as `result=failure error=<n>`) or could not be decoded; `data -I`: the profiles could not be read (nothing changed), or the profile could not be created or set up (one created is deleted again) |

### mode, radio, watch

```
qmi-query mode [-c DATAn_CNTL | -d /dev/smdcntlN] lte|auto
qmi-query radio [-c DATAn_CNTL | -d /dev/smdcntlN] lpm|online
qmi-query watch [-c DATAn_CNTL | -d /dev/smdcntlN] [-n N] [-i ms]
```

For radio tests, for example whether the network gives LTE and why it refuses it. `mode` sends
NAS set system selection preference with the mode preference alone (`lte`: LTE only; `auto`: GSM,
UMTS and LTE) and the change duration "until the next power cycle", then prints the preference it
reads back (a `syssel` line). `radio` sends DMS set operating mode, low power (`lpm`, airplane
mode) or `online`, then prints the operating mode it reads back. Through the kernel's device both
need the boot word `q20_modem_allow=mode`; the kernel refuses them otherwise. Neither changes
anything that survives a modem restart: the modem writes neither setting to its own settings.
`watch` asks NAS get system information every `-i` ms (100 to 5000, default 200), `-n` times (1 to
600, default 150), and prints a technology's `sysinfo` line, after a `watch ms=` line with the time,
whenever it changed: service, domain, reject cause and network code, as the registration goes on.

### What `query` writes

Only these, and only after the checks of rc 3 to 6 passed:

- in the channel's FIFO item, its own packets, in the half the application processor writes;
- in the channel item, the head index and `fHEAD` of the application processor's half; after
  reading a packet, the tail index of the modem's half and `fTAIL` of the application
  processor's half (reading consumes what was read);
- the value `1 << 3` to `0x02011008` (the modem's SMD interrupt; bit 3 only).

Before the first question it reads and discards, without printing, the packets already waiting
in the modem's half (indications that were meant for BB10). Then it sends, in order, only
messages of the allow-list: CTL get version info, CTL get client ID (one per service used), the
item questions, and CTL release client ID for every client it got. No message that changes the
modem, its settings, the SIM or the network is in the list; `qmi_send()` refuses anything else.
It never touches another channel, SMSM, the SMEM heap or a lock, the modem's partitions or its
calibration. `channels` maps shared memory read-only and never maps the IPC register.

Risks, for the approval: a write to shared memory the modem shares. A malformed packet could
upset the modem's QMUX on that port; the program sends only fixed, well-formed frames, checked
against the simulated modem. If the modem were to crash, it stays down until the next BB10
start (no storage is written; BB10 restarts the modem at boot). The client IDs BB10 had stay
allocated in the modem; the program allocates and frees its own.

### Building and copying

```sh
bash tools/modem-sim/build.sh                      # out/qmi-query, out/qmi-query.sha256, out/qmi-query.uue
python3 -I tools/modem-sim/serial-query.py         # copy, check, run "channels" (read-only)
python3 -I tools/modem-sim/serial-query.py --approved 'query' --then-reboot    # only when approved
```

`serial-query.py` needs the test shell on the USB serial port (`/dev/cu.usbmodemQ20TEST1` by
default): the test kernel started without an Android ramdisk and with `q20init.halt` on its
command line, as in the device checklist of [`tools/modem-probe`](../modem-probe/README.md). It
copies `out/qmi-query.uue` into `/tmp`, decodes it with busybox `uudecode` (the test busybox has
no `base64`), compares `sha256sum`, runs `channels`, and runs the `--approved` line only if it is
a `query` of the grammar above. By hand, the same is: paste the `.uue` file into
`cat > /tmp/qmi-query.uue`, then `uudecode -o /tmp/qmi-query /tmp/qmi-query.uue && chmod 755
/tmp/qmi-query && sha256sum /tmp/qmi-query`.

## Test

```sh
sh tools/modem-sim/hosttest/run.sh              # no phone, no Docker; about ten seconds
sh tools/modem-sim/hosttest/run.sh --busybox    # also the phone's busybox and the ARM program, in Docker
```

The host build of `qmi-query.c` (`-DQMI_QUERY_HOST`, files in place of `/dev/mem`) runs against
`hosttest/fake_modem.py`, which lays out shared memory as `smd.c` expects and plays the modem's
side: answers, indications for other clients, values shaped like identifiers planted where the
program must not print them, stale packets, a FIFO that wraps, failures, silence, a closed
channel, garbage in the FIFO. The tests check the requests the modem received and their order,
that every client ID is given back, that no byte outside the channel's own fields changed, that
`channels` and every refusal changed nothing, and that no seven-digit run reaches the output.
`bb10-sim-status.sh` runs under sh, ksh and dash against a made-up PPS tree.

Limits: the simulated modem follows `smd.c` and the public QMI message layouts, not the phone.
