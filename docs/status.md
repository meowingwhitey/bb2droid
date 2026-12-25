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

Three rows fall outside these four. "not used" (the internal eMMC, the corner dot of the
privacy indicators) marks something left out by design. A row with an empty state cell states
a fact and is not a feature.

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
   incremental build on a source checkout made before the rename. Since the rename, one phone has run the installer, the first time as an update, followed by a handoff and an
   Android boot to the setup wizard ([install.md](install.md) says which steps); the rows below
   were not checked again in that run.

The rows marked working were observed with the kernel built from `q20_android_test_defconfig`
and the command line that is now `devices/classic/boot/development.json`, in `dev` images with
the debug ramdisk. That is a development kernel: it opens a root shell on the USB port when it is
started without a ramdisk, it has `/dev/mem`, and it logs the first input events
([security.md](security.md)). The release kernel, `q20_android_defconfig`, has the same drivers
without those test aids and is what `bb10/loader/make-boot-bundle.sh` takes by default; it has
not been booted on a phone. Nothing on this page was observed with it or with a `standard`
image. Where a row names the hardened configuration, it was observed with the test
configuration built with the fragment `kernel/msm8960/hardened.config`, the plain ramdisk and
`devices/classic/boot/hardened.json`. On 2026-12-20 that phone had this configuration in the
form meant for daily use: SELinux enforcing, the user data encrypted, USB debugging and the
developer options off, and on the BB10 side `/var/addons` locked with
[`tools/hardening`](../tools/hardening/README.md) and an SSH server that takes keys only and
listens on the USB network address only.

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
| Android boots to the launcher | working | device | About one minute with an existing data partition; about three minutes on first boot. One start on 2026-12-19 stayed at the boot logo: the helper that prepares the `fstab` for `/data` did not return, and the kernel did not panic. The next start of the same image booted. Not explained |
| Setup wizard | working | device | |
| Boot picture and boot animation | working | device | |
| Start from the phone with the boot chooser app | working | device, host test | Start Android pressed in the app, with BB10 unlocked and the chooser armed, ran the handoff and Android booted. For about the first 25 s after the chooser starts at a BB10 boot (`settle_s`) a start request is answered "already running". With the setting `go_confirm=system` one start of Android through the app, confirmed on the system dialog, worked (2026-12-20). The chooser's logic runs against a fake phone tree in the host tests |
| A launch that backs out because CPU1 did not park, and its repeat (`launch_retries`) | partly | device (the back-out), host test (the repeat) | The loader can come back before it switches anything, with `HANDOFF-ABORTED-CPU1-NOT-PARKED`; BB10 goes on. Seen on one phone twice (2026-12-19, 2026-12-20), both times with the loader and the boot chooser from before the repeat existed. The second time BB10 showed the chooser's notice "A handoff self-test failed" and the `go` process, started over SSH, kept running: a second request was answered "already running" until BB10 was restarted. The present loader (it prints its scheduling) and the present chooser (it repeats such a launch, up to `launch_retries` times) ran on that phone on 2026-12-20: the steps `info`, `dry`, `mmucycle1` and `dry-mmucycle` of `loader-stage.sh` passed, then rehearsals and three handoffs through the boot chooser, with two releases. No back-out has occurred with them, so the repeat and the lines the loader prints after a back-out have run in host tests only. Whether the present chooser can still be left answering "already running" is not known: after a stop it shows its notice and keeps the run for up to 300 s or until OK is pressed, that code is unchanged, and why the process stayed longer on that day was not found |
| BB10 boots without a chooser (the default) | working | device, host test | With the default `boot_dialog=0` the boot flow judges the previous attempt and ends: no dialog, nothing starts Android. A phone installed before this became the default keeps `boot_dialog=1` in its settings until `set boot_dialog 0` |
| Chooser dialog at boot, with countdown (option `boot_dialog=1`) | partly | device (dialog), host test | Off by default. Automatic start has not been verified end to end. Without a success marker from Android the chooser stops starting Android by itself after two launches and only asks |
| Autostart hook's boot-loop failsafe | untested | host test | After three starts in a row that did not stay up ten minutes the hook stops starting the boot chain; Volume Down held at boot skips one start. The counting, the limit, the skip key and the root side's confirmation are tested on the computer; none of it has run on a phone. The installer places the hook only on request |
| Marker files between Android and the boot chooser | partly | device, host test (both sides) | Android answers the attempt marker with the keyed success marker once it has booted (`q20-boot.sh boot-ok`), if it holds the phone's marker key in `/data/vendor/q20-marker/marker.key`. The installer has the phone copy the key into the last slot of the card's firmware area, and Android copies it from there into that file at boot (`q20-boot.sh marker-key-import`, result in `vendor.q20.marker_key`). Seen on one phone: after an update of an existing installation the first start reported `vendor.q20.marker_key=placed` and `vendor.q20.boot_ok=written` under enforcing, and on the encrypted phone the boot chooser recorded `android-ok (card marker, token verified)` ([data-encryption.md](data-encryption.md)). Android does not write the marker that requests the next system. Automatic start, which these markers are for, has not been verified end to end |
| Return to BB10 by restarting Android | working | device | A restart is a watchdog reset |
| Power-off from Android | untested | not verified | |
| Handoff with the screen off | not working | device | The framebuffer registers but the panel stays dark. The boot chooser wakes the screen before the launch |
| The wait before a launch | partly | device | The boot chooser waits for the stock TrustZone watchdog pet, up to one or two periods of eight minutes. About five minutes once on a start from the app |
| Boot with `devices/classic/boot/default.json` | untested | not verified | No phone has been booted with `default.json`. One phone has booted without the USB serial shell switch, with `hardened.json` (2026-12-18; [security.md](security.md), "The hardened configuration") |
| Boot with the release kernel (`q20_android_defconfig` with the Classic's drivers) | untested | host test | Builds; `check-image.py --android` and `check-android-config.py` pass, and the second core's entry code passes under the emulator. Never booted on a phone |
| Boot with the plain ramdisk (default of `android/ramdisk/mk-q20-ramdisk.py`) | working | device | Seen on one phone with the hardened configuration (2026-12-18, after a first installation on 2026-12-19, and on 2026-12-20): Android boots to the launcher, and adb asks for the computer's key. Every other boot used the debug ramdisk. Not booted with `default.json` |

## Display and graphics

| Feature | State | Observed | Notes |
|---|---|---|---|
| Panel (720×720, DSI command mode) | working | device | Taken over as BB10 left it; no panel reset |
| Page flipping at 60 Hz | working | device | |
| Backlight | working | device | Through the lights HAL. Seen with `lights.msm8960`. The device tree's own HAL (`lights/`, the default since), which writes the same file, is in the image that ran on one phone on 2026-12-20; its LED lights were seen there ("Sensors and feedback"), the backlight was not looked at on its own |
| GPU rendering (Adreno 225) | working | device | With the proprietary user-space driver, which is not in this repository, and microcode built into the kernel (observed with the test kernel). The kernels no longer build in `a225p5_pm4.fw`, which the Classic's chip id does not select; such a kernel has not run on a phone yet. Per-process GPU page tables are on. GPU clock 192 MHz. Higher rates from a second clock source, up to 400 MHz, can be chosen with a boot switch (`q20_gpu_mhz=`); they are compiled only and have not run on a phone. The test kernel can also change the rate without a boot (`echo rate <MHz> > /proc/q20_gpu`, for measuring; compiled only) |
| Software rendering | working | device | The fallback without the driver. Slow |
| Frame rate of the system UI | partly | device | The GPU composes every layer and is limited by fill rate. Measured on the image before the changes named here: pulling the notification shade 46 ms a frame (median; 97 % of the frames late), opening the app drawer 23 ms, launcher pages and scrolling in Settings 16 to 17 ms. The tree now removes layers and passes (no `ScreenDecorOverlay` windows, a notification shade that is opaque while it is pulled, an opaque launcher under All apps, a wallpaper that is never scaled, whole-window redraw on the GPU path); those changes have not run on a phone |
| Corner dot while the microphone or the camera is in use | not used | | Switched off by a SystemUI overlay (`config_enablePrivacyDot`): its two full-screen windows cost GPU time in every frame. The privacy chip in the status bar and in the quick settings remains |
| WebView on the GPU (browser, web pages in apps, video) | partly | device, host test | The stock WebView (Chromium 158) refuses an OpenGL ES 2.0 context for its GPU information, so every WebView draws in software and video stays black while its sound plays (seen on the phone). The image's WebView is changed to allow ES 2.0 and is the only WebView provider, so Google's WebView cannot replace it (`devices/classic/android/device/webview`). WebGL, WebGL 2 and WebGPU are off for web pages. Seen on a phone on 2026-12-19: the built-in browser showed a page, with SELinux enforcing. Drawing on the GPU and video were not recorded then. Each WebView update needs the change made again |
| Display and GPU IOMMU | not working | device | Switched off; the GPU uses its own MMU |
| Display interrupt masks | partly | not verified | Written without a lock on SMP. Found by review; no failure observed |

## Input

| Feature | State | Observed | Notes |
|---|---|---|---|
| Touch screen | working | device | |
| Keyboard | working | device | All keys, including the top-row keys, tested with the hardware test app |
| Keyboard backlight | working | device | |
| Trackpad | partly | device | Two modes, set in the Q20 keys app or by `persist.q20.trackpad.mode`. "Keys" (the default): the kernel (patch 0151) sends arrow keys, one per 26 counts of movement, on the input device `q20-trackpad-keys`. "Pointer": an arrow on the screen, the click taps where it points. The kernel and the vendor image must be updated together. Seen on the phone on 2026-12-18: the keys device is registered, the mode and the threshold are applied at boot, setting the property changes the kernel's `mode` file, no SELinux denial for it, and the app shows its two trackpad rows. Movement was exercised by injecting key events. Not seen on a phone: steps from a finger in Keys mode, movement and click in Pointer mode, the guard time after typing. Before this change the trackpad worked as Android's trackball navigation |
| Power and volume keys | working | device | The middle volume key toggles silent mode |
| Assignable special keys (key-mapping app) | working | device | Runs through a root helper; see [security.md](security.md) |
| Typing on the home screen opens app search | working | device | A launcher patch |
| Launcher on the square screen | working | device | Density 193 (720x720 is 597x597 dp). A launcher patch lays the square screen out as portrait and the device overlay gives a grid of 5 columns by 4 rows. Seen on the phone on 2026-12-18: hotseat at the bottom, five columns, All apps at full width, key focus visible. The first start with the new grid resets the home screen layout once |
| Settings with the trackpad and the keyboard | working | device | Seen on the phone on 2026-12-18: a subpage (Display) opens with its header collapsed, a ring marks the focused row, the list scrolls to its last row and back; typing on the homepage moves focus to the matching row and hides the header. On the homepage the first arrow down puts the ring on the first row with the header still shown, further rows hide the header, focus reaches the last row and comes back, and the trackpad click opens the focused row's page. Not tried: the other keys of the type-ahead (search keys, Home, End) |
| Keys on the focused notification | untested | not verified | A SystemUI patch: Space expands or collapses, D, Backspace and Delete dismiss, M shows the menu of a long press. Not seen working on a phone: in a short test on 2026-12-18 trackpad down showed no focus mark on a notification and Space and D had no visible effect, but the test notifications did not appear, so nothing follows from it |
| Lock screen | partly | device | PIN and password work (seen before the density change). At density 193 the PIN pad has new dimensions from a device overlay, and typing on the hardware keyboard opens the PIN or password entry (a SystemUI patch); neither has been seen on a phone, no screen lock was set in the test. In `dev` images swipe lock is switched off by a device overlay and cannot be chosen. `standard` images leave that overlay out and keep the stock lock screen; not verified on a phone |

## Connectivity

| Feature | State | Observed | Notes |
|---|---|---|---|
| Wi-Fi (BCM4334) | working | device | Association, DHCP, DNS, HTTP. Needs firmware and calibration data from your own phone. The firmware and calibration file come from the phone's own BB10: the installer copies them into the card's firmware area, Android checks them against `/vendor/etc/q20-firmware.txt` at boot and places them in a read-only tmpfs. Not yet run on a phone in this form (before: files in the vendor image). Uses a locally administered address generated on the phone. Regulatory power limits and LTE coexistence are not configured. The driver is a debug build and the supplicant logs verbosely |
| Wi-Fi tethering | untested | not verified | Out of scope so far |
| Bluetooth (BCM4334, UART) | partly | device | In the default image (`Q20_WITH_BLUETOOTH` on), radio off after a fresh installation. Patch file from the card's firmware area; without a valid one libbt runs the chip on its ROM firmware (quality unknown). Seen working once with the patch (on, used, off), with an earlier build that had the patch file in the vendor image; pairing, data and LE not recorded. The default-on image and the patch from the firmware area have not run on a phone ([#60](https://github.com/meowingwhitey/bb2droid/issues/60)) |
| Bluetooth audio | untested | not verified | The A2DP software path is configured. Besides it, only the speaker of `dev` images |
| USB serial shell | working | device | Development boot configuration and `dev` images only; a `standard` image never starts it (not verified on a phone). Root, no authentication |
| adb, MTP | partly | device | The init rules exist. adb with the USB serial switch off, seen on one phone with the hardened configuration (plain ramdisk): adb reached a computer as the user shell, with that computer's key on the phone beforehand (2026-12-18), and the dialog that asks about a new computer's key was accepted on the phone (2026-12-19). Twice on 2026-12-20 a USB link came back only after the cable was plugged in again: once BB10's USB network right after a restart of BB10, once adb under Android. The cause has not been looked into. MTP has not been used. adb beside the serial shell (`dev` images with `androidboot.q20.usb=acm`): the switch of the gadget to serial port + adb was typed into a phone's serial shell on 2026-12-17, after boot had completed, and `adb devices`, `adb shell` and `adb push` then worked from macOS with the serial port still answering. The init rule and the helper that do the same at boot (`q20-acm-adb`), adbd as root and the watcher's handling of it have not run on a phone |
| USB host | not working | not verified | |
| Mobile network: calls, SMS, data | partly | device, host test | `dev` images built with `Q20_WITH_TELEPHONY=true`, with the test kernel and `q20_modem=data` (or `dataearly`); SMS and calls also need `q20_modem_allow=wms,voice`, which `hardened.json` carries and `development.json` does not, and a call's audio `q20_audio_voice=on`. Seen on one phone: the SIM loads, the phone registers on LTE and on 3G, and mobile data works on both (round trip about 75 ms on LTE). Calls went out and came in, from LTE by circuit-switched fallback, with audio both ways through the earpiece; the call volume keys change the codec's gain. An incoming SMS was delivered and a reply sent. With the hardened configuration the phone registered and mobile data worked (2026-12-18), and a call was made (2026-12-19). Mobile data starts by itself (`ro.vendor.q20.ril.data_default=on` in `ril.prop`): on a freshly installed phone it connected on LTE without a command (2026-12-19). The modem's LTE attach uses the APN set on BB10: with one the network does not know, the network refuses LTE and the phone stays on 3G ([android/README.md](../android/README.md)). Not possible: VoLTE (no IMS), emergency calls (refused by the RIL), airplane mode (radio power off is refused). The RIL also runs against a simulated modem in the host tests. Without such an image Linux does not use the modem. `tools/modem-probe` is a read-only check of the modem's shared-memory state before and after the handoff. On BB10 a modem without a SIM showed no change in any watched value over 36 minutes, so the probe can detect crash or stop markers after the handoff but cannot prove the modem alive |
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
| Encryption of user data | partly | device | Plain ext4 unless the user starts encryption. Android's full-disk encryption (dm-crypt, `encryptable=footer`), offered in Settings on a card formatted by an image that leaves the 16 KiB footer room; a card formatted earlier is left as it is and behaves as before. One phone, once (2026-12-19): a nearly empty `/data` was encrypted from Settings with a screen-lock password set, and the phone has started from it since, with the password prompt at each start. Starting it restarts the phone into BB10; Android has to be started again for the encryption pass. Three times on that phone (once on 2026-12-19, twice on 2026-12-20, all with the hardened configuration) the start-up prompt took the right password and then showed "Decryption unsuccessful"; each time the phone was restarted and the same password opened the data. A patch to vold (`android/patches/system_vold-q20-fde-password-check-holds.patch`) has since booted three times on that phone by the ordinary path; none of the paths it adds has run, and whether the fault is gone is not known. Not seen: the default password, a `/data` with much data, the shrink of an older installation, a failure during the encryption pass. Once, the lock screen did not accept the password from the physical keyboard and accepted it from the on-screen one (not explained). [data-encryption.md](data-encryption.md) has the limits, the procedure and the open questions ([#38](https://github.com/meowingwhitey/bb2droid/issues/38)). The kernel has no support for file-based encryption |
| Internal eMMC | not used | | By design, not a defect. The controller is not registered unless `q20_emmc=on` or `rw` is on the kernel command line, and no boot configuration of the project has that word. With it, the host is behind a write fence (`CONFIG_Q20_EMMC`, patches 0155-0157, see `kernel/msm8960/README.md`); that has not run on a phone, and the bounds of the fence have not been compared with a phone's partition table |
| Card written by the installer, through the phone | partly | device, host test | One phone: an update that replaced system and vendor on a card that already had the layout; a first installation that erased the whole card, through the installer's window (2026-12-19); and, twice on that day, an update over it. Cards are not written through a card reader on the computer |
| The card's first partition under BB10 after a handoff | partly | device | BB10 has reported "memory card full" after a handoff: `df` gives 100 % for the card's first partition, which holds no files, and a write of 64 KiB to it works, so the space is not really used. The likely cause, from reading and not confirmed on a phone: the handoff stops QNX with the partition mounted, and BB10 mounts it with `fsi=use,fat=lazy`, so the free count stored on the partition is not valid at the next BB10 boot. No fix yet |
| TRIM / discard | untested | not verified | |

## Sensors and feedback

| Feature | State | Observed | Notes |
|---|---|---|---|
| Accelerometer, gyroscope, magnetometer | partly | device, host test | Values move. Axis orientation is not verified. The gyroscope feature is declared (`android.hardware.sensor.gyroscope`). The magnetometer's calibration attribute (`cal`, with the chip serial) is readable by root only. The sensors HAL has a host test against a fake sysfs; the feature declaration and the root-only attribute have not run on a phone |
| Light, proximity | partly | device | Values move. The proximity threshold is not calibrated |
| Holster (hall) switch | untested | not verified | The input device registers |
| Vibration | working | device | |
| Notification LED | partly | device, host test | The kernel has a driver for the PM8922 RGB outputs (patches 0142-0143), off unless the command line has `q20_led=probe` (reads and logs the registers) or `q20_led=on`. `hardened.json` and `default.json` have `q20_led=on`; `development.json` has not, for lack of room under the 1024-byte limit of the command line. Seen on one phone with the hardened configuration (2026-12-20), with the driver as it is now (the bank on the 32 kHz clock, started, then the value written): the LED lit blue while the camera was in use and went dark when the camera closed; the LED screen of the hardware test app set red, green, blue and white directly, each as named; and the lights were also right on a boot where BB10 handed over with its LED off. A green blink for a notification with the screen off was seen once, on an earlier build of the same driver. What had kept the LED dark, found on that phone with a debugging kernel's raw register files: the banks light on the 32 kHz clock (PMIC 0x140 = `40`) and stay dark with the 19.2 MHz clock BB10's driver sets (`6A`), and a value lights only when it is written while the bank runs; why the fast clock does not reach the LPG after the handoff is not known. The values at full are red `36`, green `26`, blue `26`, close to white together by eye; the period of the PWM is not established. Not seen on a phone: the LED going dark at a restart, and BB10's LED after a restart into BB10. The attention and battery lights were not recorded. The lights HAL of the device tree (`lights/`) shows on the one LED, in this order, the camera and microphone light, the notification light (blinking as the framework asks), the attention light and the battery light, and LineageOS is told of an RGB notification and battery light that can blink. The host test covers the HAL's choice among the four and what it writes. `kernel/msm8960/README.md` has the registers ([#26](https://github.com/meowingwhitey/bb2droid/issues/26)) |
| LED while the camera or the microphone is in use | partly | device (camera) | The Q20 keys app, which now stays running, is told by the system when any app's use of the camera or the microphone starts and ends and asks the lights HAL for a steady light that takes the LED over until the use ends: blue for the camera, magenta for the microphone, white for both. Seen on one phone with the hardened configuration (2026-12-20): blue while the camera was in use, dark when the camera closed. Not seen: magenta for the microphone. White for both, and the two rows of the app that switch each light off (`persist.q20.led.camera`, `persist.q20.led.mic`), were not recorded. A phone call lights nothing. Needs the LED itself (the row above) |

## Audio and camera

| Feature | State | Observed | Notes |
|---|---|---|---|
| Speaker | untested | not verified | `dev` images: the CAF audio HAL plays to the speaker at 48 kHz through the test kernel's sound card (development boot configuration, `q20_audio=play`); not yet run on a phone. The kernel side has played test tones on a phone at 16 and 48 kHz. Fixed codec gains; Android's volume is applied in software. `standard` images: a stub HAL, no sound (the release kernel has no sound card) |
| Microphone | untested | not verified | `dev` images: the CAF audio HAL records from the handset microphone, mono at 48 kHz, with a fixed gain (+10 dB digital); not yet run on a phone. The kernel side (patches 0094/0095) has recorded speech and taps on a phone. No second microphone, no echo or noise processing of its own (apps bring theirs) |
| Earpiece | partly | device | Calls only: `dev` images with the voice property (`audio/voice.prop`) and a test kernel booted with `q20_audio_voice=on`. A call's audio was heard both ways, and the HAL wrote the call volume to the codec's digital gain (seen in the log). The gains are a starting value |
| Headset jack and detection | not working | | |
| Torch (flashlight tile) | untested | not verified | `dev` images with a test kernel booted with `q20_torch=on` (in `development.json`): the flashlight tile of Quick Settings switches the torch through the camera HAL (it is also the rear camera's flash); not yet run on a phone. The kernel side has lit the torch on a phone at BB10's level; it switches it off by itself after at most 300 s. `standard` images: no torch |
| Camera | partly | device | `dev` images with a test kernel booted with `q20_cam=v4l2`: rear (8 MP, autofocus, the torch as flash) and front (2 MP) cameras through the kernel's raw capture nodes; preview, YUV and JPEG are made on the CPU (no camera ISP), with a small auto exposure, white balance and contrast autofocus. On the phone, with the Q20 Camera Test app: preview of both cameras upright, stills from the front camera at 1612x1208, stills from the rear camera at the preview size only. The rear's 3280x1852 still buffer is refused by the contiguous allocator (a busy page in the CMA area), and the HAL falls back to the preview mode; before kernel patch 0135 this refusal ended in a kernel panic. The stock camera app did not fit the square screen and offers the rear camera only; a patch now gives it a layout for a square window and keys (Space, Enter and the trackpad click as shutter, trackpad up and down zoom, G opens the filmstrip, the filmstrip's buttons take no key focus), seen on the phone on 2026-12-18 with kernel patch 0152: the preview fills the width with the shutter bar below; Space, Enter, the trackpad click and a tap each saved a picture; trackpad right no longer slides into the filmstrip and G opens it; the zoom on trackpad up and down was not checked by eye. The rear camera's capture node reported the wrong Bayer order (GBRG), so red objects were blue in the preview; with GRBG (kernel patch 0112 as changed) red objects are red in the camera app's preview on the phone (2026-12-20). Stills were not checked for it. Five open and close cycles delivered frames each time with no `alloc_contig_range` failure. Two states BB10 can hand over (the RPM request word of L16 at 0; PLL2 left running) made the camera unusable on that day, one with a kernel panic; patch 0152 handles both, and neither has occurred again, so those two paths have not run on a phone. A stream on PLL8 alone still delivers no frame at 1640x926. Video not tried. Without the capture nodes, `dev` images list the torch's camera only, which cannot be opened. On a second phone, a Classic with the OV8835 under Android 11 with the same HAL sources, the kernel patches 0158-0160 and the Snap app (2026-12-24 and 2026-12-25): preview at 30 frames per second, a focus that follows the scene, stills of 3280x2464, 3280x1852, 2464x2464 and 1848x2464 that show what the preview showed, the torch as flash, video of 720x480 with sound at about 26 frames per second. These changes have not run with 12L or with the S5K3H7. `standard` images: no camera |

## Android system

| Feature | State | Observed | Notes |
|---|---|---|---|
| SELinux | partly | device | Permissive with `default.json` and `development.json`. Enforcing from boot with `hardened.json`, with the device policy and its domains for the project's helpers: seen on one phone (2026-12-18), and on 2026-12-19 with no domain of that policy permissive by declaration ([security.md](security.md), "Moving to enforcing" and "The hardened configuration"). The build ignores neverallow checks |
| Verified boot | not working | | None. The boot state is reported as `orange` |
| Stopping and restarting services (`stop`, `restart`, `ctl.stop`, shutdown's kill of services, the kill of an app's process group) | untested | device (at run time only), host test | Did nothing on every image built before this change: Android 12L finds the processes through cgroup v2, which the 3.4 kernel lacks. `init.classic.rc` now mounts a cgroup v1 hierarchy in its place at `early-init`. The same mount typed into a root shell after boot made `stop` and `start` of a service started after it work (2026-12-17, permissive). The mount from init, a boot with it, apps' groups, enforcing mode and shutdown have not run on a phone |
| Build type | | | `userdebug`. `dev` images are signed with the public AOSP test keys; `standard` images with the builder's own keys, which the build requires. No `standard` image has been built yet |
| Google apps (MindTheGapps) | untested | device (earlier builds) | Sign-in, Play Store and app installs worked, and the account survived restarts. Off by default; you supply the package. One of the two release folders now assembled carries them ("Release assembly" below) |
| Third-party messaging apps | untested | device (start only) | Apps install and start. Message delivery and push notifications were not confirmed |
| Hardware test app | working | device | `tools/hwtest-app`, in every image of both flavours as `/system/system_ext/priv-app/Q20HwTest`, built by the Android build. A privileged app for the one permission with which its LED screen sets the LED directly (`CONTROL_DEVICE_LIGHTS`). Seen on one phone (2026-12-20): that screen set red, green, blue and white directly, which only the copy the Android build makes, with the permission, can do. The other screens were run on a phone as a separately installed APK |

## Builds and tests

| Item | State | Notes |
|---|---|---|
| BB10-side programs build | working | Built twice from empty output folders with identical results |
| Kernel builds, three configurations | working | Building twice, in separate build folders, gave identical output for each of the three, on one host |
| Host tests | working | All pass on the maintainer's host. The `tzwdt-state` test needs three stock files from your own phone and is skipped without them |
| Android build from this tree | partly | Incremental builds only, on a source checkout made before the rename. Images from such a build booted to the setup wizard on one phone. Later `dev` builds with the flavour definition, signed through the key-folder path with the public AOSP test keys (`BB2DROID_SIGNING_KEYS=aosp-test`), wrote their build record. `dev` images in a release made by `tools/release/assemble.py` have booted on one phone: the hardened configuration (2026-12-18) and, signed with keys made by `android/build/make-keys.py`, a first installation (2026-12-19). A fresh sync and a clean build have not been run |
| `standard` image (own keys, plain ramdisk, no USB root shell, no logcat copy, stock lock screen and setup wizard) | untested | Not built yet. Its rules are enforced by the build and by `tools/release/assemble.py` and checked by host tests only. `default.json` still has two switches that `assemble.py` refuses for it (`androidboot.q20.logkmsg=1`, `q20_wdt_max=0`) |
| Docker images from the Dockerfiles in this tree | untested | |
| Installer | partly | `installer/bb2droid`. On one phone: an installation as an update of an existing card (`dev` flavour), then a handoff and an Android boot to the setup wizard; a first installation through the installer's window (`gui`, which runs `go`; 2026-12-19, a `dev` release with `hardened.json`), in which the card was written from the release and the phone's own firmware files, the Boot Chooser app was installed and Android started and booted to the launcher; and, twice on that day, an `install` of a newer release over that installation, which wrote only the 61 MiB that had changed and kept the Android user data. While the card was written the USB link dropped when BB10's screen locked; the same command with `--break-lock` went on. Not run on a phone: the window as corrected after that run, the path on which the installer starts BB10's installer daemon itself, and the `standard` flavour. Uninstalling has run once on that phone (an earlier installer version) |
| Release assembly | working | `tools/release/assemble.py` makes the installer's release folder from build outputs; host test. With today's inputs only a `dev` folder can be made: a `standard` one needs a `standard` image with its build record and a boot configuration without the refused switches. The release folders are now assembled from the test kernel built with `hardened.config`, `hardened.json` and the plain ramdisk, with Google apps from the maintainer's own package (not for publication); that is the form that runs on the phone. A folder without Google apps from the present sources has not been booted on a phone: the first one assembled on 2026-12-20 still held the Google apps of the build before it, because the product output had not been cleaned, and `release-info.txt` said so (`not_for_publication=Google apps`) |
| Released images | | None yet |

## Known defects, in one list

1. Android writes the success marker only when it holds the phone's marker key. The installer
   leaves the key in the card's firmware area and Android takes it from there at boot, seen on
   one phone. Automatic start (an option, with the chooser dialog at boot) has still not been
   verified end to end; without a success marker it disables itself after two launches ([#3](https://github.com/meowingwhitey/bb2droid/issues/3); unattended start:
   [#4](https://github.com/meowingwhitey/bb2droid/issues/4)).
2. A handoff with the screen off leaves the panel dark
   ([#7](https://github.com/meowingwhitey/bb2droid/issues/7)).
3. Only the test kernel configuration has booted Android. It has `/dev/mem`, a built-in root
   shell for the case that no ramdisk is passed, and the input event log. Built with the
   fragment `kernel/msm8960/hardened.config` it has no `/dev/mem` and no input event log, and
   one phone has booted it that way (2026-12-18; on 2026-12-19 also without the built-in
   ramdisk and its shell). The release
   configuration `q20_android_defconfig` has the same drivers without them and is the boot bundle
   script's default, but has not been booted on a phone
   ([#13](https://github.com/meowingwhitey/bb2droid/issues/13),
   [#14](https://github.com/meowingwhitey/bb2droid/issues/14)). Both have proprietary microcode
   built in ([#15](https://github.com/meowingwhitey/bb2droid/issues/15),
   [#16](https://github.com/meowingwhitey/bb2droid/issues/16)).
4. Every boot but those of the hardened configuration used the debug ramdisk. The ramdisk tool
   now makes the plain ramdisk by default; one phone has booted with it, with `hardened.json`
   (2026-12-18, 2026-12-19, 2026-12-20)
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
12. After a handoff BB10 can say "memory card full". `df` shows the card's first partition at
    100 % with no files on it, and a write to it works: the space is not really used. Likely
    cause, by reading only: QNX is stopped with the partition mounted, and BB10 mounts it with
    `fsi=use,fat=lazy`, so the stored free count is stale at the next BB10 boot. No fix yet.
13. On an encrypted phone the start-up prompt has three times said "Decryption unsuccessful"
    after the right password (2026-12-19 once, 2026-12-20 twice, hardened configuration). The
    data was intact each time: do not press the reset button, restart and type the password
    again. A patch to vold is in the tree; whether it ends the fault is not known
    ([data-encryption.md](data-encryption.md)).
14. A launch can back out with CPU1 not parked (seen twice). After the second one the boot
    chooser's `go` process stayed and answered every new request "already running" until BB10
    was restarted. The repeat of such a launch has not run on a phone, and it is not known
    whether the present chooser can still be left in that state ("Handoff and boot").
15. Twice on 2026-12-20 a USB link needed the cable plugged in again: BB10's USB network
    right after a restart of BB10, and adb under Android. Not looked into.

The "not working" rows of the status table in the [README](../README.md) link their issues
there. Four "not working" rows of this page have no issue yet: display and GPU IOMMU, USB host,
CPU frequency scaling and verified boot.
