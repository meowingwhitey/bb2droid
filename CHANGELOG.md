<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this
project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html). Release dates
are in UTC.

## [Unreleased]

### Added

- Q20 Camera Test (`tools/camera-test-app`, `org.bb2droid.camtest`), in every image as
  `/vendor/app/Q20CamTest`: a camera test app for the square screen and the keyboard. It shows
  each camera's preview with a manual rotation override, takes JPEG stills at the largest or a
  small size, and lists what the camera service reports (facing, sensor orientation, hardware
  level, sizes, frame rate, the result of the last capture). The stock camera app does not fit
  the 720x720 screen.

- Voice of circuit-switched calls through the audio DSP (`dev` only; on the phone a call has
  audio): the test kernel builds the voice driver; with the boot word `q20_audio_voice=on` (in
  `development.json`) the DSP's voice services take the commands of such a call, and only those,
  through the card's two AFE ports, and the card gets PCM device 3 (`CS-Voice`). The CAF audio
  HAL starts the voice of a call only when `ro.vendor.q20.audio.voice` is true (set for `dev`), has
  an earpiece path, and asks for voice PCM periods the kernel accepts. The audio policy offers the
  earpiece only in images with that property (`primary_audio_policy_configuration_voice.xml`);
  without it the policy is the speaker and the built-in microphone, as before. `make-atags.py`, `check-image.py` and the `standard` flavour refuse the word or the
  option where they do not belong.
  - The call volume reaches the codec: the HAL sets the codec's digital gain of the earpiece (`RX1
    Digital Volume`) or the speaker (`RX5 Digital Volume`), 64 to 84 (-20 to 0 dB), from
    Android's call volume, also after a device change during a call. The DSP refuses the voice
    volume command (it has no calibration data for it), so the call volume did not change before.
- The RIL (`libq20-ril`, `dev`) gives Android incoming SMS whose TPDU comes without the SMSC
  field. It looks for where the TPDU starts and puts an empty SMSC address (`00`) in front of
  it. Before, Android read such a message from the wrong offset, found no text, refused it, and
  the network sent it again.
- Kernel, test configuration: three NAS reads on the QMI allow-list, get system selection
  preference, get system information and get signal information (patch 0129; they change
  nothing). The boot word `q20_modem_allow=mode` (patch 0130) lets a client set the mode
  preference until the modem's next power cycle (GSM, UMTS and LTE bits only) and the operating
  mode to low power or online. The modem keeps neither after its next start; every other
  selection, band, roaming and operating mode setting stays refused.
- `qmi-query`: the items `syssel`, `sysinfo` and `siginfo` (those NAS reads), and the commands
  `mode lte|auto` and `radio lpm|online` (through the kernel's QMUX device they need
  `q20_modem_allow=mode`; they change nothing that survives a modem restart) and `watch` (system
  information every 200 ms, printed when it changes).
- Kernel, test configuration, first pieces for IMS: `rmnet1` on DMUX channel 1 for a second
  packet data call, started on `/dev/smdcntl1` (patch 0131). On the phone its uplink works, but
  the modem sends that call's downlink on channel 0, so replies arrive on `rmnet0` and are
  delivered by address; `rmnet0` must be up. The boot word `q20_modem_allow=ims` (patch 0132)
  lets UIM authenticate through for the USIM and IMS AKA contexts only, with exactly one RAND
  and one AUTN. The kernel now refuses every QMI request that repeats a TLV type (patch 0133):
  the value checks of 0130 read only the first copy, so a second copy could have asked for a
  permanent setting.
- The P-CSCF the way stock BB10 gets it, without writing the modem's settings: with
  `q20_modem_allow=ims` the test kernel (patch 0134) lets a client create a non-persistent 3GPP
  profile (the modem drops it at its next start), and modify or delete only a profile the same
  open file created, with the PDP type, APN, P-CSCF request via PCO and IM CN flag only.
  `qmi-query data -I` uses it: it refuses when a stored profile already has the APN, creates and
  sets up such a profile, starts the call with it, writes the P-CSCF addresses the network gives
  (`PCSCF4`, `PCSCF6`, `PCSCF_FQDN`) to the settings file only, and deletes the profile at the
  end. `ims-reg` takes those addresses first (`pcscf source=pco`), before the ISIM and DNS.
- Telephony note (`android/README.md`): on BB10, set the mobile network APN to your carrier's
  LTE APN (Settings > Network Connections > Mobile Network > APN) before starting Android. The
  modem's LTE attach uses it; with an APN the network does not know, the network refuses LTE and
  the phone stays on 3G.
- Initial import of the project: the BB10-side loader, payload, boot chooser and boot chooser
  app; the MSM8960 kernel patch series with its build and check scripts; the LineageOS 19.1
  build environment, source patches and device tree for the BlackBerry Classic; the SD-card
  writer; developer tools; documentation.
- An installer and uninstaller, `installer/bb2droid` (`install`, `uninstall`, `status`, `logs`).
  They run on a computer and do their work through the phone over SSH: they check a release
  folder, lay out the microSD card that is in the phone and write `system` and `vendor` to it
  after a typed confirmation, place the BB10-side programs and the boot chooser app, and keep a
  manifest on the phone that removal follows and from which an interrupted run continues. The
  autostart hook is placed only on request (`--with-autostart`). `--wipe-android-data` erases
  the Android user data and keeps the rest of the card. A host test runs both against a fake
  phone that has only the commands and objects of a real one.
  - Step `wifi-bt`: on the phone, copies BB10's own Wi-Fi firmware, Wi-Fi calibration file,
    Bluetooth patch file and GPU microcode for chips of patch level 5 into a firmware area of
    the card (MiB 1 to 3, outside every partition), after checking them against pinned SHA-256
    values and sizes. `uninstall`
    overwrites the area with zeros. Not yet run on a phone.
  - The app step stops with a message when the phone is locked; the next `install` continues
    from there.
  - Changes after the first run on a phone: the SSH algorithms the phone completes, the battery
    level read from the object BB10 has, the `cksum` answer with three fields, no `rmdir` (BB10
    has none), an app package path short enough for the stock installer, a hook folder with dots
    in its name in the manifest, the boot chooser's run folder created, a folder of older tools
    alone no longer taken for an older installation; `finish` starts the boot chooser's
    service; a lock that cannot be released is reported with the option that breaks it.
- A release zip, made by `tools/release/package.py` from a release folder: the folder, the
  installer, the licence texts, `README.txt`, `SHA256SUMS` and a macOS launcher,
  `Install bb2droid.command`, under one folder, with the same bytes from the same inputs, and a
  `.sha256` file next to it. A `dev` release is packed only with `--allow-dev`. The launcher
  checks for `python3` and runs the new `installer/bb2droid guided`, which asks once for the path
  of the SSH key, shows `status` and a dry run, lists the phrases to type, installs after `yes`,
  waits for the phone to be unlocked before the app, and ends with what to do next.
  `install --release` also takes the zip: it is checked before anything is unpacked and before
  the phone is contacted. Tested against the fake phone only.
- `tools/release/assemble.py` makes the release folder the installer takes from finished build
  outputs. It builds nothing: it checks the kernel, the ramdisk and the images against their
  build records and the flavour's rules, makes the ramdisk and the boot bundle, writes
  `release.json` and `release-info.txt`, and reads the folder back with the installer's own
  module. For images with the Bluetooth HAL it requires `q20_bt=on` on the command line.
- Two image flavours, `standard` and `dev`, defined in `devices/classic/android/flavours.json`
  and read by the Android build (`android/build/flavour.py`) and the release assembly.
  `standard`: the builder's own keys, the plain ramdisk, no USB root shell, no copy of logcat
  into the kernel log, the stock lock screen and setup wizard, and no BlackBerry files in the
  images. `BB2DROID_FLAVOUR` is required. No `standard` image has been built yet.
- The hardware test app (`tools/hwtest-app`) is part of every image of both flavours as
  `/vendor/app/Q20HwTest`, compiled from source by the Android build and signed with the image's
  default key. `install-device-tree.sh` copies its sources into the device tree; the build record's
  device tree state covers them.
- Signing with the builder's own keys: `BB2DROID_SIGNING_KEYS` names a key folder that
  `android/build/run.sh` mounts read-only for the build. `standard` requires one and refuses the
  AOSP test keys; `BB2DROID_SIGNING_KEYS=aosp-test` signs a `dev` build with the public AOSP
  test keys through the same path.
- The build record `bb2droid-build.json` (flavour, switches, signing certificates, hash and file
  list of each image, the certificate of every app, the state of the device tree), and
  `android/build/export.sh`, which copies the record and its images out of the build volume and
  checks their hashes.
- A boot-loop failsafe in the autostart hook: after three starts in a row that did not stay up
  ten minutes the hook stops starting the boot chain; Volume Down held at boot skips one start.
  Host test only; not yet run on a phone.
- `CONFIG_Q20_AUDIO_PROBE`, in the test kernel configuration only (patches 0065 to 0067): with
  `q20_audio=state` the kernel logs the audio clocks, the codec's pins and rails; with
  `q20_audio=probe` it also brings up the SLIMbus manager, resets the WCD9310 codec and reads
  its ID. No sound card. `tools/audio-probe` has read-only scripts for BB10 and the Linux test
  shell. Not yet run on a phone.
- Speaker playback and microphone capture in `dev` images (issues #63, #40): the CAF audio HAL
  `audio.primary.msm8960` (`hardware/qcom-caf/msm8960/audio`) for the test kernel's sound card,
  with the Classic's mixer settings, platform table and policy module in
  `devices/classic/android/device/audio/`. Speaker: 16-bit stereo at 48 kHz, fixed codec gains
  below the caps BB10 uses, Android's volume in software. Handset microphone: 16-bit mono at
  48 kHz, BB10's analog gain and +10 dB digital gain (capped at +20 dB); every input the HAL may
  pick records from it. No earpiece, headset or second microphone yet. Built without voice calls (a patch in
  `android/patches` adds the switch) and without calibration libraries. `standard` images keep the
  stub HAL, because the release kernel has no sound card: the flavour fixes `Q20_AUDIO_HAL=stub`.
  The release assembly refuses images with the CAF HAL whose command line lacks `q20_audio=play`
  or `q20_audio_amp=`. A host test checks the mixer settings against the card's control list. The
  speaker has played on a phone; the microphone has recorded on a phone with the same settings
  set by hand, but not yet through the HAL.
- Cameras in `dev` images (issue #43): `camera.q20` (`devices/classic/android/device/camera/`) is
  now a camera HAL with image capture, device API 3.3, hardware level LEGACY. It finds the test
  kernel's capture nodes (`q20_cam=v4l2`) by name, reads sizes, Bayer order and control ranges from
  them (the rear module is an S5K3H7 or an OV8835), and turns the raw 10-bit frames into RGBA preview,
  YUV_420_888 and JPEG (libjpeg-turbo, EXIF with orientation and a thumbnail) on the CPU, with auto
  exposure from the frame statistics, grey-world white balance and a contrast-sweep autofocus on the
  rear lens. Preview comes from the rear's binned 60 fps mode at up to 30 fps, stills from its
  3280x1852 mode. The torch stays the flashlight tile's and becomes the rear camera's flash. Camcorder
  profiles for both cameras (the AOSP Camera2 app crashed on a second camera without them), the
  capture nodes' owner and SELinux type, and five camera features come with it. `gralloc.q20ion`
  now allocates YUV buffers that only the CPU touches (camera YUV outputs, preview callbacks), with
  `lock_ycbcr`; GPU, composer and encoder use of YUV stays refused. Host tests run the pipeline, 3A,
  capture engine and camera3 device against a stand-in capture driver. Not yet run on a phone.
- The torch from the flashlight tile of Quick Settings in `dev` images (issue #43): `camera.q20`,
  a camera HAL module for the torch only (`devices/classic/android/device/camera/`), loaded by the
  AOSP camera provider 2.4. It offers one back camera with a flash unit when the test kernel
  offers the torch (`q20_torch=on`), switches it through `/sys/class/leds/torch/brightness`, waits
  for the kernel to confirm, and tells the tile when the kernel switches it off by itself. The
  camera cannot be opened: there is no image capture, and only `android.hardware.camera.flash`
  is declared. `standard` images have no camera HAL (`Q20_CAMERA_HAL=none` is fixed). A host
  test checks the configuration and runs the torch logic against a fake kernel. Not yet run on a
  phone.
- WebView on the GPU, in both flavours: the image's system WebView (Chromium 158.0.8127.92) is
  built from LineageOS's prebuilt with a few instructions changed (`Q20WebView`,
  `devices/classic/android/device/webview/`), so that Chromium's GPU information context may fall
  back to OpenGL ES 2.0. The stock one refuses ES 2.0 there, and every WebView then draws in
  software and shows video as a black rectangle. WebGL, WebGL 2 and WebGPU are always off for web
  pages, so that page scripts cannot drive the 2014-era GPU driver. `patch-webview.py` makes the change during the
  build, checks input and result against pinned SHA-256 values, keeps the library stored and
  page-aligned, and stops the build when the WebView is updated. An overlay
  (`Q20WebViewProviders`) makes `com.android.webview` the only WebView provider, so that Google's
  WebView, which lacks the change, is never chosen. A host test runs the script on a made-up APK.
  Not yet run on a phone.
- `development.json` switches on WFI in the idle loop (`q20_idle=wfi`, which has run on a phone)
  and the torch (`q20_torch=on`) for test kernels.
- `audio-tone record` (`tools/audio-tone`): captures from a PCM capture device and prints the
  peak, RMS, DC offset and clipped samples per channel and per 100 ms block; with `-o` it also
  writes a WAV file. One `HW_PARAMS` per open and one period per read, as the DSP's capture
  driver needs. Host test only; not yet run on a phone.
- `tools/camera-probe`: a read-only flash and camera finder for stock BB10 (issue #43). It
  samples the pins, PMIC rails and flash current sinks, camera clocks and RPM request words in
  guided phases (quiet, torch on and off, rear and front viewfinder, camera closed), and a
  host tool names what follows the torch and each camera. Not yet run on a phone.
- `tools/modem-probe`: a read-only check of the modem's shared-memory state, on BB10 and in the
  Linux test shell, with a decoder that compares snapshots from before and after the handoff. It
  can show crash and stop markers; it cannot show that the modem is alive.
- `tools/perf`: performance measurements on a running phone (boot timeline, app launch,
  scrolling, memory, CPU, battery) through the USB root shell of the development configuration,
  and their summaries and comparisons on the computer. The phone side prints only measurement
  records.
- Host tests of the sensors HAL against a fake sysfs, of the Android boot helpers and the files
  that implement the flavours (`android/hosttest`), of the boot bundle script, the start-up code,
  the release assembly, the failsafe, the audio, camera and modem probe scripts and the
  performance scripts.
- Continuous integration: `host-tests` runs the new host tests; `bb10-host` runs the boot bundle
  script, release assembly and start-up code tests; `kernel-build` also builds
  `q20_android_defconfig` without the GPU microcode (`kernel/msm8960/no-gpu-firmware.config`)
  and runs `check-android-config.py` and the second core's entry test on it.

### Changed

- The BB10-side programs are linked with the project's own start-up code
  (`bb10/common/start.S`, `start-libc.c`) instead of start-up objects of the BlackBerry SDK.
  Every build checks its link map and fails when SDK code is linked in.
- `q20_android_defconfig` is the release kernel: the Classic's drivers with the same options as
  the test configuration, without the built-in initramfs, `/dev/mem`, the input event log (now
  `CONFIG_Q20_INPUT_LOG`, test configuration only) and `user.*` attributes on tmpfs, and with
  the kernel log restricted to privileged readers. `bb10/loader/make-boot-bundle.sh` takes it by
  default and refuses a command line with a switch the kernel has no code for. Not yet booted on
  a phone. The two boot configurations no longer have `q20_clkmeas=on` and the `debug` words of
  `q20_touch=` and `q20_tpad=`.
- `android/ramdisk/mk-q20-ramdisk.py` makes the plain ramdisk by default; `--debug` makes the
  debug ramdisk of the `dev` flavour.
- Bluetooth is in the default build (`Q20_WITH_BLUETOOTH=false` leaves it out). The radio is off
  after a fresh installation (`def_bluetooth_on=false`). Not yet run on a phone in this form.
- The Wi-Fi and Bluetooth files come from the card's firmware area instead of the vendor image.
  At boot Android takes the copies whose SHA-256 and size are listed in
  `/vendor/etc/q20-firmware.txt` and places them in a read-only tmpfs; the release kernel's
  Wi-Fi driver looks there by default (patch 0068). `Q20_FIRMWARE_IN_IMAGE=true` still puts the
  files into a `dev` vendor image. Not yet run on a phone.
- No kernel builds in the GPU microcode `a225p5_pm4.fw` any more, for which no licence to
  redistribute is known (patches 0071, 0072). The Classic's GPU, given chip id 2.2.0.6, runs
  `a225_pm4.fw` and `a225_pfp.fw`, which stay built in. With the chip id set to patch level 5
  the kernel asks the file system for `a225p5_pm4.fw`: the installer copies BB10's own copy into
  the card's firmware area, Android checks it and ueventd serves it from
  `/mnt/vendor/q20-firmware`. `check-image.py`, `check-android-config.py` and the `standard`
  flavour refuse a kernel that has it; `standard` images must not carry it. Not yet run on a
  phone.
- A GPU microcode file that cannot be read fails the open of `/dev/kgsl-3d0` instead of
  stopping the kernel (patch 0070), and a successful read logs the names, sizes and versions of
  the microcode. Not yet run on a phone.

### Removed

- Writing a card from the computer: the `mac:` and `qnx` targets of
  `installer/sdcard/sdcard-write.sh`, and the scripts `sdcard-put.sh` (in `installer/sdcard`)
  and `sd-put.sh` (in `tools/host-run`). The installer writes the card, through the phone;
  `sdcard-write.sh` applies a plan to an ordinary file only.

### Fixed

- Kernel, camera (patch 0135): opening a still capture after the preview could panic the
  kernel. The CMA allocator retried a busy range one page further on hundreds of times; each try
  isolated and migrated pageblocks; a race in `free_one_page()` then miscounted the free pages
  of the Normal zone until the OOM killer had nothing left to kill. Contiguous allocations of the
  capture driver now try at most three ranges, each starting behind the last busy one, without
  sleeping or searching again; `free_one_page()` reads the pageblock type again under the zone
  lock; a failed allocation logs one line, and the HAL then takes the still from the preview
  mode.
- Camera HAL: both cameras report sensor orientation 0 (they reported 90 and 270, so apps
  showed the preview turned by 90 degrees). Measured on the phone with the camera test app.
- Sensors: the gyroscope feature is declared, and the magnetometer's calibration attribute
  `cal`, which holds the chip's serial number, is readable by root only (patch 0069).
- The boot chooser reads the battery level from the object BB10 has; an unreadable level is
  reported and the check skipped.
- `kernel/msm8960/build.sh` exited with status 0 when the build failed; a build with a
  configuration fragment recorded a wrong tree state.
- `bb10/loader/make-boot-bundle.sh` printed the command line cut short.
- The serial watcher reopens a port that stops answering; `serial-cmd.sh` says why none came.
- The modem SIM tools host test builds the host version of `qmi-query.c` on Linux too: under
  `-std=c11` glibc did not declare `clock_gettime` and `CLOCK_MONOTONIC`, so `host-tests` failed
  on the CI runners.
- Codec2 software decoders take their linear buffers from shared memory (the BLOB allocator)
  instead of ION: `debug.stagefright.c2-poolmask` in `vendor.prop`. With the default pool the
  3.4 kernel's ION refused the buffers, so software decoders stopped at start (no ringtone,
  notification sound or media on Android 11; on 12L a wake-up loop of SoundPool's decoder
  threads, about 1500 rescheduling IPIs a second). From #71 by Lorenzo Giannoccaro.

[Unreleased]: https://github.com/meowingwhitey/bb2droid/commits/main
