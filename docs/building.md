<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Building from source

This page builds everything bb2droid consists of: the BB10-side programs, the kernel, a boot
bundle and the Android images, and puts them into a release folder for the installer. It does
not put anything on a phone; no command here needs one.

The only host this has been done on is macOS with Docker Desktop. Other hosts are not verified.

All commands are run from the repository root. Every component has a README with more detail;
this page gives the order and the essentials.

## What you need

- macOS and Docker Desktop.
- Python 3. The boot chooser app's build needs the `Pillow` package; the payload and loader host
  tests and the kernel's `smp-entry-test.py` and `asid-switch-test.py` need the `unicorn` package
  (tested with 2.1.4).
- A C compiler on the host (Xcode command-line tools) for the host tests.
- Disk space. The BB10-side programs and the kernel need a few gigabytes of Docker storage. The
  Android build needs about 200 GB of Docker volumes (about 90 GB of sources, the rest build
  output and ccache) and 16 GB or more of memory for the Docker VM.
- Network access for the first kernel build, for the Android source sync and for the boot chooser
  host test.

### Inputs you supply: `local/`

Some inputs cannot be redistributed and are not in this repository. Put them in a folder named
`local/` at the repository root. It is git-ignored. Each default path can be overridden with an
environment variable; the header of each build script names it.

| Path | What | Where it comes from | Needed for |
|---|---|---|---|
| `local/android-ndk-r23c/` | Android NDK r23c | [NDK downloads](https://developer.android.com/ndk/downloads), unpacked | Every BB10-side program (its clang is the compiler) |
| `local/bb10-sysroot/` | BB10 target sysroot: `usr/include` (headers) and `armle-v7/lib` (`libc.so.3`, to link against) | The `qnx6` target folder of the BlackBerry 10 Native SDK. The SDK is no longer offered by its maker; use a copy you are entitled to use. The project's binaries were built against SDK 10.3.1.995 | Every BB10-side program |
| `local/bb10-sdk-include/` | The SDK's `screen/` and `bps/` headers | The same SDK | The boot chooser app |
| `local/dejavu/` | `DejaVuSans.ttf` and `DejaVuSans-Bold.ttf` of DejaVu Fonts 2.33 | [`dejavu-fonts-ttf-2.33.tar.bz2`](https://sourceforge.net/projects/dejavu/files/dejavu/2.33/dejavu-fonts-ttf-2.33.tar.bz2), folder `ttf/`. The build checks both files by SHA-256 and refuses another release | The boot chooser app |
| `local/gpu-firmware/` | Adreno 225 microcode: `a225_pm4.fw`, `a225_pfp.fw` | The linux-firmware repository, under `qcom/`. `fetch-blobs.sh` (see [Android](#android)) also downloads both, with the same hashes, to `local/gpu-driver/original/etc/firmware/`; no script copies them from there to `local/gpu-firmware/`. A third file of the driver packages, `a225p5_pm4.fw`, is not needed: no kernel builds it in, and an installed phone takes its own copy from its BB10. See [`kernel/msm8960/README.md`](../kernel/msm8960/README.md), "GPU microcode" | Both Android kernel configurations |
| `local/stock/libc.so.3` | The phone's own `libc.so.3` | `/proc/boot` of your own phone | Optional. When present, builds check that every imported symbol exists in it; when absent, that check is skipped with a notice |
| `local/stock/` (two more files) | The stock `bide-msm8x60` and `trustzone-msm8x60` | `/proc/boot` of your own phone | Optional. Only the host test of `tzwdt-state` uses them |
| `local/gpu-driver/patched/` | Adreno 225 user-space driver | Made by two scripts, see [Android](#android) | The Android image, unless you build for software rendering |
| `local/firmware/android/` | Wi-Fi and Bluetooth firmware and the Wi-Fi calibration file | Your own phone's stock BB10 file system, staged by `tools/wifi-diagnostics/stage-wifi-firmware.sh` | Optional, `dev` only, with `Q20_FIRMWARE_IN_IMAGE=true`: puts BB10's Wi-Fi and Bluetooth files into the vendor image as well, and the GPU microcode `a225p5_pm4.fw` from `local/gpu-driver/patched/`. An installed phone gets them from its own BB10: the installer copies them into the card's firmware area and Android checks them at boot (`q20-boot.sh firmware-import`). Without the switch `install-device-tree.sh` removes a staged copy from the source tree |
| `local/gapps/` | A MindTheGapps package | Downloaded by you | Optional, see [`android/gapps/README.md`](../android/gapps/README.md) |

How to obtain an extracted copy of your phone's stock file system for the firmware staging script
is not documented yet. An installed phone does not need it: the installer copies the files on
the phone ([install.md](install.md#wi-fi-and-bluetooth-files)).

## Docker images

Three images, each built from a Dockerfile in this repository.

```sh
docker build -t bb2droid-bb10-build bb10/common
docker build --platform linux/amd64 -t bb2droid-android-build android/build
```

The kernel image `bb2droid-kernel-build` is built by `kernel/msm8960/build.sh` from
`kernel/msm8960/Dockerfile` when it is missing.

| Image | Base | Used for |
|---|---|---|
| `bb2droid-bb10-build` | `debian:bookworm-slim` | Linking the BB10-side programs (GNU ld for ARM) and running their host tests |
| `bb2droid-kernel-build` | `ubuntu:16.04` | The kernel (GCC 4.9) |
| `bb2droid-android-build` | `ubuntu:20.04`, `linux/amd64` | The Android build. On Apple silicon it runs under emulation and is slow |

Not verified: building the three images from their Dockerfiles in this tree. The builds below
were run with images made from the same Dockerfiles before a rename. The base image tags and the
distribution packages are not pinned by digest.

## BB10-side programs

The programs are QNX executables for ARMv7. The NDK's clang compiles them on the host against the
BB10 headers; the container only links.

The executables contain no code of the BB10 SDK. Their start-up code is the project's own
(`bb10/common/start.S` and `start-libc.c`, see [`bb10/common/README.md`](../bb10/common/README.md)),
no compiler support library is linked, and the phone's C library is loaded at run time. The
sysroot is still needed for two things: its headers, to compile, and `libc.so.3`, which the
linker reads to resolve the names the programs import. Every build writes a link map and
`bb10/common/check-no-sdk-code.py` fails the build if the map shows any input from the sysroot
other than that shared library.

```sh
bash bb10/payload/build.sh             # out/payload.bin, out/payload-tz.bin (no Docker)
bash bb10/loader/build.sh              # out/handoff-loader
bash bb10/preserved-memory/build.sh    # out/pmem-object
bash bb10/tz-watchdog-state/build.sh   # out/tzwdt-state
bash bb10/physmem-read/build.sh        # out/physmem-read
bash bb10/boot-chooser/build.sh        # out/sha256-file
bash bb10/boot-chooser-app/build.sh    # out/boot-chooser.bar
bash bb10/autostart-hook/build.sh      # out/libslog2.so.1
```

Each output lands in the component's `out/` folder, next to a `.sha256` file; intermediates go to
`out/work/`. `DEVICE=<name>` selects the device profile under `devices/<name>/bb10` (default
`classic`).

Every build ends with static checks on the linked image and fails if one does not hold: an allow
list of imported symbols, no privileged instruction outside the places meant to have them, the
expected number of physical-memory mapping call sites, and so on. The component READMEs list the
checks.

## Kernel

```sh
kernel/msm8960/build.sh q20_defconfig
kernel/msm8960/build.sh q20_android_defconfig
kernel/msm8960/build.sh q20_android_test_defconfig
```

The script fetches the pinned base commit of `LineageOS/android_kernel_sony_msm8x60` into a
Docker volume (`bb2droid-kernel-src`), applies `patches/*.patch`, builds, and copies `zImage`,
`vmlinux`, `System.map`, `kernel.config` and `build-info.txt` to `kernel/msm8960/out/<defconfig>/`.
`OUT_NAME=<name>` chooses another output folder name.

| Configuration | What it is for |
|---|---|
| `q20_defconfig` | The minimum that proves a handoff: board, watchdogs, RAM console, and a built-in `/init` that logs that user space was reached and restarts into BB10. No USB, storage, display or radio |
| `q20_android_defconfig` | The release kernel, the one Android is meant to run on: the minimal board, what Android 12L needs from a kernel, and every Classic driver of the series (USB gadget, PMIC and TrustZone watchdogs, Wi-Fi, microSD, display, keyboard, touch screen and trackpad, second core, GPU, battery and thermal, vibrator, notification LED, sensors, Bluetooth UART), with the Adreno microcode built in. No built-in ramdisk: the Android ramdisk comes from the boot bundle. No test aids, and the kernel log is for privileged readers only. The boot configurations in `devices/classic/boot` are written for it, and the boot bundle script takes it by default. **Built and checked on the computer; not booted on a phone yet** |
| `q20_android_test_defconfig` | `q20_android_defconfig` plus the test aids: `/dev/mem`, the first input events in the kernel log, `user.*` attributes on tmpfs, an unrestricted kernel log, and a built-in busybox ramdisk whose `/init` opens a root shell on the USB serial port when no Android ramdisk is passed. **Every Android boot so far used this configuration.** Not for a phone in daily use |

[`kernel/msm8960/README.md`](../kernel/msm8960/README.md), "Configurations", lists the test aids
option by option.

Both Android configurations stop with an error unless `local/gpu-firmware/` holds the two
microcode files with the expected hashes. Check them first:

```sh
kernel/msm8960/check-gpu-fw.sh
```

To check that `q20_android_defconfig` builds on a machine without the files, merge the fragment
that empties the microcode list into a build of its own:

```sh
CONFIG_FRAGMENT=no-gpu-firmware.config OUT_NAME=q20_android_defconfig-no-gpu-firmware \
    kernel/msm8960/build.sh q20_android_defconfig
```

Such a kernel cannot start the GPU and is not for a phone; the continuous integration builds it
this way.

The repository never contains a kernel image built from either Android configuration, because
the image holds the GPU microcode `a225_pm4.fw` and `a225_pfp.fw`. Project releases include such
an image, accompanied by `LICENSES/LICENSE.qcom` and `LICENSES/NOTICE.qcom`. No kernel of the
series builds in `a225p5_pm4.fw`, the microcode for chips of patch level 5, for which no licence
that allows redistributing it is known: the Classic's GPU does not use it, and when its chip id
is set to patch level 5 the kernel loads the phone's own copy from the file system; see
[THIRD-PARTY-NOTICES.md](../THIRD-PARTY-NOTICES.md), D2 and F5.

## Boot bundle

A boot bundle joins the payload, a kernel, the boot parameters and a ramdisk. It is built for
the preserved-memory addresses of one phone boot; the usual addresses on a Classic are the
defaults in `bb10/boot-chooser/settings.example`.

```sh
BB2DROID_BUNDLE_PARK=0xbff7b000 \
BB2DROID_BUNDLE_RAMDISK=<ramdisk file> \
    sh bb10/loader/make-boot-bundle.sh 0xbfefb000
```

The kernel is `kernel/msm8960/out/q20_android_defconfig`, the release kernel, unless
`BB2DROID_BUNDLE_KERNEL` names another output folder, for example
`kernel/msm8960/out/q20_android_test_defconfig` or the one you chose with `OUT_NAME=<name>`.
The release kernel has no built-in ramdisk, so `BB2DROID_BUNDLE_RAMDISK` is required with it;
the script refuses without one. The boot configuration is `devices/classic/boot/default.json`
unless `BB2DROID_BUNDLE_CONFIG` names another. `development.json` opens an unauthenticated root
shell on USB in a `dev` image; read [security.md](security.md) before using it.

The script checks the boot configuration against the kernel's configuration (`make-atags.py
--kernel-config`): a command-line switch whose code the kernel does not have is refused, and the
refusal names the missing option. The result is `bb10/loader/out/work/bundle/boot.bundle`, and
the second-to-last line of output starts with `BUNDLE OK`.

Not verified on a phone: a bundle made with the release kernel, and a bundle made from
`default.json`. Every boot recorded so far used the test kernel and the command line that is now
`development.json` ([#14](https://github.com/meowingwhitey/bb2droid/issues/14)).

For a release folder you do not run this script by hand: `tools/release/assemble.py` (see
[Release folder](#release-folder)) runs it with the kernel folder you give, the addresses of
`settings.example`, a run id fixed by version and flavour instead of the clock, and the ramdisk
it made, and then reads the finished bundle back.

## Android

**The Android build from this tree has run only incrementally.** `sync.sh init`, the manifest,
`apply-patches.sh`, `install-device-tree.sh` and `build.sh systemimage vendorimage ramdisk` ran on a
source checkout and output folder made before the project was renamed (about 39 minutes with a
warm compiler cache, at the 40 GiB free-space override). The images of that run booted Android to
the setup wizard on one phone. Later `dev` builds, with the flavours, the signing path and the
build record described below, took 13 to 16 minutes each and were not booted; images of builds
made after them have booted on one phone, with the hardened configuration (2026-12-18,
2026-12-19). A fresh
`sync.sh sync` and a clean build have not been run: expect to fix small things on that first
run, and please report them.

Not pinned, so two syncs at different times can give different sources:

- the base manifest (LineageOS-UL `android`, branch `lineage-19.1`) and every project it names
  that `android/manifests/q20.xml` does not replace;
- the `repo` tool;
- the `ubuntu:20.04` base image and its packages.

Pinned: the projects of `android/manifests/q20.xml` by commit, the `frameworks/base` merge in
`android/patches/series.txt` by commit, the GPU driver files and the optional Google package by
SHA-256.

### GPU driver

The Adreno 225 user-space driver is proprietary and its source repository states no licence. Read
[`devices/classic/android/graphics/README.md`](../devices/classic/android/graphics/README.md)
before running these. Not verified in this tree.

```sh
devices/classic/android/graphics/fetch-blobs.sh    # -> local/gpu-driver/original
devices/classic/android/graphics/patch-blobs.sh    # -> local/gpu-driver/patched
```

To build without the driver, pass `BB2DROID_WITHOUT_GPU_DRIVER=1` to `install-device-tree.sh`
below. Such an image renders in software and must be booted with `androidboot.q20.gfx=sw`.

### Sync, patch, build

```sh
# 1. Sources
android/build/run.sh '/bb2droid/android/build/sync.sh init'
android/build/run.sh '/bb2droid/android/install-device-tree.sh /lineage --manifest-only'
BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_SYNC_CONFIRM=1 /bb2droid/android/build/sync.sh sync'

# 2. Patches, device tree, the inputs from local/
android/build/run.sh '/bb2droid/android/patches/apply-patches.sh /lineage'
android/build/run.sh '/bb2droid/android/install-device-tree.sh /lineage --tree-only'

# 3. Build (dev flavour: the public AOSP test keys; a debug ramdisk in dev releases)
BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=dev BB2DROID_BUILD_CONFIRM=1 /bb2droid/android/build/build.sh systemimage vendorimage ramdisk'

# 3. Build (standard flavour: your own keys, see android/README.md, "Signing keys")
BB2DROID_SIGNING_KEYS=/Volumes/bb2droid-keys/keys BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=standard BB2DROID_BUILD_CONFIRM=1 /bb2droid/android/build/build.sh systemimage vendorimage ramdisk'

# 4. Images and build record out of the volume
android/build/export.sh <new folder>
```

`run.sh` runs its argument inside the build container with the repository's `android/`,
`devices/`, `tools/hwtest-app/` and `local/` folders mounted read-only under `/bb2droid`. With
`BB2DROID_ANDROID_DETACH=1` the command runs in the background; follow it with
`docker logs -f bb2droid-android-build`. The lunch target is `lineage_classic-userdebug`.

Every image of both flavours carries the hardware test app
(`/system/system_ext/priv-app/Q20HwTest`, with its permission allow-list):
`install-device-tree.sh` copies its sources from `tools/hwtest-app` into the device tree, and the
build compiles it and signs it with the image's default key, like the other apps
([`tools/hwtest-app/README.md`](../tools/hwtest-app/README.md)).

`BB2DROID_FLAVOUR` is required. The two flavours are defined in
[`devices/classic/android/flavours.json`](../devices/classic/android/flavours.json) and described
in [`android/README.md`](../android/README.md), "Flavours". `build.sh` checks the flavour's fixed
switches and the signing keys before it starts, so a refusal comes before hours of building.

Signing. `BB2DROID_SIGNING_KEYS` is set on the computer, in front of `run.sh`, not inside the
quoted command. It names a folder of your own keys (`releasekey`, `platform`, `shared`, `media`,
`networkstack`, `testkey`), which `run.sh` mounts read-only into the source tree for the build;
the build system takes no key folder outside it. A `standard` build requires such a folder and
refuses the AOSP test keys and two equal certificates. A `dev` build without the variable uses the
public AOSP test keys; `BB2DROID_SIGNING_KEYS=aosp-test` signs it with those keys through the
same path a key folder takes. How to make the keys: [`android/README.md`](../android/README.md),
"Signing keys". No `standard` image has been built yet.

After a successful image build, `build.sh` writes the build record `bb2droid-build.json` next to
the images: flavour, switches, the signing certificates, the SHA-256 and file list of each image
built, the certificate of every app and the state of the device tree. `export.sh` copies the
record and the images it names to a new folder on the computer and checks their hashes;
`tools/release/assemble.py` requires the record for a `standard` release.

Free space. Both long steps refuse to start when there is too little, and each takes the smaller
of two figures: the free space of the Docker virtual disk and, on macOS, the free space of the
host disk that the virtual disk grows into.

| Step | Needs | Change it with (inside the quoted command) |
|---|---|---|
| `sync.sh sync` | 100 GiB free: about 90 for the sources and a margin | `BB2DROID_SYNC_MIN_FREE=<GiB>` |
| `build.sh` with any target but `nothing` | 120 GiB free | `BB2DROID_MIN_FREE=<GiB>` |

`sync.sh plan` prints the figures without fetching anything. The build threshold is set for a
first build, which writes the whole output volume and up to 30 GiB of compiler cache
(`CCACHE_MAXSIZE`). A build that continues an earlier one writes less; lower
`BB2DROID_MIN_FREE` for it only when you know how much it will write, because a build that runs
out of space fails part-way.

`sync` also needs `BB2DROID_SYNC_CONFIRM=1` and a build `BB2DROID_BUILD_CONFIRM=1`, as in the
commands above. With `BB2DROID_ANDROID_DETACH=1`, `run.sh` first runs these checks in the
foreground: a refusal is printed, nothing is started in the background, and the exit status is
the refusal's (2 for free space, 3 for the missing confirmation).

The images and the build record end up in the Docker volume `bb2droid-android-out` under
`target/product/classic/`.

One image again. The system image and the vendor image of a release must come from one build:
each carries a build fingerprint (`ro.system.build.fingerprint`, `ro.vendor.build.fingerprint`),
Android compares the two at every start, and when they differ it shows "There's an internal
problem with your device" after every boot (seen on one phone, 2026-12-19, with a vendor image
built a day after the system image). The fingerprint holds the build's date, so an image built
later differs even from unchanged sources. Either build both in one run, or give the later
build the date of the image that stays, in `BUILD_DATETIME` (the build system's own variable,
seconds since 1970; the value is that image's `ro.system.build.date.utc` or
`ro.vendor.build.date.utc`):

```sh
BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=dev BUILD_DATETIME=<seconds> BB2DROID_BUILD_CONFIRM=1 \
     /bb2droid/android/build/build.sh vendorimage'
```

Seen on one build (2026-12-19): the variable alone was not enough, because nothing made the build
write `vendor/build.prop` again; after deleting `vendor/build.prop` and `vendor/odm/etc/build.prop`
in the product's out folder, the vendor image built this way carried the fingerprint of the older
system image.
`tools/release/assemble.py` reads both fingerprints out of the images and refuses a release in
which they differ; its message names the value for `BUILD_DATETIME`. The build record of such a
run names only the image it made, so `assemble.py` cannot take it as the record of both images:
a `dev` release is assembled without `--build-record` then, and a `standard` release, which
requires the record, needs all three images from one run.

Build switches of the device tree. `run.sh` does not pass the host's environment into the
container, so a switch is set inside the quoted command, in front of `build.sh`:

```sh
BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=dev Q20_WITH_BLUETOOTH=false BB2DROID_BUILD_CONFIRM=1 \
     /bb2droid/android/build/build.sh systemimage vendorimage ramdisk'
```

| Switch | Default | Effect |
|---|---|---|
| `Q20_WITH_BLUETOOTH` | on | The Bluetooth HAL, libbt and the address script. The radio is off after a fresh installation (`def_bluetooth_on=false`); the user turns it on. `Q20_WITH_BLUETOOTH=false` leaves Bluetooth out and removes the feature (`configs/q20-no-bluetooth.xml`). An image with the HAL needs `q20_bt=on` on the command line; both boot configurations have it and the release assembly checks it |
| `Q20_AUDIO_HAL` | `caf` for `dev`, `stub` for `standard` | `caf`: the CAF audio HAL for the test kernel's sound card, speaker and handset microphone (`devices/classic/android/device/audio/`); `stub`: AOSP's HAL, no sound. The `standard` flavour fixes it to `stub` (the release kernel has no sound card): the build stops on `caf`, and `tools/release/assemble.py` refuses a record that has it. An image with the CAF HAL needs `q20_audio=play` and `q20_audio_amp=` on the command line (`development.json` has them); the release assembly checks it |
| `Q20_CAMERA_HAL` | `camera` for `dev`, `none` for `standard` | `camera`: the camera HAL module `camera.q20` (`devices/classic/android/device/camera/`) under the AOSP camera provider 2.4: the rear and front cameras through the test kernel's V4L2 capture nodes (`q20_cam=v4l2`), raw Bayer turned into preview, YUV and JPEG on the CPU, a small 3A, and the test kernel's torch (`q20_torch=on`) as the rear camera's flash unit and the flashlight tile's torch. Without capture nodes it offers the torch-only camera, without the torch node no camera at all. It also installs the camera features and camcorder profiles for both cameras. `none`: no camera HAL. The `standard` flavour fixes it to `none` (the release kernel has neither the torch nor the capture driver) |
| `Q20_FIRMWARE_IN_IMAGE=true` | off | Puts the staged Wi-Fi and Bluetooth files into the vendor image (bring-up without the installer). `install-device-tree.sh` removes a staged copy from the source tree unless it is run with the same switch. `dev` only: the `standard` flavour fixes it to `false`, the build stops on it and `tools/release/assemble.py` refuses a record that has it or lists one of the four files |
| `Q20_WITH_GMS=true` | off | Adds Google apps, if you staged a package ([`android/gapps/README.md`](../android/gapps/README.md)) |

### Ramdisk

The ramdisk in the boot bundle is made from the built one. `tools/release/assemble.py` does this
itself: it takes the build's `ramdisk.img` as a file and runs `mk-q20-ramdisk.py` (the plain
ramdisk for `standard`, `--debug` for the `dev` flavour). By hand, on the folder that
`android/build/export.sh` wrote:

```sh
python3 -I android/ramdisk/mk-q20-ramdisk.py <folder>/ramdisk.img -o <folder>/boot-ramdisk.img
```

By default this makes the plain ramdisk (the build's, repacked). `--debug` makes the debug
ramdisk of the dev flavour: adb without authorisation, a debuggable system, core services that
no longer reboot the phone when they crash. A phone has only ever been booted with the debug
ramdisk. The result is the file `make-boot-bundle.sh` takes as `BB2DROID_BUNDLE_RAMDISK`.

## Release folder

The installer takes a release folder: one file per role and a `release.json` that describes
them ([`installer/lib/release.py`](../installer/lib/release.py)).
[`tools/release/assemble.py`](../tools/release/README.md) makes one from finished build outputs.
It builds nothing; it checks the inputs against their build records, makes the ramdisk and the
boot bundle for the release, and reads the folder back with the installer's own module before it
gives it its name.

```sh
tools/release/assemble.py --flavour dev --version <version> --out <new folder> \
    --kernel kernel/msm8960/out/q20_android_test_defconfig \
    --ramdisk <ramdisk.img> --system <system.img> --vendor <vendor.img>
```

The BB10-side programs and the app package come from the `out/` folders above, the boot
chooser's scripts from `bb10/boot-chooser/`; `--input ROLE=PATH` names another file. A `dev`
folder has the development boot configuration and a debug ramdisk: use it on your own phone and
do not publish it.

A `standard` folder takes the release kernel (`--kernel kernel/msm8960/out/q20_android_defconfig`),
images built with `BB2DROID_FLAVOUR=standard` and their build record (`--build-record`), and a
boot configuration without the switches the flavour refuses (the USB root shell, the logcat copy,
the `debug` words of `q20_touch=` and `q20_tpad=`, `q20_wdt_max=0`). `default.json` still has
`androidboot.q20.logkmsg=1` and `q20_wdt_max=0`, so `assemble.py` refuses it for `standard`: with
the files of this repository only a `dev` folder can be made today. The README of
`tools/release` lists every check.

### Writing a card

The card is written by the installer, through the phone: `installer/bb2droid install --release
FOLDER` lays out the microSD card that is in the phone and writes `system` and `vendor` to it,
after a typed confirmation. A first installation erases the whole card. Read
[install.md](install.md) first. On one
phone the installer has run once, as an update of a card that already had the layout, followed
by a handoff and an Android boot to the setup wizard; [install.md](install.md) says which steps
have run on a device.

`installer/sdcard/sdcard-write.sh` only computes the layout and the write plan and can apply the
plan to an ordinary file (a card image); it writes to no card, card reader or disk. See
[`installer/sdcard/README.md`](../installer/sdcard/README.md).

## Host tests

None of these needs a phone. `<python>` is a Python 3 with the `unicorn` package.

```sh
# BB10 side
BB2DROID_EMU_PYTHON=<python> bash bb10/common/hosttest/run.sh   # start-up code, link-map check
BB2DROID_EMU_PYTHON=<python> bash bb10/payload/hosttest/run.sh
BB2DROID_EMU_PYTHON=<python> bash bb10/loader/hosttest/run.sh
bash bb10/preserved-memory/hosttest/build-and-run.sh    # last line: HOSTTEST pass=70 fail=0
bash bb10/physmem-read/hosttest/build-and-run.sh        # last line: HOSTTEST pass=69 fail=0
bash bb10/tz-watchdog-state/hosttest/build-and-run.sh   # skipped with a notice without local/stock
sh bb10/boot-chooser/host-test.sh                       # FAIL=0 on every summary line
sh bb10/boot-chooser-app/hosttest.sh                    # last line: app-test PASS=<n> FAIL=0
bb10/autostart-hook/hosttest/run.sh                     # last line: failsafe-test PASS=<n> FAIL=0

# Kernel side (after the kernel builds)
python3 kernel/msm8960/make-atags.py selftest
python3 kernel/msm8960/patch-crumb-addr.py selftest
python3 kernel/msm8960/tz-proto-test.py
python3 kernel/msm8960/check-image.py q20_defconfig
python3 kernel/msm8960/check-image.py --android q20_android_defconfig
python3 kernel/msm8960/check-image.py --android --test q20_android_test_defconfig
python3 kernel/msm8960/check-android-config.py q20_android_defconfig
python3 kernel/msm8960/check-android-config.py --test q20_android_test_defconfig
<python> kernel/msm8960/smp-entry-test.py                # default out/q20_android_defconfig
<python> kernel/msm8960/asid-switch-test.py              # default out/q20_android_defconfig

# Android: flavour definition, flavour.py, ramdisk tool, firmware import, Bluetooth address
# script, install-device-tree.sh, hardware test app manifest (no container, no sources)
android/hosttest/run.sh
devices/classic/android/device/sensors/hosttest/run.sh  # Linux and a C compiler; elsewhere Docker
sh devices/classic/android/device/audio/hosttest/run.sh # audio HAL mixer settings against the card's controls
sh devices/classic/android/device/camera/hosttest/run.sh # torch-only camera HAL; Linux and a C compiler, elsewhere Docker

# Bundle, release folder, installer, tools
python3 bb10/loader/pack-bundle.py selftest
bb10/loader/hosttest/bundle-test.sh                     # needs the payload build
tools/release/hosttest/run.sh                           # needs the payload build
installer/hosttest/run.sh                               # needs ksh and a C compiler; takes minutes
python3 -I installer/sdcard/sdcard.py selftest
bash tools/register-dump/host-test.sh
sh tools/audio-probe/hosttest/run.sh                    # needs ksh
sh tools/modem-probe/hosttest/run.sh                    # needs ksh and dash; about two minutes
sh tools/bluetooth-hci/host-test.sh
python3 -I tools/perf/hosttest/test_perf.py
python3 artwork/boot-picture/host-draw-test.py
```

The loader and payload tests need their builds first (`bb10/payload/build.sh`, then
`bb10/loader/build.sh`); the boot bundle and release folder tests need the payload build, because
they make real boot bundles from made-up inputs. The preserved-memory, physmem-read, tz-watchdog-state and boot chooser
tests run inside containers. `check-android-config.py` checks `q20_android_defconfig` by default
and fails on any test aid; with `--test` it checks the test configuration and lists its test aids
instead of failing on them.

What the tests do not cover: QNX, TrustZone and the phone's hardware. They run the same source
or the same machine code against stand-ins. A pass says the logic is what the code says; whether
that logic is right for the phone was established on the phone.

Of the Android device tree, `android/hosttest/run.sh` checks the files that implement the
flavours (init scripts, `device.mk`, overlays), runs `q20-boot.sh firmware-import` and
`q20-bt-addr.sh` under every POSIX shell it finds, and runs `install-device-tree.sh` against a
fake source tree. `devices/classic/android/device/sensors/hosttest/run.sh` tests the sensors HAL
against a fake sysfs and event FIFOs (it needs Linux and a C compiler; elsewhere it runs itself
in the `bb2droid-kernel-build` image). `devices/classic/android/device/audio/hosttest/run.sh`
checks the configuration of the CAF audio HAL (`audio/`): every control name, enumerated item
and integer of `mixer_paths.xml` against the sound card's control list, the gain caps, that
only the primary output and the primary input may open the card, that no path leads from a
microphone to an output, and the policy module (speaker and built-in microphone); it does not
run the HAL. `devices/classic/android/device/camera/hosttest/run.sh` checks the torch-only
camera HAL (`camera/`): its static configuration in Python, and its torch logic in C against a
fake kernel (Linux and a C compiler; elsewhere the `bb2droid-kernel-build` image); it does not
run the camera service. The other HALs and services of the device tree have no host test. Of the autostart
hook, only the boot-loop failsafe has a host test; its forwarding and the invocation do something
only inside the stock process on the phone.

## Reproducibility

The BB10-side programs and the kernel are built to be reproducible. The kernel build fixes the
builder identity, the build number and the time stamp; the BB10 builds use fixed time stamps.
That the same inputs on the same Docker image give byte-identical outputs was shown, by building
twice from empty output folders, for the BB10-side programs and for the kernel built from
`q20_defconfig`. For `q20_android_defconfig` and `q20_android_test_defconfig` it was shown by an
incremental build and a clean build in another build folder: `zImage`, `Image`, `vmlinux`,
`System.map`, `kernel.config` and `build-info.txt` were identical. All of this on one host.

Expected hashes are not listed here because they change with every change to the source. Each
build writes a `.sha256` file next to its output, and the kernel's `build-info.txt` records the
base commit, a hash of the applied series and the `zImage` hash.

A kernel built on another host architecture or another image is not expected to match byte for
byte. The Android build is not reproducible in this sense.
