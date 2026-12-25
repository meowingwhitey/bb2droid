<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this
project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html). Release dates
are in UTC.

## [Unreleased]

### Added

- Rear camera (`camera.q20`, `dev` images with the test kernel): it focuses by itself and follows
  the scene, and takes pictures with all 8 megapixels of the sensor, square and upright (3:4)
  ones too, each showing what its preview showed. The preview of both cameras has a drawing path
  of its own with NEON: 30 frames per second at the rear instead of 17. In the dark the exposure
  goes beyond the length of a frame (kernel patch 0159). **Seen on one phone, a Classic with the
  OV8835 under Android 11 with the Snap app (2026-12-24 and 2026-12-25); not run with 12L, with
  the Camera2 app or with the S5K3H7.** The lens' place of rest and the distances reported go by
  the lens of that phone.
- Kernel, rear camera (test configuration): exposures longer than the mode's frame, up to 250 ms
  (patch 0159, the control `V4L2_CID_EXPOSURE_AUTO_PRIORITY`), and for the OV8835 a 4:3 preview
  mode that shows the whole sensor, 1640x1232 at 30 frames per second (patch 0160). **Seen on one
  phone with the OV8835 under Android 11 (2026-12-24 and 2026-12-25); not run with 12L or with
  the S5K3H7.**
- `androidboot.q20.logkmsg=1` (`dev` images) also copies what decides whether an encrypted
  `/data` opens into the kernel log: the logcat tags of vold (`vold`, `Cryptfs`), keystore2, the
  software KeyMint, and the errors of `StorageManagerService` and of the password prompt
  (`CryptKeeper`). **Seen on one phone (2026-12-20): with the word on the command line and a
  `dev` image, `Cryptfs` lines reached the kernel log under an enforcing policy. No start that
  ended in "Decryption unsuccessful" has been recorded this way.** Before the password is accepted
  `adb` is not authorised, so on a configuration without the USB root shell a start that ended
  in "Decryption unsuccessful" left no log of vold. The service starts before `/data` is
  mounted and is not stopped when vold restarts the framework. None of the tags prints the
  password, a key or the dm-crypt table (read in the sources); device paths and error codes do
  end up in the RAM console, which BB10 can read after a reset. `docs/data-encryption.md`, "A
  log of a failed decryption".
- `CONFIG_Q20_LED_RAW` (kernel patch 0154, off in every configuration): two files for root in
  `/sys/devices/platform/q20-led`, `raw` and `dump`, that read and write the LED registers of
  the PMIC without the driver's filter, for finding by experiment what lights the LED. `raw`
  reads any PMIC address 0x000-0x3FF and also writes bits 5:4 of 0x216. Debugging
  only: `check-android-config.py` fails a release or hardened kernel that has it and
  `check-image.py` fails every kernel that has it. Used on one phone (2026-12-20) for the
  finding in the LED entry under "Changed" below.
- A launch that backs out because CPU1 did not park is repeated, and says more about why.
  **Seen on a phone: the back-out, twice, both with the earlier loader and boot chooser
  (2026-12-19 and 2026-12-20); with this loader and boot chooser the steps `info`, `dry`,
  `mmucycle1` and `dry-mmucycle` of `loader-stage.sh`, then rehearsals and three handoffs
  through the boot chooser, with two releases (2026-12-20). No back-out has occurred with
  them: the repeat and the lines printed after a back-out have run in host tests only. After
  the second back-out BB10 showed the notice "A handoff self-test failed" and the `go` process
  stayed, so a new request was answered "already running" until BB10 was restarted; whether
  this boot chooser can still be left in that state is not known (`docs/status.md`).** The first of those launches ended in `LOADER RESULT rc=3
  HANDOFF-ABORTED-CPU1-NOT-PARKED`: CPU0 had masked interrupts, the loader's thread on CPU1 did
  not park within the 50 ms CPU0 waits, and the loader backed out before it switched anything.
  BB10 went on unchanged, with 466 s of the TrustZone watchdog period left against the 420 s a
  launch needs, and the boot chooser stopped there. The thread on CPU1 had run no turn of its
  wait in that time; the likely cause is that it had lost the core and nothing gave it back
  while CPU0 was masked.
  - The boot chooser launches again after this result, and only this one, up to two more times
    (`launch_retries`, 0..2) in the same watchdog period, when the time left (the loader's
    figure, less the seconds since) still covers `launch_min_left` and the steps before the
    loader's next look. Everything after the dry run runs again before each launch: the card
    marker with the attempt's one nonce, the screen, the PMIC watchdog pause, the card read,
    the sha256 comparison of the bundle and the loader, and the loader's own last look, park
    page and Q20Z block. The failure count and the attempt record count the launches as one
    attempt. Otherwise the flow stops as before, now with a notice that says nothing was
    switched. One `pidin` thread list per such return is kept in `state/pidin-not-parked.txt`.
  - `handoff-loader` (version 9) prints, after such a return: a heartbeat of the waiting thread
    as CPU0 read it after masking and at the end of its poll, that thread's status from QNX
    (state, priority, policy, last core), the length of the poll by the timer with its wraps
    counted, and a note in place of the zeros it used to print for words that were never
    written on this way out (the park stub, the wait for CPU1's return, the table switch). The
    end time is now sampled on this way out too. Every run prints the scheduling it was started
    with. In the masked code: the waiting thread stores its turns left on every turn, CPU0 reads
    that word twice, and CPU0's poll for the park reads the timer every 256 turns, as the hold
    loops of the self-tests do.
  - `handoff-loader handoff --prio <11..20>` runs both threads `SCHED_FIFO` at that level around
    the masked section and puts their scheduling back afterwards; the chooser passes it for the
    dry run and the launch when `loader_prio` is set. **Off by default** (`loader_prio=0`):
    what the level does to the rest of BB10 has to be seen on a phone first.
- Documentation: on 2026-12-19 the start-up password prompt of an encrypted phone once showed
  "Decryption unsuccessful" after it had accepted the password. The data was intact and the next
  start opened it; the kernel log of that start has no mount attempt of the data area, and the
  cause is not known. `docs/data-encryption.md` and `docs/install.md` now say: do not press the
  reset button on that screen; restart and try again.
- Documentation, from one phone on 2026-12-20. That phone had the hardened configuration in
  the form meant for daily use (enforcing, encrypted user data, USB debugging and the
  developer options off, `/var/addons` locked with `tools/hardening`). One start of Android
  through the app with `go_confirm=system` and its system dialog worked. Known and without a
  fix: after a handoff BB10 can say "memory card full" for the card's first partition, which
  is empty and takes a write (likely the free count stored on a FAT partition that was
  mounted when QNX stopped; read, not confirmed); twice a USB link needed the cable plugged
  in again. `docs/status.md` has both in its list of known defects. Release folders are
  assembled with the hardened kernel, `hardened.json` and the plain ramdisk; the one on the
  phone has the maintainer's own Google apps package and is not for publication. One without
  Google apps from the present sources has not been booted on a phone.
- Android's side of the LED above the screen, and a light while the camera or the microphone
  is in use. **Seen on one phone with the hardened configuration (2026-12-20): the LED blue
  while the camera is in use and dark when the camera closes; the hardware test app's red,
  green, blue and white; a green blink with the screen off once, on an earlier build of the
  kernel driver. Not seen: magenta for the microphone, the LED going dark at a restart.** The
  kernel driver is off unless the command line has `q20_led=on`, which `hardened.json` and
  `default.json` now have (see the LED entry under "Changed", the entry on patches 0142-0143
  below and `kernel/msm8960/README.md`). Before the interface library was linked into the
  service, a vendor image built alone left Android at its boot animation on a phone.
  - A lights HAL of the device tree (`devices/classic/android/device/lights`,
    `android.hardware.light-service.q20`, AIDL `ILights/default`), the default in place of
    `lights.msm8960`; `Q20_LIGHTS_HAL=caf` builds the old one. It writes the same kernel files:
    the screen's backlight, and the LED, which four lights now share. The first that is lit is
    shown and the next returns when it goes dark: camera or microphone in use, notifications
    (blinking as the framework asks), attention, battery. `lights.msm8960` had no battery light,
    so the LineageOS light capabilities gain the battery LED (75 in place of 11) and the battery
    light settings appear. The backlight goes through the new HAL too; that path was seen on a
    phone only with the old one.
  - The Q20 keys app lights the LED while any app uses the camera (blue), the microphone
    (magenta) or both (white), steady, in place of whatever the LED showed, which returns
    afterwards. It learns of a use from the app-ops service and sets the light through
    `LightsManager`, so it touches no kernel file; the framework switches the light off if the
    app dies. For this the app's process now stays running (`android:persistent`). Two new rows
    of its screen switch each light off (`persist.q20.led.camera`, `persist.q20.led.mic`). A
    phone call lights nothing. The corner dot of the status bar stays off as before.
  - The hardware test app has an eleventh tile, LED: seven colours as the light of a silent
    notification, which the system shows, blinking, once the screen is off. (Its steady colours
    came later, with a permission: see "Changed" below.) The kernel files are tried from a
    root shell as `kernel/msm8960/README.md` describes.
  - Host tests: `devices/classic/android/device/lights/hosttest/run.sh` runs the HAL's logic
    against plain files (backlight value, steady and blinking, the order of the four lights, no
    write for a light that is not shown, a kernel without the nodes); `android/hosttest` checks
    that the build files, the policy label, the init file, the two apps and the documents agree.
- `tools/release/assemble.py` refuses a system image and a vendor image of different builds.
  **Host tests only.** It reads `ro.system.build.fingerprint` and `ro.vendor.build.fingerprint`
  out of the image bytes and refuses the release when they differ, naming both values and the
  `BUILD_DATETIME` that builds one image again to go with the other. Android compares the two
  at every start and shows "There's an internal problem with your device" when they differ;
  one phone showed that dialog after every boot (2026-12-19; on 2026-12-20, with a later
  release, it no longer came up) with a release assembled from a
  system image of one day and a vendor image built alone the next day, because the build puts
  its date into the fingerprint. A fingerprint that is not found in an image gives a NOTE and
  no refusal; `release-info.txt` records both (`system_build_fingerprint`,
  `vendor_build_fingerprint`). `android/build/build.sh` documents `BUILD_DATETIME` (the build
  system's own variable: the build date in seconds) for building one image again for images
  that exist, refuses a value that is not a number and logs it. Seen on one build: a
  vendor image built again that way carries the fingerprint of the older system image once
  `vendor/build.prop` in the out folder has been deleted first (see `docs/building.md`).
- A hardened configuration for a `dev` image on a phone in daily use, **seen on a phone on
  2026-12-18**: every hardware function of the `dev` flavour, without the doors that can be
  closed without losing one. Three pieces: the boot configuration
  `devices/classic/boot/hardened.json` (the development command line without the USB root
  shell, `androidboot.selinux=permissive`, the logcat copy in the kernel log and
  `ignore_loglevel`, with `q20init.usb=off`); the plain ramdisk for a `dev` release
  (`tools/release/assemble.py --ramdisk-mode plain`); and the kernel fragment
  `kernel/msm8960/hardened.config` for `q20_android_test_defconfig` (no `/dev/mem`, no input
  event log, the kernel log for privileged readers only, `CONFIG_STRICT_MEMORY_RWX`, no SysRq,
  no data symbols in `/proc/kallsyms`, SYN cookies). In the kernel of that boot the test
  configuration's built-in initramfs was still there (the fragment takes it out since; see
  "Changed"). `check-android-config.py` and
  `check-image.py` gained `--hardened` for such a kernel. Seen on the phone, with a release of
  exactly these three pieces: it boots to the launcher with SELinux enforcing from boot; adb
  reaches a computer whose key had been authorised, as the user shell, and `adb root` is
  refused by the system setting; there is no serial port; from that shell `dmesg` is refused,
  `/proc/last_kmsg` and debugfs are closed and `/dev/mem` does not exist; the mobile network
  registers with data, Wi-Fi carries traffic, the camera saves a picture, Bluetooth switches
  on. **Not seen on a phone**: the special keys and the trackpad under the enforcing policy, a
  call, sound, adb's dialog for a new computer, the success marker for the boot chooser, the
  first boot after an installation, MTP. `docs/security.md`, "The hardened configuration",
  lists what stays open (a `userdebug` build with test keys among it).
- `android/build/make-keys.py`: the signing keys of a `standard` build in one command, and a
  button for it in the installer window. **Tried with stand-ins for `hdiutil`, and its key
  making with the real `openssl` (LibreSSL 3.3, OpenSSL 3.6, OpenSSL 4.1); no real disk image
  has been made with it.** It does what `android/README.md`, "Signing keys", lists by hand:
  the folder `~/.bb2droid-private` (mode 700), an encrypted APFS disk image in it, the folder
  `keys` on its volume with the six pairs (`releasekey`, `platform`, `shared`, `media`,
  `networkstack`, `testkey`; RSA 2048, self-signed SHA-256 certificate, PKCS#8 DER key without
  a password, as AOSP's `make_key` writes them), `flavour.py check-keys`, and the volume
  detached again unless `--leave-attached` is given. An image that is there is only attached
  and gets the pairs that are missing; no image and no key is ever replaced. The passphrase is
  read without echo, or as one line of standard input, and reaches `hdiutil` on its standard
  input only. `--keys-folder` makes the pairs in a plain folder on any system; the image part
  is macOS only. In the installer window, run from a checkout, **Signing keys ...** opens a
  small window with the passphrase (twice, masked), the image and **Make**, which runs the
  script and shows its lines and the platform certificate's SHA-256; the passphrase is in no
  command word, no log and no file. The commands by hand stay in the README.
- Installer window: a folder that holds several releases is a choice between them. **Run
  against the fake phone on a computer only.** Given a folder that is no release itself and
  holds releases directly in it, as folders or zips (for example `with-gapps/` and
  `without-gapps/`), the "Google apps" box lists them, each with its name, what its
  `release-info.txt` says ("with Google apps", "without Google apps", "does not say whether it
  holds Google apps"), its release id and its flavours. The chosen line is the `--release` of
  the command the window runs; releases without the chosen flavour are greyed out, the only one
  with it is chosen by itself, and with more than one nothing starts until the person chose. A
  folder with one release in it stands for that release, and one release keeps the display
  that only shows. The window still adds nothing to a release and fetches nothing
  (`installer/lib/guiplan.py`, `gui.py`).
- Host test `VendorProperties` (`android/hosttest`): every property the device tree puts into
  `/vendor/build.prop` must have a type `vendor_init` may set. init drops any other line when
  SELinux enforces, which a permissive phone never shows.
- Trackpad: a new default mode, "Keys", in which the kernel turns movement into arrow keys, and
  the earlier behaviour as a second mode, "Pointer". **Seen on a phone on 2026-12-18 in part.**
  Kernel patch 0151 adds up the trackpad's counts per axis and sends one `KEY_UP`, `KEY_DOWN`,
  `KEY_LEFT` or `KEY_RIGHT` per 26 counts on a new input device, `q20-trackpad-keys`; the
  keyboard driver of the Zinwa Q25, which carries the same keyboard and trackpad part, does the
  same, and 26 is its number. In "Pointer" mode the trackpad moves an arrow on the screen, the
  click taps where it points and Alt + click is the secondary button. The settings are files of
  `/sys/devices/platform/q20-trackpad/` (`mode`, `threshold`, `flick`, `guard_ms`), written by
  `/vendor/bin/q20-keys.sh trackpad` (new service `q20-trackpad-apply`) from the properties
  `persist.q20.trackpad.mode` (`keys` or `pointer`), `.threshold` (4 to 255, default 26),
  `.flick` (0, the default and off, or 2 to 10 quick steps up or down for one Page Up or Page
  Down) and `.guard_ms` (0 to 1000, default 150), at boot and whenever one changes; no restart
  is needed. The Q20 keys app has two new rows, the mode and the sensitivity in Keys mode
  (five steps: 10, 18, 26, 40 or 60 counts). The guard time: a touch that starts in the bottom
  15 % of the screen within `guard_ms` after the trackpad sent something is ignored, because a
  thumb on the trackpad brushes the lower edge of the screen. **The kernel and the vendor image
  must be updated together**: the vendor image now configures the old trackpad device as a
  pointer, so with a kernel without patch 0151 every movement draws an arrow, and the key
  layout and device configuration of `q20-trackpad-keys` are in the vendor image. Seen on the
  phone: the device `q20-trackpad-keys` is registered, the mode and the threshold are applied at
  boot, setting the mode property changes the `mode` file, no SELinux denial is logged for any
  of it, and the app shows its two new rows. Movement was exercised by injecting key events,
  not with a finger. **Not seen on a phone**: steps from a real finger and how 26 counts feel,
  movement and click in Pointer mode, the guard time, the page keys of `flick`.
- Settings: a ring around the row that has key focus, and typing on the homepage moves focus to
  a row. **Seen on a phone on 2026-12-18.** Android 12's Settings marks the focused row only by
  the focused state of its background, too faint to follow with a trackpad; a patch draws a
  translucent fill and a 2 dp border in the accent colour over it, on every Settings list, and
  nothing in touch mode. On the homepage, letters and digits typed within 800 ms of each other
  form a prefix, and focus moves to the first row whose title starts with it, then to a row
  with a title word or an extra English word that does (S to Sound, ST to Storage, VOL to
  Sound); the same letter again moves to the next match; the slash key, the Search key and
  Ctrl+K open the Settings search; Home and End move to the first and last row. Seen on the
  phone: the ring on the Display page, and typing on the homepage moved focus to the row and
  hid the header. The other keys of the type-ahead were not tried. The ring and the type-ahead
  follow SableOS for the Zinwa Q25 and were written anew for Android 12L
  (`THIRD-PARTY-NOTICES.md`).
- Lock screen: typing on the hardware keyboard opens the PIN or password entry, **not seen on a
  phone** (no screen lock was set on the test phone). A key that types a digit or a character,
  pressed on the lock screen of a secure keyguard, opens the entry as Space and Menu already
  do; that key and the ones typed until the field is there are typed into it (held for at most
  3 s, never logged, nothing is submitted: Enter still confirms). The PIN field also takes the
  keyboard's digits, which are on letter keys (W alone or Alt+W), and with a hardware keyboard
  the on-screen PIN keys do not take key focus. Touch is unchanged.
- Notifications: keys on the notification that has key focus, **not seen working on a phone**.
  In a short test on 2026-12-18 with the shade open, trackpad down showed no focus mark on a
  notification and Space and D had no visible effect; the test notifications themselves did
  not appear, so the test says nothing either way. Space
  expands or collapses it (it no longer opens it; Enter still does), D, Backspace and Delete
  dismiss it when it can be dismissed, M shows the menu of a long press. A text field inside
  the notification (inline reply) keeps its keys.
- Camera app (the stock Camera2): a layout for a square window and hardware keys, **seen on a
  phone on 2026-12-18** with the kernel of patch 0152 (see "Fixed"), except the zoom. On the
  square screen the app laid the
  preview out as for a portrait window, a small picture with bars above it and at both sides,
  and the trackpad slid into the filmstrip, where key focus landed on Delete. With the patch a
  window whose sides differ by no more than a quarter is laid out by the shape of the picture
  (full-width preview, the bottom bar below it); in the viewfinder Space, Enter and the
  trackpad click press the shutter, trackpad up and down zoom in twelve steps, G opens the
  filmstrip, left and right do nothing; in the filmstrip left and right move between the
  pictures and the Share, Edit, View and Delete buttons do not take key focus. Seen on the
  phone: the preview fills the width of the window with the shutter bar below it; Space, Enter,
  the trackpad click and a tap each saved one picture (9 files before, 13 after); trackpad up
  and down did not leave the preview, trackpad right no longer slides into the filmstrip, and G
  opens it. Whether trackpad up and down zoom was not checked by eye (a dark room). The
  filmstrip's buttons were not tried with keys.
- A LatinIME patch in the series as `held` (**not applied**): a tap on a text field shows the
  on-screen keyboard although a hardware keyboard is attached, and the next hardware key hides
  it. It is LineageOS Gerrit change 512761 by Jis G Jacob (open, not merged) with its
  code unchanged. Held because on this phone every tap on a text field would bring the
  keyboard up.
- A random seed kept across boots (seen on a phone: 5.0 s in that step without a seed, 0.07 s
  with one). One boot stood 47.9
  seconds in init's `vdc keymaster earlyBootEnded` until the kernel logged
  `random: nonblocking pool is initialized`: the board gives the kernel no hardware random
  number generator, and `getrandom()` sleeps until the kernel has counted enough interrupt
  timings. The new `/vendor/bin/q20-entropy` keeps 512 bytes of `/dev/urandom` in
  `/data/vendor/q20-entropy/seed`. `load` runs in `late-fs` right after `q20-boot.sh data-check`,
  before that wait: it mixes the seed in, replaces the file on the card, and only then has the
  kernel count it as 512 bits (`RNDADDENTROPY`), so that no seed is counted in two boots. `save`
  writes a new seed once boot has completed and at shutdown. The first boot on a new `/data` has
  no seed and waits as before; nothing is loaded or kept when `/data` is not the card. **This
  weakens the phone against someone who can read the card**: `/data` is not encrypted in the
  plain configuration, so they know the seed the next boot counts as secret
  (`docs/security.md`, "SELinux"). New domain `q20_entropy`, not permissive, with
  `CAP_SYS_ADMIN` and that one ioctl. The tool was compiled and run on a computer (seed checks,
  replacement, the paths that do not count); the init rules, the policy and the effect on the
  wait have not run on a phone.

- adb beside the USB serial shell, in `dev` images started with `androidboot.q20.usb=acm`
  (`development.json`), **checked on the computer only**. When the serial shell froze there
  was no other way into the phone. The port still starts as the serial port alone; at init's
  `zygote-start`, the first point at which adbd can run, `q20-boot.sh acm-adb` writes the
  gadget configuration serial port + adb (`0525:a4ab`), starts adbd and enables the gadget when
  adbd is ready, or puts the serial port back alone when it is not within 15 seconds. The port
  enumerates again once. `androidboot.q20.acmadb=0` keeps the serial port alone. The watcher
  `q20-acm-guard` now restores whichever configuration is meant (still at most five times) and
  goes back to the serial port alone when adbd stays away; before, it undid such a switch
  within seconds. **This weakens a `dev` image further**: besides the unauthenticated root
  shell, the cable now offers adb without authentication, and adbd runs as root
  (`service.adb.root=1`, set by the helper) without "Rooted debugging" being switched on.
  LineageOS's switch itself is untouched: its service reads `/data/adbroot/enabled` only when it
  starts and takes a change only from the system UID. A `standard` image has none of this. On
  a phone, the same steps typed into the serial shell after boot gave a working `adb devices`,
  `adb shell` and `adb push` beside the serial port (2026-12-17); the init rule, the helper,
  adbd as root and the watcher have not run on a phone. No new SELinux rules (the helpers stay
  in `su`).

- Unattended start (#4), **on the computer only**: the boot chooser's host test plays three
  power-on starts in a row with nothing pressed, each confirmed by the marker Android's own
  helper writes, then a power-on with Volume Down held that stays on BB10 (scenario S53), and
  the same power-ons without an answer from Android, where the third only asks (S53b).
  `bb10/boot-chooser/README.md` has the same sequence as a procedure for a phone, with what the
  chooser's log must show. The shipped default stays `auto=0`: the run on a phone is still to
  be done.

- Android's side of the boot-success marker (#3), **checked on the computer only: it has not
  run on a phone**. Once Android has booted, `q20-boot.sh boot-ok-check` looks for the phone's
  marker key in `/data/vendor/q20-marker/marker.key` (root, `0600`; in no image) and checks
  that Android runs from the card. Only then init mounts the card's first partition (root
  only, its own SELinux label), `q20-boot.sh boot-ok` answers the boot chooser's `B2DTRY.TXT`
  with `B2DOK.TXT` (`b2dok v1 n=<nonce> t=<sha256(K:ok:nonce)>`), and init unmounts the
  partition. That one file is all it writes; a missing or read-only mount, no attempt marker
  or one in another format write nothing. The key is read by `head` into the hash and is never
  a shell variable, an argument or a log line. New helper domain `q20_marker` (permissive in
  `userdebug` like the others; the policy has not been rebuilt with it); result in
  `vendor.q20.boot_ok`. **Nothing puts the key into Android yet**: the installer creates it on
  the BB10 side and the value never leaves the phone, so until it is copied by hand no marker
  is written and automatic start still stops after `max_fails` starts. Host tests: the helper
  under every shell found (`android/hosttest`), and the boot chooser's host test now takes the
  marker Android's helper writes (accepted with the phone's key, rejected with another).

- A window for the installer: `installer/bb2droid gui`, **run against the fake phone on a
  computer only**. It offers the options of `go` and `install` as things to choose (release
  folder or zip, flavour, what happens to the card, whether Android is started afterwards, the
  autostart hook, the SSH key, the checks to skip), a button that looks at the phone and changes
  nothing, and a button that installs. It runs the text installer with those options as a second
  process and shows its stage, the card's progress, its lines and, when it stops, the line that
  says why; the phrases that confirm what is erased are typed into the window and judged by the
  installer, as in a terminal. The internal storage is shown as a place to install to that
  cannot be chosen (Android runs from the microSD card only), and Google apps as what the chosen
  release says about itself (the installer adds none). Needs Python's `tkinter` with Tk 8.6 or
  later; the `python3` of the macOS command line developer tools has Tk 8.5, with which the
  window refuses to open. A question the installer answers with `yes` has Yes and No buttons.
  The launcher of a release zip opens the window when it was double-clicked and finds a Python
  with such a `tkinter` (`python3`, python.org's, Homebrew's), and otherwise says so and runs
  `go` in Terminal as before; `installer/bb2droid-window.command` opens the window from a
  checkout. New host test `installer/hosttest/run-gui.sh`.
- One command from a prepared phone in BB10 to Android booting: `installer/bb2droid go`
  (**run against the fake phone only, not on a phone**). It finds the release (`--release`, the
  current folder, its folder `release`, the one beside the installer, or the newest release
  folder in the current folder; nothing is downloaded), waits for the phone to answer and be
  unlocked, reads from the phone and the card whether this is a first installation or an update,
  and shows one screen with what will be written, erased and kept. The phrases `install` asks for
  are typed there, once, under the lines the installer shows for them: for an update of the
  `standard` flavour that is `update card <size> MiB` and nothing else; erasing a card and the
  `dev` flavour keep their own phrases, and no option answers for the person. Then it runs
  `install`, waits while the person restarts and unlocks the phone when the card was written,
  has the boot chooser rehearse a start, arms it only after a rehearsal that passed, starts
  Android, and for the `dev` flavour waits for the USB serial port of Android's root shell and
  says how long it took. `--dry-run` ends after the screen and changes nothing. After a stop it
  says where it stopped, that the phone is still in BB10 or how to get back, and how to run it
  again; run again, it reads the phone and goes on. Three new phone-side steps
  (`chooser-state`, `chooser-go`, `arm`); a log per run, of the installer's fixed form.
  `docs/install.md` starts with it ("Quick start").

- Optional encryption of `/data` (#38). **Seen on one phone, once (2026-12-19)**: started from
  Settings → Security → Encrypt phone on a nearly empty 26 GiB `/data`, with a screen-lock
  password set and the charger connected. Android stopped its user interface, vold wrote the
  crypto footer and the phone restarted after about 9 seconds, into BB10 as every restart of
  this phone does; the next start of Android encrypted the partition in place in about 2.5
  minutes and showed the password prompt, and after the password Android ran on the encrypted
  partition (`/data` on `dm-0` over `mmcblk0p4`, `vendor.q20.data_state=sd-encrypted`,
  `ro.crypto.state=encrypted`, `ro.crypto.type=block`). Later starts asked for the password
  during the boot, and the success marker for the boot chooser kept working
  (`vendor.q20.marker_key=kept`, `vendor.q20.boot_ok=written`). Once, and not explained, the
  lock screen did not accept the password from the physical keyboard and accepted it from the
  on-screen one. Not seen on a phone: the default password, a `/data` with much data, the
  shrink of an older installation, wrong passwords at the prompt (AOSP starts a factory reset
  after 30), any failure or recovery path. `docs/install.md` has a short section for it
  ("Encrypting your data"). What it is: Android's full-disk encryption (dm-crypt,
  `aes-cbc-essiv:sha256`, key data in a footer at the end of the partition): `fstab.classic`
  carries `encryptable=footer` (never `forceencrypt`), kernel patch 0144 turns on the ARM
  assembler AES in both Android kernels, `q20-boot.sh data-prep` formats a blank user-data
  partition 16 KiB short of its end, and `init.classic.rc` sets `vold.post_fs_data_done`, which
  vold waits for. A new step, `q20-boot.sh data-fstab`, gives the late `mount_all` the flagged
  fstab only when the partition holds a crypto footer, has room for one or is blank, and
  `fstab.classic.plain` (the lines as they were) otherwise: with the flag Android takes a
  `/data` that does not mount for an encrypted one, which would replace the RAM fallback.
  `q20-boot.sh data-check` knows a `/data` on a `dm-*` device and never mounts the RAM fallback
  over a partition with a crypto footer (`vendor.q20.data_state`: `sd-encrypted`,
  `encrypted-pending`, `encrypted-no-footer`). `docs/data-encryption.md` has what the
  encryption does and does not protect, a maintainer procedure for an existing installation
  (back up, shrink the file system by 16 KiB by hand, start from Settings) and the open
  questions. `check-android-config.py` lists what dm-crypt needs; host tests for the three
  steps.

- Higher GPU clock rates as a boot switch (kernel patch 0145; **compiled, not run on a phone**).
  `q20_gpu_mhz=` now also takes `200`, `228`, `266`, `320` and `400`: the rows of the vendor
  kernel's table that come from PLL2, which the kernel then starts and keeps running. Each rate
  is taken only when the core voltage BB10 left reads high enough for it (1.05 V, 1.15 V for
  320 and 400; the phone reads 1.15 V); otherwise a lower rate runs and `/proc/q20_gpu` says
  why. The kernel sends no request for the voltage. The boot configurations keep `192`. The
  camera's `pll2` clock plan shares a PLL2 the GPU code started. The clock is not gated, so a
  higher rate costs power also while nothing is drawn. `make-atags.py` accepts the new values;
  "GPU core clock" in `kernel/msm8960/README.md` has the table.
- GPU clock rate without a boot, in the test kernel only (kernel patches 0146-0147; **compiled,
  not run on a phone**). `echo rate <MHz> > /proc/q20_gpu` moves the GPU's clock to another row
  of the `q20_gpu_mhz=` table with the vendor kernel's sequence for this clock: the divider bank
  that is not in use is programmed and the glitch-free multiplexer is switched to it; a clock
  that stops is switched back. The voltage and PLL2 gates are the boot's. The release kernel
  keeps the boot-only rate. `/proc/q20_gpu` shows both banks, a switch counter and the
  multimedia fabric's clock next to what the stock bus table would ask for the rate: the phone's
  222 MHz covers every rate up to 266 MHz (the stock level of 320 and 400 asks 248 MHz), and no
  bus request is added.
  `tools/perf/run.sh <label> gpu-rates` steps through the rates and times the notification shade
  and the app list at each, stopping at a refusal, a kgsl fault line or 75 C.
- "Q20 Tuner", an app for the GPU and CPU clocks, in the `dev` flavour with the test kernel
  (**on a phone the app starts and its two properties moved the CPU through 384, 756 and 1512 MHz
  and the GPU to 320 MHz and back; its screens were not looked at**). It shows the
  rate the GPU runs at, the rate asked for, a try in progress, the bus figure of the kernel's
  `bus:` line, the hottest SoC sensor and the `rate:`, `pll2:`, `switch:`, `bank` and `bus:`
  lines of `/proc/q20_gpu`, and offers 192, 200, 228, 266, 320 and 400 MHz and "rate of the
  boot", each rate with a line of what is known about it. A choice sets
  `persist.vendor.q20.gpu_mhz`; `q20-boot.sh gpu-rate` applies it at once and at every boot,
  with its 120-second guard as before. The helper now takes only those six rates, and an empty
  request puts the clock back on the rate of the boot at once instead of leaving it until the
  next boot.
  For the CPU the app shows what this kernel has: the cores that are online, and the clock of
  the test kernel's switch (`/proc/q20_cpufreq`, `q20_cpufreq=on`): 384, 756 or 1512 MHz for
  both cores together. There is no governor and no minimum or maximum frequency, because the
  kernel registers no cpufreq driver, and the app says so; if such files exist it shows them
  read only. The new helper `q20-boot.sh cpu-rate` (service `q20-cpu-rate`) applies
  `persist.vendor.q20.cpu_mhz` at once and at every boot, with the same guard
  (`persist.vendor.q20.cpu_mhz_trying`, 120 seconds), puts the cores back on 1512 MHz when the
  request is emptied, and publishes the clock and the state of the switch in
  `vendor.q20.tuner.cpu_mhz` and `vendor.q20.tuner.cpu_state`, since the kernel's file is for
  root only. On a kernel without a switch the app says "not supported by this kernel" for that
  clock and offers no choice.
  The app needs no root and no permission: it is an ordinary app with its own SELinux domain
  (`q20_tuner_app`, given to the package `org.q20.tuner` signed with the platform key), which
  may set the two request properties and read the helpers' marks, `/proc/q20_gpu` and the
  thermal zones. The helpers check every value against their fixed lists. New in the `dev`
  policy: the domains `q20_tuner_app` and `q20_cpu_rate`, the types `q20_tuner_gpu_prop`,
  `q20_tuner_cpu_prop`, `q20_cpu_rate_prop` and `q20_proc_cpufreq`. `docs/security.md`, "The
  clock tuner app and its helpers", lists what this weakens. English and Korean.
- A GPU clock rate kept across boots without another boot bundle, in the `dev` flavour with the
  test kernel (**checked on the computer only, not run on a phone**).
  `setprop persist.vendor.q20.gpu_mhz <MHz>` (root) asks for a rate; unset or empty leaves the
  rate of the boot. Once the boot has completed, and when the property changes later, the new
  helper `q20-boot.sh gpu-rate` writes the rate to `/proc/q20_gpu`. So that a rate the phone
  does not survive is not written at every boot, the helper first records the try in
  `persist.vendor.q20.gpu_mhz_trying` and clears that only after 120 seconds at the rate with
  the clock still there and no kgsl snapshot of a hung GPU. A helper that finds the record when
  it starts clears the request, writes nothing and logs one line; this also happens after a
  restart on purpose during those 120 seconds. A rate the kernel refuses clears the request as
  well. On a kernel without the rate switch the helper logs one line and does nothing. The
  helper has a SELinux domain of its own without a `permissive` line (`q20_gpu_rate`, in the
  `dev` flavour's policy only), `/proc/q20_gpu` and kgsl's snapshot time get labels, and the two
  properties a type. `tools/perf` `gpu-rates` takes `PERF_GPU_KEEP=<MHz>` and sets the property
  when the sweep drew cleanly at that rate. "GPU clock rate kept across boots" in
  `kernel/msm8960/README.md` has the steps.
- Kernel driver for the notification LED (patches 0142-0143, in both Android kernels; its clock,
  values and order of writes changed since and it has lit the LED on a phone in that form, see
  "Changed"): the LED class devices `red`, `green` and `blue` on the PM8922 RGB outputs with
  the blink files `lights.msm8960` writes. Off by default: the boot word `q20_led=probe` only reads
  and logs the PMIC registers, `q20_led=on` registers the LEDs. No boot configuration set the
  word at first (`hardened.json` and `default.json` have it now, see "Changed"); the steps to try the registers are in
  `kernel/msm8960/README.md`. `make-atags.py` knows the word and `check-image.py` checks that the
  driver's PMIC writes go through its one checked function.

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
- `qmi-query data` (`tools/modem-sim`) for IMS packet data calls: without `-f` and with `-I`,
  `-K` or `-6` it reads the settings of both IP families once the call is up, the IPv6 ones on a
  second WDS client bound to IPv6, and writes an IPv6 address, gateway, DNS and P-CSCF list to
  the settings file beside the IPv4 ones. `-6` lets that second client start the network too
  when it has no call, `-D` makes the profile of `-I` ask for IPv4v6, and `-K` writes the
  P-CSCF lines also for a call on a stored profile. The outcome of setting the IP family is
  always one line, and a start that fails prints the call end reason with its name where one
  is known.
- `ims-reg` (`tools/ims-probe`), the one-registration probe: `-P PORT` for a P-CSCF that comes
  without a port, `-A TEXT` for a User-Agent, `-D DOMAIN` in place of the card's home domain,
  `-N` for P-Access-Network-Info with the serving LTE cell, `-6` or an IPv6 `-p` for a first
  REGISTER over IPv6, and `-v` with the status line and the values that explain a refusal. When
  the P-CSCF has closed the TCP connection after its answer, the de-REGISTER goes over a new
  connection between the protected ports instead of failing, and a request that could not be
  sent says at which step and why. The registration code is now `ims-common.h`, shared with
  the two programs below.
- `ims-call` (`tools/ims-probe`): registers as `ims-reg` does, keeps the registration (REGISTER
  again inside the SAs, with new SAs when the network asks for them; the reg event) and places
  one voice call: INVITE with AMR-WB and AMR, PRACK, the timer of the call, RTP and RTCP in both
  payload formats of RFC 4867. Speech comes from an AMR or AMR-WB file sent as it is or from a
  WAV file the program encodes; what the other side sends is written as frames or decoded to a
  WAV file; `-a` uses the phone's microphone and earpiece through the sound card (ALSA) instead.
  The codecs are opencore-amr 0.1.6 and vo-amrwbenc 0.1.3, as source under
  `tools/ims-probe/third_party/` (`THIRD-PARTY-NOTICES.md` A9), with one marked change: a lost
  AMR-WB frame is decoded as a fading repeat of the last sound, where upstream gives silence.
- `imsd` (`tools/ims-probe`): `ims-call` made to stay. It registers and registers again when the
  registration is lost, places and takes voice calls one at a time, and is driven over a Unix
  socket (`dial`, `answer`, `hangup`, DTMF, hold, earpiece or loudspeaker, volume, `register`
  and `deregister`, `status`); the README section "imsd: the daemon" is the contract of that
  socket. A developer tool like the other two: no image contains it and nothing in Android
  talks to it yet.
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
- Kernel patches 0155-0157: the eMMC on SDCC1 behind a write fence (`CONFIG_Q20_EMMC`, in both
  Android configurations, off unless `q20_emmc=on` or `rw` is on the command line), for an
  installation on the internal storage with the images as files in BB10's data partition. Reads
  and card set-up pass; writes pass only inside that partition and inside a sealed allow table
  (`/proc/q20_emmc`); boot areas, RPMB, erase and
  write protection are refused before the controller. `check-image.py` accepts SDCC1 only with
  the fence in the image, and `make-atags.py` knows `q20_emmc`. The eMMC layout it relies on is
  in `docs/research/emmc.md`. Not run on a phone. From pull request #77.

### Changed

- Notification LED driver (kernel patch 0142, rewritten; `q20_led=on` only, which
  `hardened.json` and `default.json` now carry; `development.json` has no room for it under
  the 1024-byte limit of the command line): the LPG banks run from the 32 kHz clock (PMIC 0x140 = `40`) in place of
  the 19.2 MHz BB10's driver sets (`6A`), the PWM values at full are red `36`, green `26`, blue
  `26`, and a light is made in the order bank started (0x13C bits 3:2), then the value (0x13F),
  then the gate. **Seen on one phone (2026-12-20), by hand with the raw register files of
  patch 0154: with the 19.2 MHz clock the LED stays dark under Linux, in BB10's set-up and in
  the very state BB10 had lit it in; with nothing but 0x140 changed to `40` it lights at once,
  and `36`/`26`/`26` looked close to white. Confirmed on the same phone the same day: the value
  must be written while the bank runs. The driver as it was then, value first and 0x13C after
  it, left the LED dark on a boot where BB10 handed over with its LED off, with every register
  as intended (`dc 46 c5 36 40 40 64`, gate set); one more write of 0x13F, of the very value
  that was there, lit it at once, for each colour. With the driver's sequence as it is now the LED lit on that
  phone, hardened configuration: blue for the camera, the hardware test app's red, green, blue
  and white, also on a boot where BB10 handed over with its LED off. The LED going dark at a
  restart has not been seen.** BB10's own driver writes in that order (read from its code). On a boot
  where BB10 handed over with its LED blinking, the earlier order did light the LED; why is not
  explained. Why the 19.2 MHz clock does not reach the LPG after the handoff is not established
  either. Android's 1-255 scales onto 1 to the value at full, so no brightness above 0 is dark;
  the write filter lets 0x140 = `40` and values up to the colour's value at full through. The
  values at full are the ones that looked close to white: the period of the PWM is not
  established (the tree's `pm8xxx-pwm.c` would make it 6 bits, BB10's code treats the value as
  8 bits, and `FF` was accepted and lit). The blink toggles the gate bits alone and leaves the
  banks running, so no value is written again at a turn; that a bank keeps its value across a
  closed gate is not confirmed. 0x216 (bits 5:4, the supply of the LED) read BB10's setting and
  is not written. Open: the
  driver leaves 0x140 = `40` in the banks it used; BB10's driver writes `6A` itself when it sets
  a bank up, so BB10's LED should work after a restart into BB10, which has not been checked on
  a phone. Patches 0145, 0146 and 0153 change only in the blob ids of their `index` lines.
- The hardware test app switches the LED on and off itself, and is a privileged app for that.
  **Seen on one phone (2026-12-20, hardened configuration): the screen set red, green, blue and
  white directly, with the permission. The other colours and the reading back were not
  recorded.** **This weakens the app's isolation**:
  `docs/security.md` says what it can and cannot do now.
  - The LED screen's colour buttons (red, green, blue, white, yellow, cyan, magenta, off) set
    the light steadily and at once through `LightsManager`: a `LightsSession` on the one light the
    system hands to apps, the camera and microphone light of the lights HAL, which the HAL
    shows in place of the notification and battery lights. The screen reads the light back and
    shows what it is. The `LightsSession` ends when the screen is left or the app leaves the
    foreground. `LightsManager` carries a colour and nothing else, so the blink test stays a
    notification ("Notification blink, screen off", key `B`, in the colour last picked).
    Without the permission (an older image, an APK installed on its own) the screen says so
    and offers the notification blink only.
  - For this the app holds `android.permission.CONTROL_DEVICE_LIGHTS` (`signature|privileged`).
    It moves from `/vendor/app` to `/system/system_ext/priv-app` (so from the vendor image to
    the system image), because Android gives a privileged app of the vendor image only
    permissions marked `vendorPrivileged`. Its allow-list
    (`/system/system_ext/etc/permissions/privapp-permissions-org.bb2droid.hwtest.xml`) names
    that one permission. Still signed with the build's default key, no shared user id, the
    public SDK only. Version 1.2 (`versionCode` 3).
  - The Q20 keys app opens its `LightsSession` when its process starts with the phone instead of
    at the first use of a camera or microphone. Of two on one light the system serves
    the older, so the camera and microphone light is what the LED shows during a use even with
    the test screen open, and the test's colour at any other time.
  - `android/hosttest` checks the module (privileged, `system_ext`, no certificate, no platform
    API), that the allow-list holds the one permission and is installed in the app's
    partition, that the manifest asks for nothing else the list would have to name, and that
    the screen closes its `LightsSession` on leaving.
- The hardened kernel has no built-in initramfs. **Seen on one phone: a kernel built this way
  booted (2026-12-19).** Kernel patch
  0153 lets the test configuration's drivers (sound, camera, torch, modem, charging, standby
  and the others of `arch/arm/mach-msm/Kconfig`) be built with an empty
  `CONFIG_INITRAMFS_SOURCE` as well as with the test list, and `kernel/msm8960/hardened.config`
  now empties it: no busybox and no `/init` that opens a root shell on the USB serial port are
  in that kernel, whatever the command line says (until now `q20init.usb=off` in
  `hardened.json` kept that shell closed; the word stays, for a test kernel built without the
  fragment). Consequences: the boot bundle of such a kernel must carry the Android ramdisk
  (`make-atags.py` refuses one without, as for the release kernel), and a ramdisk the kernel
  cannot unpack ends in a kernel panic. The zImage is about 0.8 MiB smaller.
  `check-android-config.py --hardened` and `check-image.py --hardened` require the empty value,
  no test-initramfs file in `build-info.txt` and no more than the kernel's own empty list in
  vmlinux. `q20_android_test_defconfig` without the fragment gives the same configuration as
  before; `q20_android_defconfig` keeps every one of these drivers off. **Every kernel must be
  rebuilt** (the series changed). The phone that booted the hardened configuration on
  2026-12-18 ran the fragment as it was before this.
- No helper domain of the vendor SELinux policy is permissive any more. **Built into no image
  yet; not run on a phone.** `q20_data`, `q20_wdt_guard` and `q20_marker` lose their
  `permissive` lines. For `q20_data` the fallback of `/data` to RAM moved to init first:
  `q20-boot.sh data-check` no longer mounts; when the card is not on `/data` and nothing speaks
  for an encrypted partition it sets `vendor.q20.data_ram=/data` (new property type
  `q20_data_mount_prop`, set by `q20_data` alone), and the next command of the same `late-fs`
  action is init's `mount tmpfs tmpfs ${vendor.q20.data_ram:-/dev/q20-data-idle} …`. On a boot
  that needs no fallback the tmpfs goes to an empty folder in `/dev` and is unmounted by the
  command after it. `q20_data` loses `sys_admin`, the mount and relabel rights on `/data` and
  its access to selinuxfs. The other two keep their rules: `q20_wdt_guard` was seen on the
  enforcing phone only as far as reading the command line (the boot configurations set no
  deadline), and `q20_marker` wrote the marker on a phone whose whole policy was permissive.
  What a missing rule would cost: no tmpfs for a card that does not mount (that start of Android
  does not come up; the card is not touched); no clean reboot before
  a watchdog deadline; no success marker, so that the boot chooser counts starts as
  unconfirmed. None of these paths has run on a phone in this form.
- Kernel patches 0151 and 0152 say what ran on a phone (text only): 0151's device and settings
  on 2026-12-18, not steps from a finger; 0152 in ordinary handoffs on 2026-12-18, while its two
  new paths (a request word 0 beside a closed acknowledge word, a PLL2 found running) have not
  been hit on a phone since.
- SELinux enforces from boot with `hardened.json`, **seen on a phone on 2026-12-18**
  (`default.json` and `development.json` still boot permissive). The helper domains
  `q20_firmware`, `q20_settings` and `q20_keys` are no longer permissive: they ran on the
  enforcing phone without a line in the audit log. `q20_data`, `q20_wdt_guard` and `q20_marker`
  still were then (the entry above). The camera HAL's properties have a type of their own (`q20_camera_prop`) in place
  of `vendor_default_prop`, `persist.vendor.camera.privapp.list` is labelled and readable by
  `cameraserver`, and four harmless refusals are no longer logged (`system_server` reading
  `/proc/last_kmsg`, the media provider's recovery folder, the Adreno libraries' look into
  `/data/local/tmp`, the root shell's `df`). The only denials left on that boot were Google
  Play services reading the adb properties and one app reading `/proc/version`. **Not seen on
  a phone**: what a special key does under the enforcing policy, and the parts of the helpers
  that only a first boot or an image with its own firmware copies reaches.
- Every image sets `kernel.dmesg_restrict=1`, `fs.suid_dumpable=0`, `fs.protected_symlinks=1`,
  `fs.protected_hardlinks=1` and `net.ipv4.tcp_syncookies=1` at boot (the last only with a
  kernel that has SYN cookies), and debugfs in a `dev` image is for root alone (0750). **Seen
  on a phone on 2026-12-18** (the values read back; `fs.protected_hardlinks` was not read).
  `adb shell dmesg` now needs root, and apps and `atrace` cannot write trace markers.
- Screen density 193 in place of 240, **seen on a phone on 2026-12-18** (193 in effect; quick
  settings fit). 720x720 is now 597x597 dp, one step below the 600 dp at which the framework
  and the apps take their tablet layouts. It is the value the LineageOS tree for the Zinwa Q25
  uses for the same 720x720 panel. A screen holds more: four rows of the Settings list and
  eight quick-settings tiles where 240 showed two and a half and six. **Text and touch targets
  are smaller**: a 48 dp target is 58 px, about 5.1 mm, and 14 sp text is 17 px, about 1.5 mm.
  `ro.sf.lcd_density` and `TARGET_SCREEN_DENSITY` change together, the build keeps `hdpi`
  resources, and `androidboot.q20.density=<dpi>` on the command line still overrides the value.
  The setup wizard has not been run at this density.
- Launcher: the square screen is laid out as portrait, and the grid is 5 columns by 4 rows in
  place of 4 by 4. **Seen on a phone on 2026-12-18**: hotseat at the bottom, five columns, All
  apps at full width, key focus visible. The launcher decides landscape from the available
  size, and on a square display the status bar alone makes the width the larger side, so the
  phone got the landscape layout: the hotseat as a column on the right, All apps and its search
  field narrowed by that column. A patch treats a window with square bounds as not landscape.
  The grid `5_by_4` of the device overlay (64 dp icons, five hotseat icons, its own default
  layout `default_workspace_5x4.xml`) replaces `4_by_4`. **The home screen layout is reset
  once**: the launcher stored the name of the old grid, that name is gone, and the new grid
  starts from the default layout. Apps and their data stay. A phone on which another grid was
  chosen under "Wallpaper & style > App grid" keeps that grid.
- Lock screen: dimensions for the square panel at density 193, **not seen on a phone** (no
  screen lock was set on the test phone). A SystemUI overlay sets the padding of the lock icon
  (22 px; with the original 48 px nothing of the 86 px box was left for the icon) and takes the
  space above the PIN, pattern or password view away, the two values the LineageOS tree for the
  Zinwa Q25 has; and it shrinks the spacing of the PIN pad, which with the original values
  needs 613 dp of the 573 dp under the status bar, so that the PIN box was drawn over the top
  row of keys. With the new values, those SableOS uses for the Q25, the same parts take 507 dp.
  Computed from the layout files.
- BB10 boots without the chooser dialog by default, **seen on a phone**: BB10 booted with
  `boot_dialog=0` and showed no dialog, and Start Android in the app then started Android.
  The dialog at every BB10 boot, with its countdown, its
  "Stay on BB10" button and its skip key, was a nuisance. Now BB10 simply boots, and Android is
  started only when you ask for it: Start Android in the Boot Chooser app, `boot-chooser.sh go`
  in a root shell, or `installer/bb2droid go` from the computer. The setting is the one that
  existed, `boot_dialog`; its default is now `0`, in `settings.example` and in the script for a
  settings file without the key. With `boot_dialog=0` the boot flow still judges the previous
  Android attempt (the failure count and the success marker) and then ends: no dialog, no wait
  for the unlock, no tool is run, and `auto`, `default`, `countdown`, the skip key at boot and
  the marker `B2DNEXT.TXT` start nothing. The dialog stays as an option and works as before:
  "Chooser at boot" in the app's settings, or `boot-chooser.sh set boot_dialog 1`.
  **A phone that is already installed keeps the dialog**: its settings file says
  `boot_dialog=1`, and an update does not change that file. To switch, run
  `sh /var/addons/bb2droid/data/boot-chooser.sh set boot_dialog 0` in a BB10 root shell, or turn
  "Chooser at boot" off in the app. The host test starts from the new default in new scenarios
  (S55, S56) and turns the dialog on for the scenarios that are about it.

- The macOS launcher of a release zip (`Install bb2droid.command`) runs `installer/bb2droid go`
  in place of `guided`: after the double-click, the key and the one confirmation, it goes all the
  way to the start of Android. `guided`, which ends after the installation, stays as a command.

- Speed of the Android image, **built and checked on the computer only: nothing of this has been
  measured on a phone** ([#48](https://github.com/meowingwhitey/bb2droid/issues/48)).
  - The apps used most are compiled ahead of time in the image: Settings and its search, the input
    method, the file picker, the installer dialogs, contacts, clock, calculator, the browser, the
    WebView's Java part, the LineageOS settings and the Bluetooth app. Until now only the system
    UI and the launcher were; the others ran in the interpreter after every new system image until
    the phone had spent a night idle on the charger. The system image grows by about 150 MiB.
  - Settings' compiled code is taken at run time (**built into an image, not run on a
    phone**). The build compiled Settings for a class loader with the two optional window
    libraries (`androidx.window.extensions`, `androidx.window.sidecar`), the image had neither,
    and the phone refused `Settings.odex` at every start. The image now carries both libraries,
    and a source patch (`frameworks_base-q20-window-library-paths.patch`) makes their permissions
    files name the jars under `/system/system_ext`, the path the build records in the compiled
    code: ART compares the two paths as strings.
  - `services.jar` is compiled in full (`speed`) in the image. The phone-side filter for the
    other system server jars is left unset: with `speed` there the phone booted once and then
    looped ("Executing untrusted code from /data/dalvik-cache").
  - Installed apps whose compiled code a new system image has made stale are compiled again from
    their profiles ten minutes to an hour after the boot (`pm.dexopt.post-boot=speed-profile`),
    not only by the idle job.
  - No mini debug information for code compiled on the phone (`dalvik.vm.minidebuginfo`,
    `dalvik.vm.dex2oat-minidebuginfo`): the native backtrace of a tombstone no longer names Java
    methods that the JIT or the phone's dex2oat compiled.
  - `system_server` keeps its state files in binary XML again, the Android 12 default
    (`persist.sys.binary_xml` is no longer set to `false`). Files under `/data/system` are then no
    longer text; `abx2xml <file> -` prints one.
  - ueventd shares the relabelling of `/sys` at boot among its handler processes
    (`parallel_restorecon`).
  - `tools/perf` records these settings with every measurement.

- Less work for the GPU in the system UI. Measured on a phone before these changes (2026-12-14,
  the image without them): pulling the notification shade took 46 ms a frame (median; 97 % of
  the frames late, GPU 86 % busy), opening the app drawer 23 ms; at a quarter of the pixels the
  shade took 18 ms, so the limit is the GPU's fill rate (Adreno 225 at 192 MHz, which also
  composes every layer). **The changes themselves were built and checked on the computer only
  and have not run on a phone.**
  - No `ScreenDecorOverlay` windows: two full-screen translucent layers that SurfaceFlinger
    blended into every frame, on a panel without rounded corners or a cutout
    (`config_enablePrivacyDot` is `false` in a SystemUI overlay). The green corner dot that
    stays on while the microphone or the camera is in use is gone; the privacy chip of the status
    bar and of the quick settings still appears.
  - The notification shade is opaque for the whole pull, so SurfaceFlinger composes nothing
    underneath it: what is behind the shade turns black at once instead of darkening gradually.
    A SystemUI patch (`frameworks_base-q20-opaque-shade-scrim.patch`) behind the property
    `persist.sysui.opaque_shade_scrim`, which the image sets to `true`;
    `setprop persist.sysui.opaque_shade_scrim false` and a restart of SystemUI bring the fade
    back.
  - The launcher marks its window opaque while All apps covers the screen, as it already did on
    devices with window blur, so the wallpaper underneath is no longer composed
    (`packages_apps_Trebuchet-q20-opaque-surface-without-blur.patch`).
  - The wallpaper is never scaled (`config_wallpaperMaxScale` is 1): it no longer zooms while the
    shade or the app drawer opens, and it is shown at its own size instead of 10 % larger.
  - On the GPU path apps and the system UI redraw the whole window in every frame
    (`debug.hwui.use_partial_updates=false`, `init.classic.rc`) instead of asking the driver to
    keep the previous frame, which costs a copy of the whole window per frame with this driver. A
    frame that changes little is no longer cheaper than a full one.
  - The panel of the notification shade has square top corners
    (`notification_scrim_corner_radius` is 0), so that the notification list is clipped by a
    rectangle. The notifications keep their rounded corners.
  - `tools/perf` records the new switches; `android/hosttest` checks the overlay values, the
    property and the two patches.
  - One picture per task snapshot instead of two (`config_lowResTaskSnapshotScale` is 0): leaving
    an app no longer scales its snapshot to half size and writes a second JPEG file to the card.
    Nothing changes on screen; the recents screen loads the full picture.
  - `tools/perf` records the StrictMode switch `persist.sys.strictmode.disable` (LineageOS
    already sets it to `true` in every build that is not an `eng` build, so nothing changes in
    the image) and three run-time trial switches: `persist.debug.shell_starting_surface`,
    `ro.logd.kernel`, `debug.sf.latch_unsignaled`.

- SELinux device policy, as preparation for enforcing mode. The phone still boots permissive.
  One phone has booted with the policy and was switched to enforcing at run time for a few
  minutes; **the rules written after that trial (the last item below) have not run on a phone**
  ([#35](https://github.com/meowingwhitey/bb2droid/issues/35),
  [#34](https://github.com/meowingwhitey/bb2droid/issues/34)).
  - The nodes the HAL services use get labels (battery, backlight, sensors, card statistics, GPU
    clock, Wi-Fi driver parameters, memory tunables); the software gatekeeper and the clearkey DRM
    service, which ran in init's domain, get the domains of AOSP's default services.
  - `persist.q20.key.*` has a property type that only system-UID apps and init may set;
    `q20.keys.stop` and the boot helpers' results have types too.
  - The root helpers of `init.classic.rc` leave the `su` domain for domains of their own
    (`q20_data`, `q20_firmware`, `q20_settings`, `q20_wdt_guard`, `q20_keys`). These are
    permissive in `userdebug` builds until their denial log from a phone is clean. The `dev`
    flavour's serial root shell and its companions stay in `su`; their rules are in a policy
    folder that only a `dev` image includes.
  - `/mnt/vendor/q20-firmware` is mounted with the new type `q20_firmware_file`, and the Wi-Fi
    address helper runs with group `wifi`.
  - Notification LED, for a kernel with the LED driver (patches 0142-0143, `q20_led=on`):
    `init.classic.rc` gives the lights HAL the files it writes for a blinking light,
    `/sys/class/leds/red/device/{lock,grpfreq,grppwm,blink}`, instead of
    `/sys/class/leds/<colour>/blink`, which nothing has; these four and the three LED devices
    under `/sys/devices/platform/q20-led` are labelled `sysfs_leds`. Not run on a phone.
  - `tools/selinux/denials.sh` lists the denials of a running phone, deduplicated;
    `docs/security.md` ("Moving to enforcing") has the steps from permissive to enforcing and
    the way back from each. The neverallow checks stay off: the legacy qcom policy the build
    includes fails them by itself.
  - After the first boot and a run-time enforcing trial on a phone: the Wi-Fi HAL may read the
    per-phone calibration file, which gets a type of its own (`q20_wifi_nvram_file`; under
    enforcement Wi-Fi did not come up). In a `dev` image, services may write to the serial port
    a shell command hands them (`input`, `am`, `svc` and `cmd` failed there). The serial shell
    service is now `vendor.q20-acm-shell`: init accepts the trigger that starts a stopped shell
    again only for a service with a vendor name. `ro.bluetooth.library_name` gets a type zygote
    may read. Labels for the data partition's size file, the input devices' name files (the
    key helper no longer reads plain `sysfs` files), `/proc/last_kmsg` and the mass-storage
    gadget's file.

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
- With `q20_kbl=auto` a touch on the screen lights the keyboard as a key does, at most twice a
  second, so the keys are lit before the first key press (patches 0140, 0141);
  `q20_kbl_touch=off` leaves the touches out. Not yet run on a phone.

### Removed

- The ueventd entries that opened `/dev/kgsl-2d0` and `/dev/kgsl-2d1` to everyone. No kernel of
  the series creates the nodes (`CONFIG_MSM_KGSL_2D` is off).
- Boot chooser settings: the value `default=ask` (#11), **checked on the computer only; the
  chooser on a phone is unchanged until the next installation**. Development versions read it
  as `auto=0` with `default=bbos`; no release wrote it. `default=` now takes `android` or `bbos`
  only. A settings file with any other value there, `ask` included, gets BB10 as the default and
  no automatic start whatever `auto=` says, and the chooser's log says so; until now a value
  that was not accepted became `android` and `auto=` stayed as written. A file without the key
  still gets `android`. Host test scenario S54.

- Writing a card from the computer: the `mac:` and `qnx` targets of
  `installer/sdcard/sdcard-write.sh`, and the scripts `sdcard-put.sh` (in `installer/sdcard`)
  and `sd-put.sh` (in `tools/host-run`). The installer writes the card, through the phone;
  `sdcard-write.sh` applies a plan to an ordinary file only.

### Fixed

- Kernel, memory (patch 0158, every configuration): marking a pageblock for compaction also
  changed the type of the block after it, so an allocation from the contiguous area that covered
  two blocks or more failed at once, or lost 4 MB of the free counter. **Seen on one phone (a
  Classic with the OV8835 under Android 11, 2026-12-24): before it the second full-size picture
  got no buffers and 128 MB were missing after 24 starts of the camera; with it nothing was
  missing after more than 100. Not run with 12L or with the S5K3H7.** It is the likely cause of
  the full-size rear stills that are refused (#43) and of the lost free memory behind #79. Two
  corrections Linux got in 3.7 and 3.13.
- Encrypted `/data`: vold's password check holds where it could fail for a moment
  (`android/patches/system_vold-q20-fde-password-check-holds.patch`, the first patch of this
  project for `system/vold`). **Seen on one phone: the fault, three times (2026-12-19 and
  2026-12-20, each time on the hardened configuration; a restart and the same password opened
  the data). The patch has booted three times on that phone since: the right password opened
  the data by the ordinary path each time; none of the added paths has run on a phone, and
  whether the fault is gone is not known.** The password prompt showed "Decryption unsuccessful" after the right password,
  with intact data: vold's check returns -1 for every failure that is not a wrong password. The
  patch removes a dm-crypt device left by an earlier check of the same boot, waits 10 s instead
  of 1 s for the node of the new device and removes the device when the node does not come,
  reports a device it could not remove after a wrong password, and tries the KeyMint signature
  a second time. Which of these the phone needs is not known; each writes a line under the tag
  `Cryptfs` when it acts. `docs/data-encryption.md`, "Decryption unsuccessful with the right
  password".
- Kernel, rear camera (patch 0112, test configuration): the capture node of the S5K3H7 reports
  the Bayer order GRBG (`pgAA`, `Qg10` on the default path) instead of GBRG. **Seen on one phone
  (2026-12-20): the fault, and after the change red objects red in the preview of the camera
  app. Stills and the Q10's OV8835 are not checked.** With GBRG the
  preview of the camera app showed red objects blue and blue ones yellowish, the exchange of red
  and blue that GBRG gives on a GRBG sensor; the front camera, which BB10 reports with the same
  colour filter code, showed the right colours as GRBG. The camera HAL takes the order from the
  node and is unchanged. The order of the other rear module, the OV8835 (BGGR), is unchanged.
- Android gets the boot chooser's marker key by itself (#3). Seen on one phone: after an update
  of an existing installation the first start reported `vendor.q20.marker_key=placed` and
  `vendor.q20.boot_ok=written` under enforcing, with no denial for the two domains; what the
  boot chooser then records on BB10 has not been read yet. Until now nothing copied the key from BB10 to Android, so a new installation
  reported `vendor.q20.boot_ok=no-key` at every start, the boot chooser counted every start as
  unconfirmed, and on the hardened configuration (no root shell) the key could not be put
  there by hand either. Now the installer's `wifi-bt` step has the phone copy the key from
  `state/marker.key` into a last slot, `marker-key`, of the card's firmware area (MiB 1 to 3,
  outside every partition): 64 hex digits and a line end, with their SHA-256 in the area's
  header. The key does not pass through the computer and is in no record line or log; the
  slot takes no pin, since only the phone knows the key. In Android, `q20-boot.sh
  marker-key-import` (post-fs-data, domain `q20_firmware`, which already reads the area) checks
  the slot and writes `/data/vendor/q20-marker/marker.key` when `/data` is the card's partition
  and the file is missing or holds something else, so the key is also back after Android's
  data was reset or wiped (`--wipe-android-data`). Result in `vendor.q20.marker_key` (`placed`,
  `kept`, `no-data`, `no-area`, `no-slot`, `bad-slot`, `failed`) and one `q20-marker-key:`
  kernel log line. An installation made before the slot existed gets it when `bb2droid
  install` is run again: only the firmware area is written, and the Android image on the card
  has to be one that has the new step. `uninstall` clears the copy with the area. New in the
  policy: `q20_firmware` may make and replace the key file (`q20_marker_data_file`) and read
  `/proc/mounts`; `q20_marker` stays read-only. The copy of the firmware area that
  `firmware-import` keeps in its tmpfs while it runs is now for root alone. A weakening that
  comes with it: the key is now also on the card outside Android's data, readable by whoever
  reads the card in another device, also when Android's data is encrypted
  (`docs/security.md`).

- Every WebView stayed white in the hardened configuration (the built-in browser showed nothing
  for any address). The debugfs folder had been made `0750`; the zygote holds the trace marker in
  it open, and the WebView zygote, which is not root, aborted at each fork when it could not open
  it again. The folder is now `0751`. Seen on a phone, and with the fix the browser showed a page
  on the same phone.
- A freshly installed phone had no mobile data and could not call. Seen on a phone after the
  first installation from nothing: the RIL held every data call (`ro.vendor.q20.ril.data_default`
  was `hold`, and the phones used so far had the release written into their user data by hand),
  and no published boot configuration carried `q20_modem_allow`, so a call was answered "not
  supported". The default is now `on`, and `hardened.json` carries `q20_modem_allow=wms,voice`.
  On that phone, after the new vendor image and boot bundle: data connected on LTE within a
  minute of boot without anything typed. A call with this configuration has not been made yet.
- The boot chooser's app could not be installed when BB10 did not start its installer daemon.
  Seen on a phone, after the restart that followed an uninstall: two install jobs got no result
  in 180 s each and no daemon ran; started by hand, it did the same job in 12 s.
  `device-install.sh` now starts the daemon itself when a job has no result after 20 s and no
  daemon runs. **The new path has not run on a phone.**
- The installer goes by what a release opens on the USB port, not by the name of its flavour,
  **host tests only: not run on a phone**. A hardened `dev` release (plain ramdisk,
  `hardened.json`) starts no root shell on USB, and its first installation through the window
  showed two errors: the installer asked for the phrase `open to anyone with a cable`, which is
  not true of it, and `go` waited for the shell's USB serial port and ended with `no-android`
  although Android had started. `tools/release/assemble.py` now writes `boot` into
  `release.json` (per flavour: `usb_root_shell`, `ramdisk_debug`, `selinux`, read back from the
  finished bundle). The installer asks for the phrase only for a release with the shell or the
  debug ramdisk, says of a `dev` release without both what it is, and `go` then only watches
  that BB10 does not come back, as for `standard`. A release without `boot` is treated as
  before, by its flavour; a release folder made earlier has to be assembled again to say it.
  The window shows the same under "Flavour" once a release is chosen.
- When one of the boot chooser's own phone scripts fails (placing the chooser, installing or
  removing its app), the installer's message now ends with the reason that script gave (its
  `FAIL` line: a text of the script, with paths, modes and hashes). Before, the reason could
  only be seen by running again with `--show-phone-output`, and the window showed none. The
  rest of what the phone answers is still shown only with that option, and nothing of it is
  written to the log.

- With SELinux enforcing, the mobile network and the camera work, **seen on a phone on
  2026-12-18**. init reads `/vendor/build.prop` with the rights of `vendor_init` and, enforcing,
  dropped `vendor.rild.libpath` (the radio daemon then had no library: no SIM, no network) and
  the camera's two queue sizes (no picture was saved). `vendor_init` may now set both types.
  `ro.kernel.ebpf.supported` and `audio.offload.disable`, which have no type of their own and
  are read by system processes, moved from `vendor.prop` to `system.prop`.
- Settings: the header no longer stays over the rows when focus moves by key. **Seen on a phone
  on 2026-12-18.** The list under a
  collapsing header is as tall as the window and is pushed down by the header; a touch scroll
  collapses the header, a list that scrolls to follow key focus (trackpad, D-pad, Tab) did not,
  so the focused row could be below the screen. A SettingsLib patch collapses the header when
  focus moves outside it while the window is not in touch mode, a device overlay starts every
  such page with the header collapsed (a drag down at the top of the list still expands it),
  and a Settings patch does the same for the homepage: its header (title and search bar) is
  shown when focus is in it or on the first row and hidden when focus is on another row. A
  second overlay takes the empty 104 dp of the invisible account picture off the top of the
  homepage. Seen on the phone: the Display page opens with the header collapsed and scrolls to
  its last row and back, and typing on the homepage moved focus to a row and hid the header.
  A first test showed that the homepage was still broken for the arrow keys: the page's
  content takes focus when it opens, and the keys scrolled the page with no row in focus. The
  patch now sends focus that lands on the content on to the first row. Seen on the phone with
  that change: the first arrow down puts the ring on the first row with the header still
  shown, the rows after it hide the header, focus reaches the last row ("About phone") and
  comes back up, and the trackpad click opens the page of the focused row.
- Kernel, camera: two states BB10 handed over on 2026-12-18 left the camera without a picture,
  and one of them ended in a panic (patch 0152). **The kernel with the patch ran on a phone in
  an ordinary handoff; neither state has occurred again, so the two new paths have not run on
  a phone.**
  - BB10 left the RPM request word of rail L16 at 0 beside the closed acknowledge word. The
    kernel refused every power-up of the camera in that boot and answered "busy", which the
    camera HAL takes for "the other camera is still powered": it tried again 7 to 10 times a
    second, each time with four new buffers from the CMA area. After about 12 s the kernel
    panicked with "Out of memory and no killable processes", the Normal zone's free counter
    at about 2 MB while its free lists held 563 MB, and the watchdog restarted the phone. Now
    a request word of 0 beside a closed acknowledge word counts as closed (the acknowledge
    word is what the RPM has applied; one log line the first time), a refusal is an I/O error,
    which the HAL does not retry every 100 ms, and the capture driver keeps up to 6 freed
    buffers for 10 s and gives them to the next allocation of the same size. Where the
    kernel's count of free pages is lost is not known.
  - BB10 left PLL2 running (a handoff about 20 s after the unlock, with the GPU just busy).
    The kernel does not touch a PLL2 it did not start, so the stream ran on PLL8 alone and
    delivered no frame; the camera app showed "Can't connect to the camera". Now a PLL2 that
    is found running, locked and with BB10's values is used as it is; that path never starts
    or stops it. A stream on PLL8 alone still delivers no frame at 1640x926 (binned); the
    reason is not established.

  In the ordinary handoff (PLL2 off as found) the camera app opened and took pictures, and in
  five open and close cycles the streams delivered frames each time (about 300 frames and
  about 185 delivered per 5 s, no overflow), no `alloc_contig_range` failure was logged and
  the free-page counter agreed with the free lists.
- Android, init: a `standard` image carried the definitions of the `dev` flavour's root
  services, **checked on the computer only**. Both flavours installed the same rc files, so the
  five services that run as root in the unrestricted `su` domain (`vendor.q20-acm-shell`,
  `q20-acm-adb`, `q20-acm-guard`, `q20-logkmsg`, `q20-gltest`) were defined in every image, and
  only the actions that start them tested `ro.vendor.q20.flavour=dev`. Both flavours are
  `userdebug`; on a `standard` image booted permissive, a process allowed to reach init's
  property socket could have asked init for one of them by name (`ctl.start`). The five
  definitions, their actions and the rest of the USB serial mode are now in
  `init.classic.dev.rc`, which `device.mk` installs for the `dev` flavour alone and
  `init.classic.rc` imports; a `standard` image has no such file and no such service. As a
  second check, `q20-boot.sh acm-adb` and `acm-guard` write one line to the kernel log and end
  unless the flavour is `dev` and the command line has `androidboot.q20.usb=acm`. In a `dev`
  image the triggers and conditions are the same. One order changes: init reads an imported
  file after the file that imports it, so `q20-gltest` (`androidboot.q20.gltest=1`) is now
  started after the other `early-boot` actions of `init.classic.rc`, which with
  `androidboot.q20.gfx=adreno` is after the wait for `/dev/kgsl-3d0` and not before it.
  `docs/security.md` lists the five helpers and where they are installed, and now also says
  what the process-group mount gives `system_server` and what the boot chooser's app channel
  can switch back on. Seen on a phone with a `dev` image: init reads the new file, the serial shell
  and adb beside it come up as before. **Not run**: any `standard` image.

- Android, init: `stop`, `restart`, `class_stop` and `class_reset` killed nothing, and neither
  did the SIGTERM and SIGKILL passes at shutdown or system_server's kill of an app's process
  group. Seen on a phone on 2026-12-17: `ctl.stop adbd` and `ctl.restart adbd` logged "Sending
  signal 9 to service 'adbd' ... process group", the process lived on and `init.svc.adbd`
  stayed `stopping`. Android 12L keeps a group per service and per app under the cgroup v2
  root `/sys/fs/cgroup`; the 3.4 kernel has no cgroup v2, so no group was ever made (199
  `createProcessGroup` failures in the kernel log of that boot) and the kill takes a missing
  group for an empty one. `init.classic.rc` now mounts a cgroup v1 hierarchy without
  controllers at that path in `on early-init`, owner `system`.
  **Measured on a phone, at run time only**: with the same mount and `chown` typed into a root
  shell after boot (SELinux permissive), a service started after it sat in
  `name=q20procgroup:/uid_<uid>/pid_<pid>`, `stop` ended it (state `stopped`, kernel log
  "Successfully killed process cgroup"), `start` brought it back, and the log had no denial
  naming cgroup.
  Seen on a phone since: the mount from init, whole boots with it, groups for apps, the policy
  switched to enforcing at run time, shutdown. **Not run**: a boot that is enforcing from the start. A boot with it differs
  from every boot so far, because stops that AOSP's rc files and the framework always issued
  now take effect: `restart apexd` at `post-fs-data`, the restart of the USB serial shell at
  `zygote-start` (it ends what was started from that shell), zygote's `onrestart restart`
  list, `stop adbd` when USB debugging is switched off, `stop; start`, and the services killed
  before the unmount at shutdown. `ueventd` starts before the mount and stays without a group.
  The app freezer stays off by itself (it needs `cgroup.freeze` of cgroup v2). One policy rule
  pair is added, from the sources: system_server may create folders of type `cgroup` (AOSP
  allows it on `cgroup_v2` only), for the groups of processes forked by the WebView and app
  zygotes. `q20-keys.sh stop` and the reader's exit with its parent stay as they are.
- Kernel, GPU (patches 0148-0150; **compiled, not run on a phone**): a handoff with the GPU
  still drawing ended in a panic about a minute later and the phone went back to BB10. BB10 had
  left a fault in the GPU's SMMU with the faulting access stalled (`FSR 0x4000000a`), which kept
  the GPU busy (`RBBM_STATUS 0x80050110`) through its reset; kgsl waited 20 s for an idle GPU at
  the first open of `/dev/kgsl-3d0` and its hang snapshot then spun on a lock that was not one.
  The bring-up's smmu step now clears such a fault and terminates the stalled access (`FSR`
  written back, `RESUME` = 1) before it switches translation off, pulses the core reset once
  more and waits up to 50 ms for `RBBM_STATUS 0x110`; when the GPU stays busy it stops with one
  line naming the registers, kgsl is not registered and the boot goes on without a GPU (and
  without a picture). kgsl
  fails the first open of a busy GPU with `-EBUSY` instead of waiting and dumping, and the
  snapshot no longer takes the head of the process list for a process. A handoff with an idle
  GPU gets one more register read. Whether the GPU recovers is not known until the state comes
  up again on a phone; "GPU busy at the handoff" in `kernel/msm8960/README.md` has the lines to
  look for.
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
- `tools/host-run/serial-push.sh` checks the copy with `md5sum` where `md5` is missing (Linux),
  and stops when the computer gives no sum instead of comparing two empty ones.
- `tools/host-run/handoff.sh` no longer hands over with the screen off, where the panel stays
  dark (issue #7): after the dry run it asks for a key press, waits about 20 s for the screen and
  stops before anything is started if it stays off. It says so, and shows the display register,
  before the wait for the watchdog as well. `BB2DROID_PANEL_OFF=go` hands over anyway.
- The boot chooser exports the TrustZone watchdog state at the pet itself, and tries again right
  after a failed try (six tries in all, with a cancel taken between them), instead of asking for
  the status 2 s after the pet first. On a phone the status came 3 s after the pet, found the
  shared buffer already reused (token `UNVERIFIED`) and the chooser waited a whole period of
  480 s more. `tools/perf` reads both forms of the wait in the chooser's log.
- Switching USB debugging on or off could make the android gadget's FunctionFS callbacks
  dereference a NULL device while adb was not in the function list, and Android's
  `panic_on_oops` would restart the phone (patches 0136, 0137). Not yet run on a phone.
- Microphone capture through the copy callback: a read of more or less than one period got
  one DSP buffer at most while ALSA counted every frame as read, and a short read handed the
  rest of a buffer back to the DSP unread. The copy now fills every frame it is asked for, in
  order, returns an error when no buffer comes within 5 s, and keeps the lengths the DSP
  reports within the buffer (patches 0138, 0139, test configuration). Not yet run on a phone
  with this series.

[Unreleased]: https://github.com/meowingwhitey/bb2droid/commits/main
