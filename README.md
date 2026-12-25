<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# bb2droid

> bb2droid is closer to a proof of concept than a finished product: it tries to run the newest
> Android that devices based on BlackBerry 10 can carry. All of its code and documentation were
> written with a large language model (LLM). Where you can, have an AI assistant read the
> documentation and explain it to you rather than reading it on your own.
>
> Features for everyday use are still being added. Everyday use is the goal, but it is not
> certain that it can be reached, so do not expect too much.

bb2droid runs Android 12L (LineageOS 19.1, 32-bit ARM) natively on the BlackBerry Classic. The
phone still boots BlackBerry 10 from its internal storage. A loader running under BB10 then stops
QNX and hands the CPU to a Linux 3.4 kernel, and Android starts from a microSD card. This is called
the handoff. Nothing is flashed: the boot chain, the firmware and BB10 itself stay as they are, and
a restart, or a forced reset if Android hangs, brings BB10 back.

How it works: [docs/architecture.md](docs/architecture.md).

## Supported devices

| Device | Firmware | State |
|---|---|---|
| BlackBerry Classic (Q20), model SQC100-1 | BB10 10.3.3.3216 | Supported. The only device this has run on |
| Other Classic models, other firmware versions | | Not supported, not tested. Several values are tied to this exact firmware build |
| Other BB10 phones (Q10, Z10, Z30, Passport, …) | | Not supported. The repository layout is prepared for more devices: see the [porting checklist](docs/porting.md) |

## Status

Details, and how each item was observed: [docs/status.md](docs/status.md).

The rows marked working were observed with the kernel built from `q20_android_test_defconfig`.
That is a development kernel: it opens a root shell on the USB port when it is started without a
ramdisk, it has `/dev/mem`, and it logs the first key and touch events
([docs/security.md](docs/security.md)). The release kernel, `q20_android_defconfig`, has the same
drivers without those test aids and is what `bb10/loader/make-boot-bundle.sh` takes by default.
It builds and passes its static checks, but has not been booted on a phone yet. Both have the GPU
microcode built in. One phone now runs the hardened configuration
([docs/security.md](docs/security.md)) in the form meant for daily use: the test configuration
built with the fragment `kernel/msm8960/hardened.config`, without those three aids, with SELinux
enforcing and the user data encrypted.

| Feature | State | Notes |
|---|---|---|
| Handoff from BB10 to Linux, both CPU cores | working | |
| AP, PMIC and TrustZone watchdogs serviced by Linux | working | |
| Android boots to the launcher from the microSD card | working | About one minute; about three minutes on the first boot |
| Starting Android from the phone (boot chooser app) | working | BB10 boots as usual; Android starts when you ask for it in the app |
| Chooser dialog and automatic start at power-on | partly | Off by default. Android writes the success marker only with the marker key; the installer leaves the key on the card and Android takes it at boot, seen on one phone. Automatic start itself has not been verified end to end (see [docs/status.md](docs/status.md)) ([#3](https://github.com/meowingwhitey/bb2droid/issues/3), [#4](https://github.com/meowingwhitey/bb2droid/issues/4)) |
| Return to BB10 | working | By restarting Android. Power-off from Android is untested ([#9](https://github.com/meowingwhitey/bb2droid/issues/9)) |
| Display, backlight, boot picture | working | The screen must be on at the handoff; with the screen off the panel stays dark ([#7](https://github.com/meowingwhitey/bb2droid/issues/7)) |
| GPU (Adreno 225) | working | Needs the proprietary driver, which you fetch yourself. Software rendering without it |
| WebView (browser, web pages in apps) | partly | Changed so that it draws on the GPU and plays video, and kept as the only WebView; WebGL is off. On one phone the built-in browser has shown a page; drawing on the GPU and video were not recorded. Without the change pages draw in software and video stays black |
| Touch screen, keyboard, trackpad, keyboard light | working | |
| Wi-Fi | working | Needs firmware from your own phone, which the installer copies on the phone (this way of getting it has not run on a phone yet) |
| Bluetooth | partly | On/off and use observed with an earlier build. Now in the default build and off until the user turns it on; not yet run on a phone in this form ([#60](https://github.com/meowingwhitey/bb2droid/issues/60)). Audio over Bluetooth untested |
| Vibration | working | |
| Sensors | partly | Values are reported. Orientation and proximity threshold are not calibrated; holster sensor untested ([#44](https://github.com/meowingwhitey/bb2droid/issues/44)) |
| Battery level, voltage, temperature | working | Read-out only |
| Charging control | not working | The charger runs on the limits BB10 left in the PMIC. Linux applies no temperature limits ([#24](https://github.com/meowingwhitey/bb2droid/issues/24)) |
| Thermal read-out | partly | Sensor values are uncalibrated ([#25](https://github.com/meowingwhitey/bb2droid/issues/25)) |
| microSD (system, vendor, user data) | working | After a handoff BB10 can report the memory card as full although nothing is on it; no fix yet ([docs/status.md](docs/status.md), known defects) |
| Internal storage (eMMC) | not used | By design, not a defect. Linux never registers it |
| USB | partly | Observed on one phone: the development serial shell, and adb with authorisation as the user shell (hardened boot configuration). Twice on 2026-12-20 the link came back only after the cable was plugged in again; the cause has not been looked into. MTP is untested ([#37](https://github.com/meowingwhitey/bb2droid/issues/37), [#29](https://github.com/meowingwhitey/bb2droid/issues/29)) |
| Lock screen | partly | PIN and password work. Swipe lock is not available in `dev` images; `standard` images keep the stock lock screen, not verified on a phone ([#45](https://github.com/meowingwhitey/bb2droid/issues/45)) |
| Suspend | not working | The kernel is held awake. The power key turns the screen off only ([#23](https://github.com/meowingwhitey/bb2droid/issues/23)) |
| Speaker, microphone, headset | not working | `dev` images carry an audio HAL for the speaker and the handset microphone (test kernel only); the speaker has played on a phone, the microphone has not run through the HAL yet; no headset ([#40](https://github.com/meowingwhitey/bb2droid/issues/40), [#41](https://github.com/meowingwhitey/bb2droid/issues/41), [#63](https://github.com/meowingwhitey/bb2droid/issues/63)) |
| Calls, SMS, mobile data | partly | `dev` images built with telephony, with the test kernel only. On one phone with a SIM: registration on LTE and 3G, mobile data, calls out and in with audio through the earpiece, an SMS received and one sent. No VoLTE, no emergency calls, no airplane mode. On BB10, set your carrier's LTE APN first ([android/README.md](android/README.md)) ([#42](https://github.com/meowingwhitey/bb2droid/issues/42)) |
| GPS | not working | Depends on the modem ([#42](https://github.com/meowingwhitey/bb2droid/issues/42)) |
| Camera, flash | partly | `dev` images with the test kernel: preview of both cameras and stills seen on the phone with the Q20 Camera Test app; rear stills only at the preview size; the rear camera's colours are right in the camera app's preview since a fix of 2026-12-20 (stills not checked); focus by itself, a faster preview and 8 MP stills seen on a phone with the OV8835 under Android 11, not yet with 12L; torch from Quick Settings not yet run on a phone ([#43](https://github.com/meowingwhitey/bb2droid/issues/43), [#79](https://github.com/meowingwhitey/bb2droid/issues/79)) |
| Notification LED | partly | Needs `q20_led=on` on the command line, which `hardened.json` and `default.json` have and `development.json` has not. Seen on one phone with the hardened configuration: blue while the camera is in use and off when it closes, and the colours of the hardware test app; a green blink with the screen off once, on an earlier build of the driver. Not seen: the light for the microphone, the LED going dark at a restart ([#26](https://github.com/meowingwhitey/bb2droid/issues/26)) |
| NFC, FM radio, video out | untested | No support written |
| SELinux enforcing | partly | Permissive with the default and the development boot configuration. Enforcing from boot with the hardened one, seen on one phone ([docs/security.md](docs/security.md)) ([#35](https://github.com/meowingwhitey/bb2droid/issues/35)) |
| Encryption of user data | partly | `/data` is plain ext4 on the card unless you start encryption in Settings; that has worked on one phone, once, on a nearly empty `/data`, and the phone has started from it since. Three times there the password prompt said "Decryption unsuccessful" after the right password; each time a restart and the same password opened the data, and it is not known whether a later change ended that ([docs/data-encryption.md](docs/data-encryption.md), [#38](https://github.com/meowingwhitey/bb2droid/issues/38)) |
| Google apps | untested | Optional, from a package you supply. Worked in earlier builds. The release folder that runs on the maintainer's phone has them; see [docs/status.md](docs/status.md) for what has booted |

## Risks

Read this before you do anything to a phone.

- **You can lose the phone.** The handoff runs privileged code on hardware it was not made for.
  The project writes nothing to the boot areas, the OS partitions or the modem calibration data.
  It has run on one phone only, which is no guarantee for yours. Rooting the phone, which this
  project requires and does not do for you, reflashes the OS image and carries its own risk.
- **You will lose data.** Rooting with AutoRoot wipes the phone. The microSD card is erased and
  repartitioned. BB10 can no longer use the card for its own files while it holds Android.
- **Charging is not managed by Android.** Linux does not control the charger and applies no
  battery temperature limits. Do not leave the phone charging unattended while it runs Android.
- **Security is weak, on both sides.** A phone rooted with AutoRoot lets any BB10 app become
  root, and it stays that way. The Android image is a `userdebug` build, SELinux is permissive
  except with the hardened boot configuration, and user data on the card is not encrypted unless you start encryption yourself. `dev` images are signed with the public AOSP test
  keys; a `standard` image, signed with the builder's own keys, has not been built yet. The
  development boot configuration opens a root shell on the USB port without authentication. See
  [docs/security.md](docs/security.md).
- **Not reversible by this project:** rooting. Returning to an unrooted phone means reflashing
  stock firmware, which this project does not automate and has not tried. What bb2droid itself
  places on the phone can be removed again: [docs/removal.md](docs/removal.md).
- **No emergency calls.** While Android runs, the phone cannot make emergency calls. Other calls,
  SMS and mobile data work only in `dev` images built with telephony, with the test kernel, and
  have been tried on one phone. Without such an image the phone cannot make or receive calls.

## Getting started

- Installing: [docs/install.md](docs/install.md). An installer exists (`installer/bb2droid`). It
  is tested against a fake phone. On one phone it has run as an update of an existing card,
  followed by a handoff and an Android boot to the setup wizard; as a first installation
  through its window (2026-12-19), after which Android booted to the launcher; and twice as an
  update over that installation, which wrote only the 61 MiB that had changed and kept the
  Android user data. Removal (`installer/bb2droid uninstall`) has run once on that phone.
- One command from a prepared phone in BB10 to Android booting, `installer/bb2droid go`:
  [docs/install.md, "Quick start"](docs/install.md#quick-start-one-command). It has run on one
  phone once, started from the installer's window; as corrected after that run, only against
  the fake phone.
- Installing from a release zip on a Mac, by double-clicking the launcher in it:
  [docs/install.md, "From a release zip"](docs/install.md#from-a-release-zip-macos). Releases are
  to be published that way; none has been yet, and the zip and its launcher have run only
  against the fake phone.
- Building from source: [docs/building.md](docs/building.md).

## Project state

Pre-release. The repository is public; no release has been published yet, so there are no
images to download. On one phone the installer has installed bb2droid, as an update and, on
2026-12-19, as a first installation, and the phone has gone through the handoff and booted
Android ([docs/install.md](docs/install.md) says which steps have run on a device). Uninstalling has run
once on that phone, with an earlier version of the installer (before the firmware area and the
hook failsafe were added). On 2026-12-20 that phone was in the form meant for daily use: the
hardened configuration with SELinux enforcing, the user data encrypted, USB debugging and the
developer options off, and on the BB10 side `/var/addons` locked
([tools/hardening](tools/hardening/README.md)). The BB10-side programs and the kernel build and pass their host tests.
The Android images that ran on that phone were built from this tree with the documented scripts, as
incremental builds; a fresh sync and clean build has
not been run. Built and tested on the computer only, never run on a phone: the release kernel
configuration, the `standard` image flavour, the
autostart hook's boot-loop failsafe, the Wi-Fi and Bluetooth files taken from the card's firmware
area, Bluetooth in the default build, the test kernel's audio codec probe, and the speaker's audio
HAL in `dev` images. The first release
will be `v0.1.0`.

## Repository layout

| Path | Contents |
|---|---|
| `bb10/` | What runs under BB10: the loader, the payload, the boot chooser and its app, the autostart hook, helper tools |
| `kernel/msm8960/` | The Linux 3.4 kernel as a pinned base commit plus a patch series, with its build and checks |
| `android/` | The LineageOS 19.1 build environment, manifests, carried patches, ramdisk tool, and a host test of the flavours (`android/hosttest/`) |
| `devices/classic/` | Everything specific to the Classic: Android device tree, BB10-side profile, boot configurations, hardware tables, and `android/flavours.json`, the definition of the `standard` and `dev` flavours that the Android build and the release assembly read |
| `devices/_template/` | Skeleton for another device |
| `installer/` | The installer and uninstaller (`installer/bb2droid`), run on a computer; `installer/sdcard/` holds the card layout and write plan |
| `tools/release/` | Release assembly: checks finished build outputs and makes the folder the installer installs from |
| `tools/perf/` | Performance measurements on a phone (boot, app launch, scrolling, memory, CPU, battery) and the computer-side summaries. Developer tool, not supported |
| `tools/` (other folders) | Developer tools. Not needed to run Android, not supported |
| `artwork/` | The boot picture and its generators |
| `docs/` | Documentation |
| `LICENSES/` | Licence texts |

Build inputs that cannot be redistributed live in a git-ignored `local/` folder that you fill
yourself; [docs/building.md](docs/building.md) lists them.

## Licence

- The project's own code, scripts and documentation, and the Android device tree: Apache-2.0.
- The kernel patch series in `kernel/msm8960/patches/`: GPL-2.0-only.
- A patch against another project (`android/patches/`) is under that project's licence.
- Files adapted from other work keep their original notices.

Every source file carries an SPDX identifier or the notice of the work it was adapted from. See
[LICENSE](LICENSE), [LICENSES/](LICENSES/), [NOTICE](NOTICE) and
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The repository contains no BlackBerry firmware,
no GPU driver, no Wi-Fi or Bluetooth firmware and no Google apps.

## Unofficial project

bb2droid is an independent, unofficial project. It is not affiliated with, endorsed by or
supported by BlackBerry Limited, the LineageOS project, Google LLC or Qualcomm. It comes with no
warranty; you use it at your own risk.

BlackBerry and BlackBerry Classic are trademarks of BlackBerry Limited. Android is a trademark of
Google LLC. LineageOS is a trademark of LineageOS LLC. Qualcomm and Adreno are trademarks of
Qualcomm Incorporated. Linux is a trademark of Linus Torvalds. QNX is a trademark of BlackBerry
Limited. All other names belong to their owners and are used here only to identify the hardware
and software involved.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security problems as described in
[SECURITY.md](SECURITY.md), not in public issues.

## Credits & Acknowledgements

bb2droid stands on the work of many others. Thank you to:

**Foundations**

- **The Android Open Source Project** – the operating system, and the gralloc module the
  Classic's graphics buffer modules are adapted from.
- **LineageOS** – LineageOS 19.1, and the kernel base tree
  [`LineageOS/android_kernel_sony_msm8x60`](https://github.com/LineageOS/android_kernel_sony_msm8x60).
- **LineageOS-UL** – the forks that keep Android 12L running on a 3.4 kernel without eBPF, and
  the base manifest this build syncs from.
- **The Linux kernel community, Qualcomm / Code Aurora Forum and Sony** – Linux 3.4 and the
  MSM8960 platform, PMIC, display, kgsl and bcmdhd drivers the Classic board support builds on.
- **followmsi** – the MSM8960 display, audio and media HALs for LineageOS 19.1 used by this build,
  and the Nexus 7 (flo) trees that served as the reference for a 3.4-kernel device on 12L.

**Authors of carried Android patches**

- **Roman Stratiienko** – the two `frameworks/base` changes that turn off the stretch overscroll
  and the patterned ripple, effects an Adreno 225 cannot afford.
- **Masahiro Yamada** – the kbuild change that creates the kernel output directory, without
  which the Android build cannot build a 3.4 kernel.
- **Duy Truong** – bracket checking in `SQLiteTokenizer`, needed by current LineageOS providers.
- **Danny Lin** – the app signature spoofing change (forward-ported from work by gudenau). It is
  carried here only so that the build can take it out again.

**BlackBerry 10 groundwork**

- **AutoRoot ([bb10.root.sx](https://bb10.root.sx))** – root access on BB10, which everything
  here starts from, and its add-on start mechanism that the boot chooser uses.
- **[`bb10mt`](https://github.com/bb10root/bb10mt)** – the flashing tool used to root the phone.
- **Preservers of the BlackBerry 10 Native SDK** – the SDK is no longer offered by its maker; the
  BB10-side programs are built against its headers and libraries.

**Binaries and assets** (none are in this repository)

- **Qualcomm** – the Adreno 225 user-space driver and microcode.
- **AdrianDC** – the public Sony vendor repository from which the driver is fetched at pinned
  commits.
- **linux-firmware** – the two Adreno 225 microcode files built into the kernel, with redistribution terms.
- **MindTheGapps** – the optional Google apps package.
- **The DejaVu fonts project, Bitstream and Tavmjong Bah** – the typeface the boot chooser app's
  bitmap font is rendered from.
- **Google** – the Android robot in the boot picture and the app icon. The Android robot is
  reproduced or modified from work created and shared by Google and used according to terms
  described in the Creative Commons 3.0 Attribution License.

**Tools**

- **iw (Johannes Berg and contributors), libnl, wpa_supplicant (Jouni Malinen and
  contributors)** – the Wi-Fi diagnostics ramdisk.
- **BusyBox** – the shell of the test kernel's built-in ramdisk.
- **The Android NDK (LLVM/clang), GNU binutils and GCC 4.9** – the toolchains: clang compiles the
  BB10-side programs, binutils links them, GCC builds the kernel.
- **Unicorn** – the CPU emulator that runs the loader's and the payload's machine code in the
  host tests. **Pillow** – font and picture generation.

**Knowledge**

- **stanw47, *Blackberry-Classic-Research*** – public notes on the Classic's hardware and BB10
  internals.
- **BBAndroids, balika011 and Guizmox** – LineageOS on the BlackBerry Passport: proof that BB10
  hardware can run Android natively.
- **xerpi (vita-baremetal-loader), fail0verflow (ps4-kexec), linux-3ds, linux-wiiu, the
  kexec-hardboot authors, Open Surface RT and mainline4lumia** – prior art in leaving a vendor
  operating system for Linux. No code was taken.
- **aimindseye (SableOS for the Zinwa Q25)** – the idea of scroll keys in the key character map,
  re-implemented here.
- **Solder Party** – the BBQ20KBD schematics, a reference for the keyboard module.
- **Maintainers of 3.4-kernel device trees on Android 12L** (Samsung klte and jf, HTC and Sony
  MSM8960 devices, Exynos 4412 devices) and **phhusson** – configuration choices for old kernels.
- **postmarketOS and the mainline MSM8960 and freedreno developers** – the state of mainline
  support for this SoC and GPU.
- **CrackBerry and XDA forum members** – threads on BB10 firmware and failure modes that shaped
  this project's safety rules.

Licences and required notices of third-party components are in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
