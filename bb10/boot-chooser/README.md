<!--
SPDX-License-Identifier: Apache-2.0
Copyright The bb2droid Authors
-->

# Boot chooser

The BB10-side service that decides, each time BB10 has booted, whether the phone stays on BB10 or is handed over to
Android. It shows a chooser (a BB10 system dialog with a default and a countdown), and when Android is chosen it runs
the handoff procedure on the phone itself: it verifies the tools and the boot bundle, runs the loader's self-tests,
reserves the preserved memory, waits for the TrustZone watchdog to be petted, exports the watchdog state, does a dry
run, pauses the PMIC watchdog and starts the loader. It also serves the [boot chooser app](../boot-chooser-app/), which
sends requests and shows progress.

Until the setting `armed=1` is made, every run is a rehearsal: all steps up to the launch, then everything is undone
and BB10 stays on.

## Files

| File | On the phone | Purpose |
|---|---|---|
| `boot-chooser.sh` | `/var/addons/bb2droid/data/boot-chooser.sh` | The chooser. `boot` (flow at boot), `serve` (request loop for the app), `hook-confirm` (the autostart hook's failsafe), and commands used by hand (`status`, `probe`, `dialog-test`, `wait-test`, `toast-test`, `wake-test`, `set`, `disable`, `enable`, `serve-restart`, `cancel`, `reset`, `ok`, `log`, `go`) |
| `sha256-file.c`, `build.sh` | `data/sha256-file` | SHA-256 tool (QNX has no `sha256sum`); used to verify tools, bundle and card marker tokens |
| `start.sh` | `/var/addons/bb2droid/init/start.sh` | Run as root at every boot by AutoRoot's `btool`. Checks folder permissions, starts `hook-confirm` detached, then, unless the off file is there, `serve` and `boot`; exits |
| `settings.example` | `/var/addons/bb2droid/state/settings` | Settings. Copied only at the first installation (`armed=0`) |
| `device-install.sh` | (standard input) | Phone side of the installation: `install`, `app`, `app-remove`, `check` |
| `device-remove.sh` | (standard input) | Removal; with the argument `all` the state is deleted too |
| `install.sh` | host | Local checks, upload to `stage/`, then `device-install.sh install` |
| `host-test.sh`, `hosttest/` | host (Docker) | Tests that need no phone |

## How it fits the handoff

1. `btool` runs `start.sh` at the end of the BB10 boot chain. Unless the add-on folders are `0700` root, nothing
   happens. `start.sh` first starts `hook-confirm`: if BB10 is still running ten minutes later, this start was a
   healthy one for the [autostart hook](../autostart-hook/)'s failsafe, and its start count is deleted. That runs
   also when the chooser is turned off: it is about BB10 and the boot chain, not about Android.
2. `boot` judges the previous attempt (the `attempt` record and the card marker `B2DOK.TXT`), reads the card marker
   `B2DNEXT.TXT`, and waits while the phone is locked. If the lock state is unknown it never proceeds automatically.
3. Preflight: sha256 of the tools and the bundle against `data/sums`, trust registration, the SD card's disk
   signature, battery level. Then the chooser. Staying on BB10 ends the flow.
4. Android: the failure count is raised and synced first; then `handoff-loader info` and self-tests, the two preserved-memory
   reservations, `handoff-loader --check handoff`, the wait for the TrustZone watchdog pet, `tzwdt-state export` (at the pet itself and again
   each second for a few seconds: the token check needs the buffer the pet shares with TrustZone before the next TrustZone
   command reuses it),
   `handoff-loader --dry handoff`, waking the screen, `watchdog -d 4`, reading the card, and (only when `armed=1`) `handoff-loader handoff`
   with the boot bundle. The bundle and `handoff-loader` are compared against their sha256 again before the check, the dry run
   and the launch. Just before the launch the autostart hook's start count is deleted: BB10 got as far as a deliberate
   handover, so its start was a healthy one; whether Android then comes up is what the failure count is for.
5. Any failure or cancellation undoes the watchdog and state changes and leaves BB10 running. After repeated attempts
   without a success marker, automatic start stops and the chooser only asks.

`/var/rootdata` is world-writable on a stock phone. The watchdog state is exported only if nobody else could swap the
run folder `/var/rootdata/bb2droid` (parent not writable by others, or sticky bit set); otherwise the flow stops and `status` reports it.

## What is installed where

All add-on folders are `0700` root. Nothing trusted is kept under `/var/rootdata`.

| Path | Content |
|---|---|
| `/var/addons/bb2droid/data/` | `boot-chooser.sh`, `sha256-file`, `handoff-loader`, `pmem-object`, `tzwdt-state`, `physmem-read`, `sums` (expected sha256, written only by the installer), `trusted`, `trusted.full` |
| `/var/addons/bb2droid/init/` | `start.sh` |
| `/var/addons/bb2droid/state/` | `settings`, `boot.bundle`, `marker.key`, `app`, `fails`, `attempt`, `attempt.prev`, `last`, `history`, `boot.log`, `steps.log`, `handoff.log`, `tzwdt.txt`, `out.*`, `disable`, `cancel`, `run.pid`, `serve.pid`, `flow.cur`, `app.fg`, `choose.on`, `choice` |
| `/var/addons/bb2droid/stage/` | Upload area of the installer; deleted when the installation ends |
| `/pps/services/bb2droid/` | `request` (root:<app gid> `0620`) and `status` (root:<app gid> `0640`), created without persistence by `serve` at every boot |
| `/var/rootdata/bb2droid/chooser-tzwdt.txt` | Output of `tzwdt-state export` (the only folder `tzwdt-state` accepts); copied to `state/tzwdt.txt` and deleted at once |
| `/var/rootdata/bb2droid-install/bc.<pid>.bar` | The app package while the BB10 installer reads it; deleted afterwards. The path is kept short (at most 47 characters): the stock installer gave no result for a 61-character path |
| `/var/rootdata/bb2droid-autostart-hook.count` | The [autostart hook](../autostart-hook/)'s start count. Written by the hook; only deleted here (`hook-confirm`, the launch, `reset`), never written or trusted |
| SD card, partition 1 | Marker files `B2DTRY.TXT` (written), `B2DOK.TXT`, `B2DNEXT.TXT` (read and deleted) |

The executables listed in `data/trusted` are registered with `pathtrust` by `btool` at every boot. The boot areas, OS
slots, `qcnv` and the eMMC are never written, and no stock file is modified.

## Card markers

`K` is the content of `state/marker.key` (64 hex digits). A token is `sha256("<K>:<purpose>:<nonce>")`; the nonce is
new for every attempt and is written to the card as `B2DTRY.TXT` (`b2dtry v1 n=<nonce>`) just before the launch.

- `B2DOK.TXT`: `b2dok v1 n=<nonce> t=<sha256(K:ok:nonce)>`, written by Android after a successful boot. It resets the
  failure count.
- `B2DNEXT.TXT`: `bbos`, or `android n=<nonce> t=<sha256(K:next-android:nonce)>`. It chooses the system for the next
  BB10 boot; the `android` form is accepted once.

The card's first partition is writable by BB10 apps, which is why a marker without a valid token is ignored (except
`bbos`, which can only keep the phone on BB10).

## Turning off and removal

- Off: `boot-chooser.sh disable` creates `state/disable`, reduces `data/trusted` to `boot-chooser.sh` alone and stops `serve`.
  From the next boot on neither `boot` nor `serve` runs; only `hook-confirm` does.
  `boot-chooser.sh enable` reverses it; tools that were not registered in the current boot work again after a reboot.
- `device-remove.sh` (fed to a root shell on the phone) cancels a running flow, stops `serve`, uninstalls the app
  through the BB10 installer, deletes `/pps/services/bb2droid`, turns the PMIC watchdog back on if it was left off, and
  deletes `data/`, `init/` and `stage/`. `state/` (settings, logs, bundle, key) is kept unless the argument `all` is
  given, which deletes all of `/var/addons/bb2droid`.
- Trust registrations live in kernel memory and disappear at the next reboot.

## Build

```sh
bb10/boot-chooser/build.sh        # out/sha256-file, out/sha256-file.sha256
```

Inputs, from the git-ignored `local/` folder at the repository root: the BB10 NDK target sysroot
(`local/bb10-sysroot`, override `BB2DROID_BB10_SYSROOT`), the Android NDK r23c (`local/android-ndk-r23c`, override
`BB2DROID_NDK_BIN` with the toolchain's `bin` folder) and the Docker image `bb2droid-bb10-build` (built once with `docker build -t bb2droid-bb10-build bb10/common`) (override
`BB2DROID_BB10_IMAGE`). The build is reproducible: the same inputs give the same file.

`install.sh` takes `handoff-loader`, `pmem-object`, `tzwdt-state` and `physmem-read` from the `out/` folders of
[`loader`](../loader/), [`preserved-memory`](../preserved-memory/), [`tz-watchdog-state`](../tz-watchdog-state/) and
[`physmem-read`](../physmem-read/). It needs `BB2DROID_SSH` (a helper that runs a command in the phone's root shell) and
`BB2DROID_MARKER_KEY` (path of the secret marker key file). Every uploaded file is compared by `cksum` after the
transfer, and the phone side compares each one with the sha256 that the host computed before it places the file.
A newly installed tool build has not run on that phone before: keep `armed=0` until a rehearsal with it has passed.

## Test

```sh
sh bb10/boot-chooser/host-test.sh
```

No phone is involved. It needs a C compiler, Docker and network access (the `alpine` container installs
`loksh`, `mksh` and `procps`). It runs:

- `hosttest/sum-test.sh`: `sha256-file.c` built for the host, compared with `shasum -a 256`;
- `hosttest/install-test.sh`: `device-install.sh` with the phone's paths inside the container, once per shell;
- `hosttest/start-test.sh`: `start.sh` with the phone's paths inside the container and a stand-in `boot-chooser.sh`,
  once per shell: what it starts with the chooser on, turned off, with folders that are not root-only;
- `hosttest/run.sh`: a syntax check of the scripts, then `boot-chooser.sh` in a fake phone tree (dialogs, PPS objects, tools, card and clock are stand-ins),
  once per shell.

Success is `FAIL=0` on every summary line and exit code 0. `SHELLS=ksh ONLY="S40 S42" SHOW=1` narrows the run and
prints the captured output.
