<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Status

What works on the BlackBerry Classic (SQC100-1, BB10 10.3.3.3216), how each item was observed,
and the known defects. The short form is the table in the [README](../README.md).

## How to read this page

**State**

- **working**: does what it should in normal use.
- **partly**: works with a restriction or a known defect, named in the notes.
- **not working**: no support written, or written and not functional.
- **untested**: code exists, but its behaviour has not been observed.

Two rows fall outside these four. "not used" (the internal eMMC) marks something left out by
design. A row with an empty state cell states a fact and is not a feature.

**Observed**

- **device**: seen on the phone.
- **host test**: covered by tests that run on the build host against stand-ins, not on the phone.
- **not verified**: neither.

Two limits apply to every "device" entry on this page:

1. All observations come from one phone.
2. They were made with builds that preceded a rename of tool names, on-phone paths, environment
   variables and header magic numbers. The current tree builds, and its BB10-side programs and
   kernel pass their host tests. Compared with the kernels built before the rename, the kernel
   built from `q20_defconfig` is identical, the one from `q20_android_defconfig` differs in one
   line-number constant of a warning macro and in the build ID, and the one from
   `q20_android_test_defconfig`, the configuration that ran on the phone, differs in two such
   constants and in the build ID. The Android images were rebuilt from the current tree, as an
   incremental build on a source checkout made before the rename. Since the rename, one phone has run the installer once, followed by a handoff and an
   Android boot to the setup wizard ([install.md](install.md) says which steps); the rows below
   were not checked again in that run.

The rows marked working were observed with the kernel built from `q20_android_test_defconfig`
and the command line that is now `devices/classic/boot/development.json`, in `dev` images with
the debug ramdisk. That is a development kernel: it opens a root shell on the USB port when it is
started without a ramdisk, it has `/dev/mem`, and it logs the first input events
([security.md](security.md)). The release kernel, `q20_android_defconfig`, has the same drivers
without those test aids and is what `bb10/loader/make-boot-bundle.sh` takes by default; it has
not been booted on a phone. Nothing on this page was observed with it, with a `standard` image
or with the plain ramdisk.

Calls, SMS and mobile data were tried with a SIM card in that phone, in `dev` images built with
telephony and the test kernel. No other row needs a SIM.

## Handoff and boot

| Feature | State | Observed | Notes |
|---|---|---|---|
| Handoff: stop QNX on both cores, MMU and caches off, enter the kernel | working | device, host test | The loader's and the payload's machine code also runs under a CPU emulator in the host tests |
| AP watchdog under Linux | working | device | Reprogrammed and petted by the kernel. With `q20_wdt_max=0` a hung Android with a live kernel is never reset |
| PMIC watchdog under Linux | working | device | Paused by the boot chooser before the launch, armed again and petted by the kernel |
| TrustZone watchdog under Linux | working | device | Runs of several hours. Tied to this exact firmware build |
| Second CPU core | working | device, host test | Released from the park page at kernel start. Cannot be taken offline again |
| Kernel log and handoff trace readable after a reset | working | device | In preserved memory, read from BB10 |
| Android boots to the launcher | working | device | About one minute with an existing data partition; about three minutes on first boot |
| Setup wizard | working | device | |
| Boot picture and boot animation | working | device | |
| Start from the phone with the boot chooser app | working | device, host test | The chooser's logic runs against a fake phone tree in the host tests |
| Chooser dialog at boot, with countdown | partly | device (dialog), host test | Automatic start has not been verified end to end. Android does not write the success marker, so after two launches the chooser stops starting Android by itself and only asks |
| Autostart hook's boot-loop failsafe | untested | host test | After three starts in a row that did not stay up ten minutes the hook stops starting the boot chain; Volume Down held at boot skips one start. The counting, the limit, the skip key and the root side's confirmation are tested on the computer; none of it has run on a phone. The installer places the hook only on request |
| Marker files between Android and the boot chooser | not working | host test (BB10 side) | The BB10 side is implemented. Nothing in the Android image writes or reads the markers |
| Return to BB10 by restarting Android | working | device | A restart is a watchdog reset |
| Power-off from Android | untested | not verified | |
| Handoff with the screen off | not working | device | The framebuffer registers but the panel stays dark. The boot chooser wakes the screen before the launch |
| The wait before a launch | partly | device | The boot chooser waits for the stock TrustZone watchdog pet, up to one or two periods of eight minutes |
| Boot with `devices/classic/boot/default.json` | untested | not verified | No phone has been booted without the USB serial shell switch |
| Boot with the release kernel (`q20_android_defconfig` with the Classic's drivers) | untested | host test | Builds; `check-image.py --android` and `check-android-config.py` pass, and the second core's entry code passes under the emulator. Never booted on a phone |
| Boot with the plain ramdisk (default of `android/ramdisk/mk-q20-ramdisk.py`) | untested | not verified | Every boot so far used the debug ramdisk |

## Display and graphics

| Feature | State | Observed | Notes |
|---|---|---|---|
| Panel (720×720, DSI command mode) | working | device | Taken over as BB10 left it; no panel reset |
| Page flipping at 60 Hz | working | device | |
| Backlight | working | device | Through the lights HAL |
| GPU rendering (Adreno 225) | working | device | With the proprietary user-space driver, which is not in this repository, and microcode built into the kernel (observed with the test kernel). The kernels no longer build in `a225p5_pm4.fw`, which the Classic's chip id does not select; such a kernel has not run on a phone yet. Per-process GPU page tables are on. GPU clock 192 MHz |
| Software rendering | working | device | The fallback without the driver. Slow |
| WebView on the GPU (browser, web pages in apps, video) | untested | host test | The stock WebView (Chromium 158) refuses an OpenGL ES 2.0 context for its GPU information, so every WebView draws in software and video stays black while its sound plays (seen on the phone). The image's WebView is changed to allow ES 2.0 and is the only WebView provider, so Google's WebView cannot replace it (`devices/classic/android/device/webview`). WebGL, WebGL 2 and WebGPU are off for web pages. Not yet run on a phone. Each WebView update needs the change made again |
| Display and GPU IOMMU | not working | device | Switched off; the GPU uses its own MMU |
| Display interrupt masks | partly | not verified | Written without a lock on SMP. Found by review; no failure observed |

## Input

| Feature | State | Observed | Notes |
|---|---|---|---|
| Touch screen | working | device | |
| Keyboard | working | device | All keys, including the top-row keys, tested with the hardware test app |
| Keyboard backlight | working | device | |
| Trackpad | working | device | |
| Power and volume keys | working | device | The middle volume key toggles silent mode |
| Assignable special keys (key-mapping app) | working | device | Runs through a root helper; see [security.md](security.md) |
| Typing on the home screen opens app search | working | device | A launcher patch |
| Lock screen | partly | device | PIN and password work. In `dev` images swipe lock is switched off by a device overlay and cannot be chosen. `standard` images leave that overlay out and keep the stock lock screen; not verified on a phone |

## Connectivity

| Feature | State | Observed | Notes |
|---|---|---|---|
| Wi-Fi (BCM4334) | working | device | Association, DHCP, DNS, HTTP. Needs firmware and calibration data from your own phone. The firmware and calibration file come from the phone's own BB10: the installer copies them into the card's firmware area, Android checks them against `/vendor/etc/q20-firmware.txt` at boot and places them in a read-only tmpfs. Not yet run on a phone in this form (before: files in the vendor image). Uses a locally administered address generated on the phone. Regulatory power limits and LTE coexistence are not configured. The driver is a debug build and the supplicant logs verbosely |
| Wi-Fi tethering | untested | not verified | Out of scope so far |
| Bluetooth (BCM4334, UART) | partly | device | In the default image (`Q20_WITH_BLUETOOTH` on), radio off after a fresh installation. Patch file from the card's firmware area; without a valid one libbt runs the chip on its ROM firmware (quality unknown). Seen working once with the patch (on, used, off), with an earlier build that had the patch file in the vendor image; pairing, data and LE not recorded. The default-on image and the patch from the firmware area have not run on a phone ([#60](https://github.com/meowingwhitey/bb2droid/issues/60)) |
| Bluetooth audio | untested | not verified | The A2DP software path is configured. Besides it, only the speaker of `dev` images |
| USB serial shell | working | device | Development boot configuration and `dev` images only; a `standard` image never starts it (not verified on a phone). Root, no authentication |
| adb, MTP | untested | not verified | The init rules exist. Never used with the USB serial switch off |
| USB host | not working | not verified | |
| Mobile network: calls, SMS, data | partly | device, host test | `dev` images built with `Q20_WITH_TELEPHONY=true`, with the test kernel and `q20_modem=data` (or `dataearly`); SMS and calls also need `q20_modem_allow=wms,voice`, which `development.json` does not carry, and a call's audio `q20_audio_voice=on`. Seen on one phone: the SIM loads, the phone registers on LTE and on 3G, and mobile data works on both (round trip about 75 ms on LTE). Calls went out and came in, from LTE by circuit-switched fallback, with audio both ways through the earpiece; the call volume keys change the codec's gain. An incoming SMS was delivered and a reply sent. Mobile data waits for `setprop vendor.q20.ril.data on` (`ril.prop`). The modem's LTE attach uses the APN set on BB10: with one the network does not know, the network refuses LTE and the phone stays on 3G ([android/README.md](../android/README.md)). Not possible: VoLTE (no IMS), emergency calls (refused by the RIL), airplane mode (radio power off is refused). The RIL also runs against a simulated modem in the host tests. Without such an image Linux does not use the modem. `tools/modem-probe` is a read-only check of the modem's shared-memory state before and after the handoff. On BB10 a modem without a SIM showed no change in any watched value over 36 minutes, so the probe can detect crash or stop markers after the handoff but cannot prove the modem alive |
| GPS | not working | | Depends on the modem |
| NFC, FM radio, video out | untested | | No support written |

## Power

| Feature | State | Observed | Notes |
|---|---|---|---|
| Battery level, voltage, temperature, presence | working | device | Read-out matched BB10's |
| Charging | partly | device | The battery charges: the charger keeps running on the limits BB10 left in the PMIC |
| Charging control | not working | | Linux does not program the charger and applies no temperature bands. Not shown to be safe for long, unattended charging. The intended limits are tabulated in `devices/classic/hardware/charge-limits.tsv` |
| Low-voltage and over-temperature shutdown | untested | not verified | Implemented in the battery and thermal board code; never triggered |
| Thermal sensors | partly | device | Values are read; the calibration offsets are guesses |
| CPU frequency scaling | not working | device | Both cores stay at the clock BB10 left, measured at about 1.5 GHz |
| Suspend | not working | | The kernel holds a wakelock and refuses suspend. The power key turns the screen off and locks |

## Storage

| Feature | State | Observed | Notes |
|---|---|---|---|
| microSD: system, vendor, user data | working | device | DMA transfers with a fallback to programmed I/O. User data persists across boots |
| Encryption of user data | not working | | Plain ext4. The kernel has no support for file-based encryption |
| Internal eMMC | not used | | By design, not a defect. The controller is never registered |
| Card written by the installer, through the phone | partly | device, host test | One phone, once: an update that replaced system and vendor on a card that already had the layout. A first installation that erases a whole card has run only against the fake phone of the host test. Cards are not written through a card reader on the computer |
| TRIM / discard | untested | not verified | |

## Sensors and feedback

| Feature | State | Observed | Notes |
|---|---|---|---|
| Accelerometer, gyroscope, magnetometer | partly | device, host test | Values move. Axis orientation is not verified. The gyroscope feature is declared (`android.hardware.sensor.gyroscope`). The magnetometer's calibration attribute (`cal`, with the chip serial) is readable by root only. The sensors HAL has a host test against a fake sysfs; the feature declaration and the root-only attribute have not run on a phone |
| Light, proximity | partly | device | Values move. The proximity threshold is not calibrated |
| Holster (hall) switch | untested | not verified | The input device registers |
| Vibration | working | device | |
| Notification LED | not working | | No kernel driver in the series |

## Audio and camera

| Feature | State | Observed | Notes |
|---|---|---|---|
| Speaker | untested | not verified | `dev` images: the CAF audio HAL plays to the speaker at 48 kHz through the test kernel's sound card (development boot configuration, `q20_audio=play`); not yet run on a phone. The kernel side has played test tones on a phone at 16 and 48 kHz. Fixed codec gains; Android's volume is applied in software. `standard` images: a stub HAL, no sound (the release kernel has no sound card) |
| Microphone | untested | not verified | `dev` images: the CAF audio HAL records from the handset microphone, mono at 48 kHz, with a fixed gain (+10 dB digital); not yet run on a phone. The kernel side (patches 0094/0095) has recorded speech and taps on a phone. No second microphone, no echo or noise processing of its own (apps bring theirs) |
| Earpiece | partly | device | Calls only: `dev` images with the voice property (`audio/voice.prop`) and a test kernel booted with `q20_audio_voice=on`. A call's audio was heard both ways, and the HAL wrote the call volume to the codec's digital gain (seen in the log). The gains are a starting value |
| Headset jack and detection | not working | | |
| Torch (flashlight tile) | untested | not verified | `dev` images with a test kernel booted with `q20_torch=on` (in `development.json`): the flashlight tile of Quick Settings switches the torch through the camera HAL (it is also the rear camera's flash); not yet run on a phone. The kernel side has lit the torch on a phone at BB10's level; it switches it off by itself after at most 300 s. `standard` images: no torch |
| Camera | partly | device | `dev` images with a test kernel booted with `q20_cam=v4l2`: rear (8 MP, autofocus, the torch as flash) and front (2 MP) cameras through the kernel's raw capture nodes; preview, YUV and JPEG are made on the CPU (no camera ISP), with a small auto exposure, white balance and contrast autofocus. On the phone, with the Q20 Camera Test app: preview of both cameras upright, stills from the front camera at 1612x1208, stills from the rear camera at the preview size only. The rear's 3280x1852 still buffer is refused by the contiguous allocator (a busy page in the CMA area), and the HAL falls back to the preview mode; before kernel patch 0135 this refusal ended in a kernel panic. The stock camera app does not fit the square screen and offers the rear camera only. Video not tried. Without the capture nodes, `dev` images list the torch's camera only, which cannot be opened. `standard` images: no camera |

## Android system

| Feature | State | Observed | Notes |
|---|---|---|---|
| SELinux | not working | device | Permissive. The build ignores neverallow checks |
| Verified boot | not working | | None. The boot state is reported as `orange` |
| Build type | | | `userdebug`. `dev` images are signed with the public AOSP test keys; `standard` images with the builder's own keys, which the build requires. No `standard` image has been built yet |
| Google apps (MindTheGapps) | untested | device (earlier builds) | Sign-in, Play Store and app installs worked, and the account survived restarts. Off by default; you supply the package |
| Third-party messaging apps | untested | device (start only) | Apps install and start. Message delivery and push notifications were not confirmed |
| Hardware test app | working | device | `tools/hwtest-app`, in every image of both flavours as `/vendor/app/Q20HwTest`, built by the Android build. Run on a phone as a separately installed APK; the copy the Android build makes has not been run on a phone yet |

## Builds and tests

| Item | State | Notes |
|---|---|---|
| BB10-side programs build | working | Built twice from empty output folders with identical results |
| Kernel builds, three configurations | working | Building twice, in separate build folders, gave identical output for each of the three, on one host |
| Host tests | working | All pass on the maintainer's host. The `tzwdt-state` test needs three stock files from your own phone and is skipped without them |
| Android build from this tree | partly | Incremental builds only, on a source checkout made before the rename. Images from such a build booted to the setup wizard on one phone. Later `dev` builds with the flavour definition, signed through the key-folder path with the public AOSP test keys (`BB2DROID_SIGNING_KEYS=aosp-test`), wrote their build record; their images have not been booted. A fresh sync and a clean build have not been run |
| `standard` image (own keys, plain ramdisk, no USB root shell, no logcat copy, stock lock screen and setup wizard) | untested | Not built yet. Its rules are enforced by the build and by `tools/release/assemble.py` and checked by host tests only. `default.json` still has two switches that `assemble.py` refuses for it (`androidboot.q20.logkmsg=1`, `q20_wdt_max=0`) |
| Docker images from the Dockerfiles in this tree | untested | |
| Installer | partly | `installer/bb2droid`. On one phone, once: an installation as an update of an existing card (`dev` flavour), then a handoff and an Android boot to the setup wizard. Uninstalling has run once on that phone (an earlier installer version); a first installation has run only against a fake phone in the host test |
| Release assembly | working | `tools/release/assemble.py` makes the installer's release folder from build outputs; host test. With today's inputs only a `dev` folder can be made: a `standard` one needs a `standard` image with its build record and a boot configuration without the refused switches |
| Released images | | None yet |

## Known defects, in one list

1. The Android side of the card markers is missing, so automatic start disables itself after two
   launches ([#3](https://github.com/meowingwhitey/bb2droid/issues/3); unattended start:
   [#4](https://github.com/meowingwhitey/bb2droid/issues/4)).
2. A handoff with the screen off leaves the panel dark
   ([#7](https://github.com/meowingwhitey/bb2droid/issues/7)).
3. Only the test kernel configuration has booted Android. It has `/dev/mem`, a built-in root
   shell for the case that no ramdisk is passed, and the input event log. The release
   configuration `q20_android_defconfig` has the same drivers without them and is the boot bundle
   script's default, but has not been booted on a phone
   ([#13](https://github.com/meowingwhitey/bb2droid/issues/13),
   [#14](https://github.com/meowingwhitey/bb2droid/issues/14)). Both have proprietary microcode
   built in ([#15](https://github.com/meowingwhitey/bb2droid/issues/15),
   [#16](https://github.com/meowingwhitey/bb2droid/issues/16)).
4. Every boot so far used the debug ramdisk. The ramdisk tool now makes the plain ramdisk by
   default; no phone has been booted with it
   ([#31](https://github.com/meowingwhitey/bb2droid/issues/31)).
5. Charging is not controlled by Linux
   ([#24](https://github.com/meowingwhitey/bb2droid/issues/24)).
6. No suspend ([#23](https://github.com/meowingwhitey/bb2droid/issues/23)).
7. Thermal sensors are uncalibrated
   ([#25](https://github.com/meowingwhitey/bb2droid/issues/25)).
8. Swipe lock is unavailable in `dev` images; `standard` images keep the stock lock screen, not
   verified on a phone ([#45](https://github.com/meowingwhitey/bb2droid/issues/45)).
9. Sensor orientation and proximity threshold are uncalibrated
   ([#44](https://github.com/meowingwhitey/bb2droid/issues/44)).
10. The autostart hook is placed only on request (`installer/bb2droid install --with-autostart`,
    and only on a phone without a hook). It now has a boot-loop failsafe, tested on the computer
    only; placing it by default waits until the failsafe has been verified on a phone
    ([#1](https://github.com/meowingwhitey/bb2droid/issues/1)). The sticky bit on
    `/var/rootdata` that the boot chooser and the failsafe need is set by the installer.
11. With the test kernel, the first kernel log lines record key presses and touch reports. The
    release kernel has no such log (not verified on a phone). Both boot configurations still ask
    for logcat lines to be copied into the kernel log, which only a `dev` image does
    ([#21](https://github.com/meowingwhitey/bb2droid/issues/21)).

The "not working" rows of the status table in the [README](../README.md) link their issues
there. Four "not working" rows of this page have no issue yet: display and GPU IOMMU, USB host,
CPU frequency scaling and verified boot.
