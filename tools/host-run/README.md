<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Host-side handoff scripts

Developer tools, published as they are and not supported. They drive a handoff from a computer
over SSH and read the serial console, which is how the port was brought up before the on-phone
boot chooser existed. Nothing here is needed to run Android on the phone: the everyday path is
the boot chooser (`bb10/boot-chooser`, `bb10/boot-chooser-app`). Use these when you change the
loader, the payload or the kernel and want to see each step, or when you port to another BB10
phone.

The scripts were written on macOS (`/dev/cu.usbmodem*`, `md5 -q`, Docker Desktop). All of them
source `common.sh`, change to the repository root, and take relative paths from there.

## What you must supply

- **Root SSH to BB10.** Set `BB2DROID_SSH` to a program of your own that runs its first
  argument as a root shell command on the phone and forwards standard input
  (`"$BB2DROID_SSH" 'sh -s' < script`). There is no default and the repository ships no keys.
  The loader's upload scripts in `bb10/loader` call the same helper `BB2DROID_SSH` and the boot
  chooser's installers `BB2DROID_SSH`; the scripts here accept any of the three names and pass
  the helper on under all of them.
- The BB10-side tools already on the phone in `/var/rootdata/bb2droid` (`handoff-loader`, `pmem-object`,
  `tzwdt-state`, `physmem-read`), built from `bb10/`.
- A kernel build (`kernel/msm8960/out/…`), boot parameters (`devices/classic/boot/development.json`:
  the serial scripts here use the USB root shell that only this configuration opens, so the phone is
  an open development device while it runs) and, for Android, a ramdisk (`android/ramdisk`).
- The USB cable. The serial watcher is `tools/serial/usb-long-watch.py`.

## Scripts

| Script | What it does |
|---|---|
| `common.sh` | Paths, `nap`, `need_ssh`, `wait_ssh`, `filter_log` |
| `handoff.sh` | BB10 → Linux/Android: fresh trusted copies of the tools, loader self-tests, preserved-memory reservations, boot bundle, upload, wait until the TrustZone watchdog has just been serviced, dry run, panel check (asks for a key press when the screen is off, and stops if it stays off), PMIC watchdog off, handoff. Pass the kernel in `KOUT` |
| `watch.sh` | Serial watcher for the Android root shell, with a keepalive (`:` after 20 s without a send); waits for the port, so it also catches handoffs started from the boot chooser app, and reopens the port when the phone stops answering (below) |
| `serial-cmd.sh` | Run a script or one command on the Android root shell and print its output (sent as base64 in 900-character lines; longer lines broke the phone's shell). Exits with 1 and says why when no answer comes within the timeout |
| `serial-push.sh` | Copy a file to the phone over the serial shell (about 1 KB/s, md5 checked) |
| `ramconsole.sh` | After Linux has stopped and BB10 is back, read and decode the Linux RAM console from preserved memory |
| `filter-log.sh` | Apply the log filter to a file or to standard input |

## A stalled port

On a Mac the USB serial port can stop delivering what the phone sends while it stays open and
reports no error. This was seen twice: the watcher logged the commands it sent (`>>>` lines) but
no echo came back for minutes, Android itself was fine, and a fresh open of the port brought
everything back at once. The capture after the fresh open showed that nothing had been lost on
the phone: the echo of the first unanswered line came first, and every line sent into the stalled
port, keepalives included, was then run in order. So the phone-to-Mac direction had stopped and
the Mac-to-phone direction had not. The watcher only ever reopened the port after an error, and
there was none.

The watcher (`tools/serial/usb-long-watch.py`) now checks for this. The phone's shell echoes every
line, so when something was sent (a command, the status command or the keepalive) and nothing at
all has been read for 30 seconds, it logs a line `STALL: nothing read for …`, closes the port,
waits until a `/dev/cu.usbmodem*` node exists, opens it again and goes on. Set
`BB2DROID_SERIAL_STALL` before `watch.sh` to change the 30 seconds (0 switches the check off).
While the phone stays silent, each further reopen waits twice as long as the one before, up to
10 minutes; any input resets that.

Nothing is sent twice. A line sent into a stalled port has reached the phone and runs after the
reopen, so sending it again would run it twice (and an `echo -n … >>` line of an upload would
corrupt the file). A line still waiting in `cmd.txt` is sent after the reopen. The first line after
every open starts with ^U, which makes the phone's shell drop a line that a closed port left half
sent.

`serial-cmd.sh` gives up after its timeout (default 120 s), but when the watcher reopens the port
while it waits, the timeout starts again once, since the answer normally arrives right after the
reopen. Without an answer it exits with 1 and says which case it is:

- `the watcher reconnected`: the port was reopened, still nothing came. The command may have run,
  in part or in full; check (for example `serial-cmd.sh -c 'echo ALIVE'`) before running it again.
- the watcher closed a stalled port and has not opened it again yet: no device node, or the port
  is busy.
- `the watcher did not reconnect, and the phone was answering`: the command is probably still
  running; its output will show in `watch.out`.
- `the watcher did not reconnect, and nothing came from the phone`: the stall check has not fired
  (yet), or the watcher is not running.
- the watcher has ended.

`serial-cmd.sh` and `serial-push.sh` also stop with a message, instead of waiting forever, when
the watcher does not take a line from `cmd.txt` within the timeout. They put each line there in
one step, so the watcher never reads a line half written.

Other reasons for a reopen, each with its own log line: the device node disappeared (`PORT GONE`),
another device now has its name (`PORT REPLACED`), or it reports end of file (`PORT HANGUP`). The
watcher opens the port for exclusive use, so a second watcher started by mistake gets "Resource
busy" instead of taking part of the phone's output. `tools/serial/hosttest/test_watch.py` tests
all of this against a fake phone on a pseudo-terminal (`tools/ci/run.sh host-tests` runs it).

## Captured logs are filtered

The serial console and the RAM console show key, touch and trackpad events, so a capture can
contain a typed password, and it shows MAC and IP addresses, Wi-Fi names and account names.
`filter_log` in `common.sh` masks the addresses and drops those lines. Every script that writes
a log outside the state folder passes it through the filter:

- `watch.sh` and `handoff.sh` let the watcher write a raw capture into the state folder and
  produce the log you named, filtered, when the watcher ends; the raw file is then removed.
- `ramconsole.sh` filters before writing and removes its raw read.
- `serial-cmd.sh` filters its output.

The state folder (`tools/host-run/out/state`, or `BB2DROID_HOST_DIR`) holds the live `watch.out` and
any raw capture of a watcher that is still running or was killed hard. It is unfiltered: do not
copy from it, and delete it when you are done. Run `filter-log.sh` on anything you captured by
other means before you share it. The filter is a pattern list, not a guarantee; read a log
before you publish it.

## Loader checksum

The phone-side `prep` step makes a runnable copy of the uploaded loader only if its `cksum`
matches the value it is given, so a damaged or stale upload is refused. `handoff.sh` computes
that value from `bb10/loader/out/handoff-loader`; set `BB2DROID_LOADER_CKSUM=<value>:<size>` to name a different
build.

## Safety

`handoff.sh` stops BB10 without a clean shutdown. None of the scripts writes to the microSD card
or to the phone's internal storage outside `/var/rootdata/bb2droid`. The card is written by the
installer only (`installer/bb2droid install`, see [`installer/README.md`](../../installer/README.md)).
