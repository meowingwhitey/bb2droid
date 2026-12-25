<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Contributing to bb2droid

bb2droid stops BB10 on a BlackBerry Classic and starts a Linux kernel in its place. A wrong
change to the loader, the payload, the kernel or the installer can leave a phone that no longer
starts. The rules on this page exist for that reason, and they apply to the maintainer's
changes as well as yours.

- Questions and ideas go to [Discussions](https://github.com/meowingwhitey/bb2droid/discussions).
- Bugs, device reports and requests go to
  [Issues](https://github.com/meowingwhitey/bb2droid/issues/new/choose), through one of the forms.
- Security problems go through the private form described in [SECURITY.md](SECURITY.md), never
  into a public issue.
- Everything is in English: issues, discussions, pull requests, commit messages, comments,
  documentation and names.
- Everyone taking part follows the [Code of Conduct](CODE_OF_CONDUCT.md).

Open work is listed in the status table of the [README](README.md) and in
[docs/status.md](docs/status.md), with one issue per item. Issues labelled `help wanted` are
free to take; `needs device` means the work cannot be finished without a Classic in hand.

## Setting up

[docs/building.md](docs/building.md) describes the build. In short:

- macOS is the only host the builds and tests have been verified on. The scripts use Docker
  Desktop for everything that needs Linux.
- Some build inputs cannot be redistributed (the BB10 NDK sysroot, the Android NDK, fonts,
  GPU microcode, files from your own phone). You place them in the git-ignored `local/` folder
  at the repository root. Each component's `README.md` lists what it needs and the variable
  that overrides the default path.
- [docs/architecture.md](docs/architecture.md) explains how the parts fit together and holds
  the glossary. Use its terms (handoff, loader, payload, boot bundle, boot chooser, parked
  core, preserved memory, AP / PMIC / TrustZone watchdog) and no synonyms.

## Sending a change

1. Open an issue first for anything larger than a small fix, so the approach can be agreed
   before you spend time on it.
2. Fork, and make a short-lived branch from `main`. `main` is the only long-lived branch.
3. Keep one logical change per commit and one topic per pull request.
4. Run the checks listed under "Before you send a change".
5. Sign off every commit (see "Developer Certificate of Origin").
6. Open a pull request against `main` and fill in the template, including whether the change
   was tested on a device.

## Before you send a change

Run the host tests of every component you touched. None of them needs a phone. All commands
are run from the repository root.

These need only Python 3 and a C compiler:

```sh
python3 kernel/msm8960/make-atags.py selftest
python3 kernel/msm8960/patch-crumb-addr.py selftest
python3 kernel/msm8960/tz-proto-test.py
python3 bb10/payload/make-payload.py --selftest
python3 bb10/loader/pack-bundle.py selftest
python3 -I installer/sdcard/sdcard.py selftest
python3 -I tools/register-dump/regdump-compare.py --selftest
sh tools/register-dump/host-test.sh                 # also needs ksh
sh tools/audio-probe/hosttest/run.sh                # the audio probe scripts; also needs ksh
sh tools/modem-probe/hosttest/run.sh                # also needs ksh and dash; about two minutes
python3 artwork/boot-picture/host-draw-test.py
bb10/autostart-hook/hosttest/run.sh                 # the autostart hook's boot-loop failsafe
android/hosttest/run.sh                             # flavour definition, flavour.py, ramdisk tool,
                                                    # firmware import, Bluetooth address script
python3 -I tools/perf/hosttest/test_perf.py         # the performance scripts against a fake phone
sh tools/selinux/hosttest/run.sh                    # the SELinux denial list on made-up logs
```

These need more:

| Command | Covers | Needs |
|---|---|---|
| `BB2DROID_EMU_PYTHON=<python> bb10/payload/hosttest/run.sh` | the payload under a CPU emulator | a built payload (`bb10/payload/build.sh`), Python with the `unicorn` package |
| `BB2DROID_EMU_PYTHON=<python> bb10/loader/hosttest/run.sh` | the loader's checks, its privileged sections and the handoff sequence | a built payload and loader, Python with `unicorn` |
| `installer/hosttest/run.sh` | the installer and uninstaller against a fake phone: fresh install, re-run, resume after an interruption, removal, refusals, what the log may hold | Python 3, a C compiler, `ksh`; several minutes |
| `installer/hosttest/run-gui.sh` | the installer's window (`installer/bb2droid gui`) against the same fake phone: what its choices stand for, the installer run as the window runs it, and the window itself where one can be opened | Python 3, a C compiler, `ksh`; for the window itself, `tkinter` with Tk 8.6 or later and a display (skipped otherwise) |
| `bb10/loader/hosttest/bundle-test.sh` | the boot bundle script with made-up kernel builds and the real boot configurations: its defaults, and the refusal of a command line whose switches the kernel has no code for | a built payload (`bb10/payload/build.sh`) |
| `tools/release/hosttest/run.sh` | release assembly with made-up inputs: both flavours, every refusal, same inputs give the same bytes | a built payload (`bb10/payload/build.sh`) |
| `sh bb10/boot-chooser/host-test.sh` | the boot chooser and its installer in a fake phone tree | Docker, network access |
| `sh bb10/boot-chooser-app/hosttest.sh` | the app's screens, input and package format | a C compiler, Python with Pillow, the DejaVu fonts in `local/dejavu` |
| `bb10/physmem-read/hosttest/build-and-run.sh` | the register reader | Docker (`bb2droid-bb10-build` image) |
| `bb10/preserved-memory/hosttest/build-and-run.sh` | the preserved-memory tool | Docker (`bb2droid-bb10-build` image) |
| `bb10/tz-watchdog-state/hosttest/build-and-run.sh` | the TrustZone watchdog state reader | Docker; three stock files from your own phone in `local/stock/`, otherwise it is skipped with a notice |
| `sh tools/bluetooth-hci/host-test.sh` | the Bluetooth controller tool against a fake controller | Docker (`bb2droid-kernel-build` image) |
| `devices/classic/android/device/sensors/hosttest/run.sh` | the sensors HAL against a fake sysfs and event FIFOs | Linux and a C compiler; elsewhere Docker (`bb2droid-kernel-build` image) |
| `sh devices/classic/android/device/audio/hosttest/run.sh` | the CAF audio HAL's mixer settings, platform table and policy module against the sound card's control list (names, items, ranges, gain caps), and the build switches and patch that go with them | Python 3 |
| `sh devices/classic/android/device/camera/hosttest/run.sh` | the torch-only camera HAL: its characteristics, return values, node path, init script, SELinux files, VINTF fragment, feature file and build switches; the torch logic against a fake kernel and the node I/O against files | Python 3; Linux and a C compiler, elsewhere Docker (`bb2droid-kernel-build` image) |
| `python3 -I devices/classic/android/device/webview/hosttest/test_patch_webview.py` | the WebView changes (`patch-webview.py`) on a made-up APK of the real one's shape: the exact result, alignment, CRC-32s, idempotence, every refusal; the description of the real changes (ES 2.0 fallback, WebGL and WebGPU off); the module, `device.mk` and the provider overlay. Not the real 99 MB APK: run `patch-webview.py check` on it in the source tree | Python 3 |
| `sh tools/modem-probe/hosttest/run.sh --busybox` | the modem probe script under the test kernel's own busybox | Docker, `bb2droid-kernel-build` image and the kernel volume after a test-configuration kernel build |
| `python3 kernel/msm8960/check-image.py [--android [--test]] [out name]` | static safety check of a built kernel | a kernel build |
| `python3 kernel/msm8960/check-android-config.py [--test] [out name]` | a built kernel configuration against what Android and the Classic's hardware need, and that the test aids are off (`--test` lists them instead) | a kernel build |
| `python3 kernel/msm8960/smp-entry-test.py [out dir]` | the second core's entry code | a build of either Android configuration (default `out/q20_android_defconfig`), Python with `unicorn` |
| `python3 kernel/msm8960/asid-switch-test.py [out dir]` | the switch from one process to the next: page tables, address space numbers and what the TLB keeps | the same |

The builds of the loader and the payload run static checks of their own and fail when one does
not pass. Do not weaken or remove a check to make a build pass; if a check is wrong, change it
in a commit of its own and explain why.

Each component's `README.md` says what its tests prove and what they do not. A passing host
test is not evidence about the phone.

If you change what a script prints and a test reads that text, change both in the same commit.

## Continuous integration

Every pull request and every push to `main` runs `.github/workflows/ci.yml` on GitHub's hosted
runners. The workflow uses no secret and a read-only token, and each of its jobs only calls
`tools/ci/run.sh <job>`, so you can run what it runs before you push:

```sh
tools/ci/setup.sh               # once: Python packages into tools/ci/out/venv
tools/ci/run.sh meta
tools/ci/run.sh host-tests
```

`setup.sh` installs the pinned packages of `tools/ci/requirements.txt` (ruff, PyYAML,
Pillow, Unicorn) and, on a hosted runner, `ksh`. On your machine it tells you which of `ksh`,
`shellcheck`, `patch`, `curl`, `unzip`, `bzip2` and a C compiler are missing. Every step of a job runs even when an
earlier one failed, and the job ends with a list of its steps, their results and times.

| Job | What it runs | Runs | Needs on your machine |
|---|---|---|---|
| `meta` | the checks of the tree listed below | always | Python 3, ShellCheck |
| `host-tests` | the selftests and host tests of "Before you send a change" that need only Python and a C compiler (among them the autostart hook's failsafe test, `android/hosttest`, the `tools/perf` test and the audio and modem probe tests), the sensors HAL host test, the audio HAL configuration test and the installer host test | always | Python 3, a C compiler, `ksh`; `dash` (without it the modem probe test skips its `dash` cases); on a machine other than Linux, Docker for the sensors HAL test |
| `bb10-host` | the payload build with its static checks and its emulator test; the boot bundle script's host test; the release assembly host test; the host test of the start-up code and of the link-map check; the loader's table and flow tests; the preserved-memory, register reader and boot chooser app host tests | when `bb10/`, a `devices/*/bb10/` folder or `kernel/msm8960/tz-proto-test.*` changed, or a file the boot bundle or release assembly tests read (`tools/release/`, `installer/lib/`, `android/ramdisk/`, `android/build/flavour.py`, `devices/*/boot/`, a device's `android/flavours.json`, a device tree's `fstab`, the kernel's `make-atags.py`, `patch-crumb-addr.py` or `build.sh`) | Docker; Linux x86_64 for the NDK download, or NDK r23c in `local/android-ndk-r23c` |
| `chooser` | `bb10/boot-chooser/host-test.sh` | when `bb10/boot-chooser/` changed | Docker, network access |
| `kernel-series` | applies `kernel/msm8960/patches/` to the pinned base commit and compares the tree with `kernel/msm8960/series.tree` | when `kernel/` changed | git, network access for the first run (130 MB) |
| `kernel-build` | builds `q20_defconfig`, and `q20_android_defconfig` without the GPU microcode (the fragment `kernel/msm8960/no-gpu-firmware.config`, output folder `q20_android_defconfig-no-gpu-firmware`); runs `check-image.py` and `check-android-config.py` on them, the second core's entry test under the emulator and the Bluetooth tool's host test | weekly and on request | Docker, network access |
| `links-external` | fetches every `http(s)` link of the Markdown files | weekly and on request | network access |

On the hosted runners `meta` takes about one minute, `host-tests` four to five minutes (most of
it the installer host test; measured before the audio probe, modem probe and sensors HAL tests
were added, of which the modem probe test alone takes about two minutes), `bb10-host` six to ten,
`chooser` seven to nine and `kernel-series` under one. `kernel-build` and `links-external` have
not run there yet.

The three path-dependent jobs also run when `.github/workflows/` or `tools/ci/` changed, on
the weekly run, and when the workflow is started by hand. `bb10-host` downloads two inputs
that anybody may fetch, Android NDK r23c from Google and the DejaVu 2.33 fonts, with
`tools/ci/fetch-inputs.sh`, which checks both against recorded checksums.

The checks of `meta`, each of which you can also run by itself:

| Command | Fails when |
|---|---|
| `tools/ci/check-dco.sh <base> <head>` | a commit of the range has no `Signed-off-by` line with its author's address. `run.sh meta` runs it when `BB2DROID_CI_BASE` and `BB2DROID_CI_HEAD` name the range, for example `origin/main` and `HEAD` |
| `python3 -I tools/ci/check-identifiers.py` | a file holds more strings shaped like an IMEI, a MAC address, a BlackBerry PIN, a home folder path, an email address or a serial number assignment than `.github/identifier-allow.txt` grants it |
| `python3 -I tools/ci/check-spdx.py` | a file lacks the licence header and has no entry in `.github/check-allow.txt` |
| `python3 -I tools/ci/check-wording.py` | a file outside `res/values-ko/` holds Hangul, or a word from the list at the top of the script |
| `python3 -I tools/ci/check-tree.py` | something under `local/` or in an `out/` folder is tracked, or an XML file is not well-formed |
| `python3 -I tools/ci/check-links.py` | a relative Markdown link, a heading anchor or a repository path in backticks leads nowhere |
| `python3 -I tools/ci/check-yaml.py` | a workflow or issue form under `.github/` is not valid, or a workflow breaks the rules at the top of `ci.yml` |
| `python3 -I tools/ci/lint.py` | a shell script fails `sh -n`/`bash -n` or ShellCheck at severity `error`, or a Python script does not compile or has a ruff finding under the pyflakes rules of `ruff.toml` |

`check-yaml.py` and `lint.py` need the Python of `tools/ci/out/venv`; `run.sh` uses it by
itself. The checks print paths, line numbers and counts, never the text they matched, because
job logs are public. The identifier check knows shapes only: it cannot recognise your own
serial number or network name, so search your change for those yourself (see "Strip
identifiers from logs"). When a finding is legitimate, add a line to the allow-list the
message names and say why in the commit message. Do not raise a count to make room.

What the hosted runners cannot do, and the maintainer does by hand before a merge: build the
BB10 executables and run the loader's emulator tests (they need the BB10 NDK sysroot, which
cannot be redistributed), build the two Android kernel configurations with the GPU microcode
(`q20_android_defconfig`, `q20_android_test_defconfig`) and run their checks, build Android,
and anything on a phone. A pull request that touches
`bb10/loader/loader-crit*` or a `build.sh` is always rebuilt and tested locally by the
maintainer. A pull request from a fork starts its run only after the maintainer has approved
it.

## Testing on a device

Every pull request states one of two things:

- **Tested on a device.** You built the head commit of the pull request, ran it on a
  BlackBerry Classic, and attach the log. Say which model (for example SQC100-1), which BB10
  version, and what you did and saw.
- **Not tested.** This is welcome; many useful changes come from people without the hardware.
  The pull request stays open, labelled `needs device`, until the maintainer has run it on a
  phone. It is not merged before that, and it can take a while.

Choose "not tested" also for a change that touches only documentation, and say so; the
maintainer decides what it needs.

Never test on a phone you cannot afford to lose, and read the risks in the
[README](README.md) and [docs/install.md](docs/install.md) first.
[docs/removal.md](docs/removal.md) describes how to take bb2droid off a phone again.

### What a useful device log is

A log is useful when someone else can see from it how far the phone got. Attach, as text
files:

- What ran: the bb2droid commit (`git rev-parse HEAD`), the kernel configuration, the boot
  configuration (`devices/classic/boot/default.json` or `development.json`).
- The BB10 side of the handoff: the output of `bb10/loader/loader-logs.sh`, which ends in a
  `VERDICT` line, or the boot chooser's `boot.log`, `steps.log` and `handoff.log` from
  `/var/addons/bb2droid/state/`.
- The Linux side: the serial console capture (`tools/host-run/watch.sh`), or, when the phone
  went back to BB10, the Linux RAM console read by `tools/host-run/ramconsole.sh`.
- For Android problems, the relevant part of `logcat` and `dmesg`.
- The complete log around the failure, not one line. Say what you expected at the point
  where it stops.

Photos of the screen are a last resort; check them for the same things as a log.

### Strip identifiers from logs

Issues and pull requests are public and stay public. Before you attach anything:

1. Run captures through `tools/host-run/filter-log.sh <raw log>`. It masks MAC and IP
   addresses and drops lines with key, touch and trackpad events (which can hold a typed
   password), Wi-Fi network names and account names. The scripts in `tools/host-run` already
   do this for the logs they write; the raw files in their state folder are unfiltered and
   must not be shared.
2. Read the result. The filter is a list of patterns, not a guarantee. Remove by hand:
   - the phone's serial number, BSN, PIN and IMEI;
   - MAC and Bluetooth addresses, Wi-Fi network names, IP addresses;
   - SIM and subscriber numbers, phone numbers;
   - Android and Google account names and IDs;
   - your user name, your computer's host name and home folder paths.
3. Replace each with a marker such as `<SERIAL>`, so the line still reads.

If you posted an identifier by mistake, edit the comment and tell the maintainer, who can
delete the old revision.

## What never goes in a pull request

- BlackBerry firmware, autoloaders, anything taken from a BB10 image or from the AutoRoot
  archive, the BB10 NDK sysroot.
- Binary blobs of any kind: GPU drivers and microcode, Wi-Fi and Bluetooth firmware,
  calibration files, Google apps, prebuilt tools. Scripts fetch them or take them from the
  user's own phone; see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
- Keys and secrets: SSH keys, signing keys, keystores, passcodes.
- Identifiers of a person or a phone (the list above), in files, file names, commit messages
  or the pull request text.
- Build outputs, logs, screenshots and memory dumps as repository files. A log belongs in the
  pull request conversation, stripped.
- Disassembly listings or bulk tables decoded from stock software. Hardware facts the code
  needs (register addresses, values, timings) are fine as constants or data in the project's
  own format, with a comment on what they are.
- Code you may not license under the terms of the file it goes into.

## Commit messages

- Subject: imperative English, no full stop, about 72 characters at most. Say what the commit
  does, not which file it edits: `Refuse a boot bundle larger than the reserved region`.
- Body, after a blank line: why the change is needed and what it changes in behaviour. Wrap
  at about 75 columns. Mention what you tested.
- Reference issues with `Fixes #123` or `Refs #123` on a line of their own.
- No labels that only make sense to you (dates, private task numbers).
- End with your `Signed-off-by` line.

Kernel patches follow the kernel's own style, with the subsystem prefix first:

```
ARM: msm: Q20: microSD on SDCC3 on the rails BB10 left on
ARM: configs: q20_android_test_defconfig: second core
bcmdhd: do not wait for a platform device that is not there
```

## Developer Certificate of Origin

bb2droid uses the [Developer Certificate of Origin 1.1](https://developercertificate.org/)
instead of a contributor licence agreement. By signing off a commit you certify the following:

```
Developer Certificate of Origin
Version 1.1

Copyright (C) 2004, 2006 The Linux Foundation and its contributors.

Everyone is permitted to copy and distribute verbatim copies of this
license document, but changing it is not allowed.


Developer's Certificate of Origin 1.1

By making a contribution to this project, I certify that:

(a) The contribution was created in whole or in part by me and I
    have the right to submit it under the open source license
    indicated in the file; or

(b) The contribution is based upon previous work that, to the best
    of my knowledge, is covered under an appropriate open source
    license and I have the right under that license to submit that
    work with modifications, whether created in whole or in part
    by me, under the same open source license (unless I am
    permitted to submit under a different license), as indicated
    in the file; or

(c) The contribution was provided directly to me by some other
    person who certified (a), (b) or (c) and I have not modified
    it.

(d) I understand and agree that this project and the contribution
    are public and that a record of the contribution (including all
    personal information I submit with it, including my sign-off) is
    maintained indefinitely and may be redistributed consistent with
    this project or the open source license(s) involved.
```

The rule:

- Every commit in a pull request ends with a line of exactly this form:

  ```
  Signed-off-by: Your Name <your.address@example.org>
  ```

- The name and address are the same as the commit's author. `git commit -s` writes the line
  from your `user.name` and `user.email`.
- Use a name you are known by and use the same one every time. A GitHub
  `ID+login@users.noreply.github.com` address is accepted.
- A commit with more than one author carries a sign-off from each.
- Only the person named may add their sign-off. Do not add one for somebody else, and do not
  let a tool add one for you without your knowing what it certifies.

To add a missing sign-off to the last commit: `git commit --amend -s --no-edit`. For several
commits: `git rebase --signoff main`, then force-push the branch.

A pull request with an unsigned commit is not merged. The `meta` job checks every commit of the
pull request (`tools/ci/check-dco.sh`).

Contributors who use AI coding tools: see [AGENTS.md](AGENTS.md); the rules above apply to
every change regardless of how it was written.

## Licence headers

Every source file starts, after a shebang line if there is one, with two lines in the file's
comment syntax:

```
SPDX-License-Identifier: Apache-2.0
Copyright The bb2droid Authors
```

- New project files use `Apache-2.0`. Files a kernel patch creates use `GPL-2.0-only`.
- The copyright line is always `Copyright The bb2droid Authors`. No personal names, no years.
  Git history records who wrote what.
- A file adapted from other code keeps its original copyright and licence notice unchanged.
  Say in the commit message where it came from, and add the notice to [`NOTICE`](NOTICE) when
  the licence asks for that.
- A patch file under `android/patches/` carries the licence of the project it changes and gets
  no header.
- Data files with no comment syntax (JSON, CSV, checksums, images) get no header.

[LICENSES/README.md](LICENSES/README.md) says which licence applies where.

## Kernel changes

The kernel is not a tree in this repository. It is a pinned base commit plus the ordered patch
series in `kernel/msm8960/patches/`, applied with `git am`. Read
[kernel/msm8960/README.md](kernel/msm8960/README.md) first. The series is the source: a kernel
change is a change to the series.

Do not edit a patch file by hand. A hand-edited patch stops applying, or applies with wrong
line counts. Work in the kernel tree and export:

1. Build once so the Docker volume holds the base commit with the series applied:

   ```sh
   kernel/msm8960/build.sh q20_android_test_defconfig
   ```

2. Open a shell in the build image with the kernel volume and this folder mounted:

   ```sh
   docker run --rm -it -v bb2droid-kernel-src:/src \
       -v "$PWD/kernel/msm8960":/tool bb2droid-kernel-build bash
   cd /src/kernel
   git checkout -b my-change        # HEAD is the base commit plus the series
   ```

3. Make the change and commit it there, signed off, as a new commit on top of the series.
   One patch does one thing. A change to a `q20_*_defconfig` goes in a patch of its own after
   the code it switches on, as the existing series does.

   The container has no git identity, and `git commit` stops with "Please tell me who you
   are" without one. Give yours on the command line; it becomes the `From:` line and the
   sign-off of the patch:

   ```sh
   git add -A
   git -c user.name="Your Name" -c user.email="your.address@example.org" commit -s
   ```

   These two commands and the `format-patch` command of step 4 were checked with the git of
   the build image (2.7.4) on a scratch repository. The workflow as a whole, on the kernel
   volume, is not verified.

4. Export only your new commits, numbered after the last patch of the series (61 when the
   series ends at 0060):

   ```sh
   git format-patch --no-signature --zero-commit -N --start-number 61 \
       -o /tool/patches HEAD~1..HEAD
   ```

   The existing patch files stay byte for byte as they are. Do not renumber, reorder or
   re-export them. If an earlier patch itself is wrong and must be rewritten, say so in an
   issue first; the maintainer regenerates the series.

5. Rebuild from the repository. `build.sh` notices that the series changed, resets the tree in
   the volume to the base commit and applies the whole series again, which proves it applies.
   That reset discards uncommitted edits in the volume, so commit before you rebuild.

   ```sh
   kernel/msm8960/build.sh q20_defconfig
   kernel/msm8960/build.sh q20_android_defconfig
   kernel/msm8960/build.sh q20_android_test_defconfig
   python3 kernel/msm8960/check-image.py
   python3 kernel/msm8960/check-image.py --android
   python3 kernel/msm8960/check-image.py --android --test
   python3 kernel/msm8960/check-android-config.py
   ```

6. Record the tree the series now gives. The `kernel-series` job applies the series to the
   base commit and compares the result with this file, so a patch that was edited by hand, or
   a series that does not match what you built, is noticed:

   ```sh
   tools/ci/kernel-series.sh --print > kernel/msm8960/series.tree
   ```

`check-image.py` keeps a reviewed list of sensitive calls reachable from the board code. If
your change adds one, the check fails until the list is extended; do that in the same pull
request and explain the call.

Kernel patches are GPL-2.0-only. Each carries your `From:` line and your sign-off.

The kernel must not touch what BB10 needs to start again. In particular nothing may write to
the eMMC boot areas or the modem calibration partitions, and the parts the configuration keeps
switched off for that reason stay off.

## Android source patches

Changes to LineageOS projects live in `android/patches/` and are listed in
`android/patches/series.txt`; `apply-patches.sh` applies them. A patch by an upstream author
keeps that author's headers. See [android/README.md](android/README.md).

## Adding a dependency

A pull request that adds a dependency adds its notice entry in the same pull request. A
dependency is anything bb2droid newly downloads at build or install time, patches, copies code
from, or places in a release image: a library, a tool, a container base image, a font, a
firmware file.

The entry goes in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) in the form of the entries
already there: name, what it is used for, upstream link, licence (SPDX identifier and link),
the notice the licence requires, whether bb2droid modifies it, and where it ends up. Downloads
are pinned by commit or checksum.

Check the licence at its source before you rely on it. Components with terms that do not fit a
project that publishes images, such as noncommercial-only licences, are not accepted. Ask in
an issue when in doubt.

## Branches, versions and releases

- `main` is the only long-lived branch. Every change reaches it through a pull request from a
  short-lived branch after the automated checks pass. That includes the maintainer's changes.
- A `release/0.x` branch exists only when a released version needs a fix after `main` has
  moved on.
- Versions follow [Semantic Versioning](https://semver.org/) from `v0.1.0`. A new feature
  raises the middle number, fixes alone raise the last. `v1.0.0` waits until the phone is fit
  for daily use.
- A tag goes on a `main` commit only after installation and removal have been checked on the
  maintainer's phone. One tag is one release and covers all devices. A risky release may go
  out first as `v0.x.0-rcN`, marked as a pre-release.
- Add a line to the `Unreleased` section of [CHANGELOG.md](CHANGELOG.md) for a change a user
  would notice.

## Review

- The maintainer reads every pull request and answers. There is one maintainer and one test
  phone, so device verification takes time.
- Expect questions about why, about what happens when a step fails half way, and about what
  the change leaves on the phone. Changes to the loader, the payload, the watchdog handling,
  the kernel's board code and the installer are reviewed line by line.
- Answer review comments with new commits while the review is running; do not force-push over
  commits that have been reviewed unless asked to.
- Pull requests are merged by rebase, so your commits land on `main` as they are, sign-off
  included. Keep each commit to one change with a message that stands on its own; you may be
  asked to tidy the branch before the merge.
- A change may be declined when it cannot be verified, widens what bb2droid writes on the
  phone without need, or adds a component whose licence does not fit. You will be told which.

## Other devices

Only the Classic is supported and tested. To start on another BB10 phone read
[docs/porting.md](docs/porting.md) and `devices/_template/README.md`, and open a
"Port request" issue with what you have gathered.
