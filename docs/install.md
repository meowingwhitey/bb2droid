<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Installation

> **Part of this page has run on a phone: one phone, once.**
> The installer described here, `installer/bb2droid`, passes its tests against a fake phone on a
> computer ([`installer/README.md`](../installer/README.md) says what the fake can and cannot
> show). On one BlackBerry Classic these have run, each once, with the `dev` flavour: `status`,
> `install --dry-run`, `install` as an update of a card that already had the bb2droid layout, a
> second `install` that changed nothing, a rehearsal, a real start with the handoff, and an
> Android boot to the setup wizard with the user data on the card.
> Also on that phone, once: `uninstall` ([removal.md](removal.md)), then an `install` that placed
> the tools and stopped at the app because the phone was locked (the lock check now stops it
> before the app step instead).
> **Not yet run on a device:** a first installation that erases a whole card,
> starting Android from the app's button, `--with-autostart` on a phone without a hook,
> `--wipe-android-data`, `--wipe-data`, an interrupted installation, the `standard` flavour,
> copying the phone's Wi-Fi, Bluetooth and GPU files to the card, and stopping before the app on a
> locked phone.
> Each step below says which of the two it is. The output blocks come from the fake phone.
> There is also no published release yet: the files the installer takes have to come from your
> own build ([building.md](building.md)).

This guide is for a developer who is at home in a terminal and has never seen this project. It
takes you from a rooted BlackBerry Classic to a running Android, and back.

## What you will end up with

- A BlackBerry Classic that still boots BlackBerry 10 from its internal storage, unchanged.
- An app on the BB10 home screen, **Boot Chooser**, and a small root service behind it. From the
  app, or from a dialog shown after BB10 has booted, you start Android.
- Android 12L (LineageOS 19.1) on a microSD card. Restarting Android brings BB10 back.

Android on this phone is not complete. There is no camera and no GPS. Sound, and in images built
for it telephony, exist only in `dev` images with the test kernel: no VoLTE, no emergency calls.
The battery is charged without supervision by Android. Read the [status table](status.md) before
you start.

## Risks

Read all of this first.

- **Rooting is the risky part, and it is not done by this project.** bb2droid needs a phone that
  is already rooted with AutoRoot. Rooting reflashes the phone's OS image with a patched one and
  **wipes the phone**. A failed flash can leave a phone that does not boot.
- **A rooted phone is a weaker phone.** After rooting, any BB10 app can become root. This stays
  so after bb2droid is removed.
- **The microSD card is erased** and repartitioned. BB10 cannot use the card for its own files
  while it holds Android. The installer asks you to type a phrase before it erases anything.
- **The handoff can fail.** The AP watchdog keeps running through the handoff, and the code
  relies on it: when the payload stops or the kernel does not start, the watchdog resets the
  phone and BB10 boots again. How the phone recovers from every kind of failed handoff has not
  been characterised.
- **Android on this phone is not secure.** Test-key signed, SELinux permissive, user data
  unencrypted on a removable card. See [security.md](security.md). Do not keep data on it that
  you cannot afford to lose or expose.
- **Charging.** Android does not control the charger. Do not leave the phone charging unattended
  while Android runs.
- **No emergency calls while Android runs.** Other calls work only in `dev` images built with
  telephony, with the test kernel ([Mobile network](#mobile-network-dev-images-with-telephony)).

bb2droid does not write to the phone's boot areas, OS partitions or modem calibration data.
What it places on the phone is listed in [removal.md](removal.md).

## What you need

### The phone

- A **BlackBerry Classic, model SQC100-1**, running **BB10 10.3.3.3216**. No other model and no
  other OS version is supported: part of the software is tied to this exact firmware build and
  refuses to run on anything else.
- How to check by hand: on the phone, Settings → About shows the model and the OS version. Not
  verified for this page.
- The installer checks it too, and refuses any other phone before it changes anything: it
  compares two stock programs of the firmware (`/proc/boot/bide-msm8x60`,
  `/proc/boot/trustzone-msm8x60`) with the sizes, and later the SHA-256, of build 10.3.3.3216. It
  does not read the model name, the PIN or any serial number.

### A rooted phone

The phone must be rooted with **AutoRoot** (<https://bb10.root.sx>). Follow its own instructions.
bb2droid does not include AutoRoot or anything made with it.

Notes from rooting the one phone this project was developed on. They are taken from the records
made at the time. **As performed once, not re-verified**: an already rooted phone cannot be
rooted again to check them.

What was used: AutoRoot v4 and its flashing tool `bb10mt` (the Apple silicon macOS build), with
the official BlackBerry autoloader for 10.3.3.3216 as input. The tool needed `libusb` and `lzo`
from Homebrew and found them through `DYLD_FALLBACK_LIBRARY_PATH=/opt/homebrew/lib`.

Where it differed from the usual procedure:

1. **Neither loader table had a working entry for the SQC100-1.** The loader table in the
   AutoRoot v4 archive (`bb10mt.ini`) had no entry for this phone's hardware ID. The latest table
   in the AutoRoot author's repository assigns it the loader `LDR_68`, the same loader as for a
   Q10 (SQN100-3). That loader was sent completely (100%) but did not start, and the phone booted
   as usual. The tool's device list has a second Classic hardware ID, and the table assigns that
   one the loader `LDR_00`. `LDR_00` is the loader that ran on this phone.
2. **That loader had to be taken from the official autoloader.** In the archive's `loaders.dat`,
   `LDR_00` could not be read: its CRC32 did not match. `bb10mt autoloader loaders` extracted the
   loaders from the official autoloader. The file it produced for the other Classic hardware ID
   was placed in a `loaders/` folder inside the folder the tool was run from, renamed to carry
   this phone's hardware ID: `loader_<hardware ID>-00.bin`, the ID written as eight hexadecimal
   digits in upper case. The tool uses a file there in preference to its table. The flash log
   confirms it: its `loader:` line names that file.
3. **SSH keys.** The archive carries an `authorized_keys2` file holding the AutoRoot author's
   key, and SSH host keys dated 2015. Both were replaced with newly generated keys before the
   patched image was built. The patched image was then checked: it held the new key and no copy
   of the archive's key.
4. **Passcode.** The boot ROM asked for the device passcode before the loader was sent. The
   prompt showed ten attempts.
5. **Order of connecting.** The tool was started first, with the phone switched off and the cable
   unplugged. Then the cable was plugged into the switched-off phone. `bb10mt info` was run
   before `bb10mt flash`.
6. **Mac USB port.** After an earlier read-only check, one USB port of the Mac kept treating the
   disconnected phone as connected (`LIBUSB_ERROR_IO`), and no new connection was made on that
   port. On another port it worked at once.
7. **Tool output.** `bb10mt` holds back its output when it writes to a pipe. Run under
   `script -q -t 0`, which gives it a pseudo-terminal, it printed as it went.

What was flashed, and how it showed that it had worked:

- Two files made by `bb10mt batch` from the autoloader and AutoRoot's `patch.txt`: the patched OS
  image (`.0.unsigned`) and the stock radio image (`.1.signed`). For each, the tool printed
  `Send signature` and `Done`, then `Rebooting phone...`. Flashing took about four minutes.
- `bb10mt nuke` and anything that writes the boot areas or the modem calibration data were not
  used. Every bricked phone found when this was looked into had been bricked that way.
- The phone started to the home screen without the setup wizard. About four minutes after the
  flash ended, AutoRoot's install log on the phone reported `SUCCESS`, and root SSH over USB
  answered with the new key.
- After a later restart with no USB cable attached, root SSH did not come up until BlackBerry
  World had been opened once.

What it did to the phone:

- The phone was wiped. Contacts, messages, accounts and installed apps were lost; there had been
  no way to back them up. A copy of the shared storage had been taken.
- The device passcode was gone.
- The phone's clock was back in 2018.

The same `bb10mt batch` run also produced the signed stock OS image (`.0.signed`). Flashing it
with the stock radio image in the same way is the way back to stock. That has not been done on
this phone.

TODO: the records do not give the arguments passed to `bb10mt autoloader loaders`. Find them in
the tool's own help and add them here once checked.

### Everything else

- **A computer** with Python 3.8 or later and OpenSSH (`ssh`). Nothing else: the installer uses
  the Python standard library only and needs no Docker. It was written and tested on macOS;
  Linux should work and is not tested.
- **A release folder**: the files to install and a `release.json` that lists each with its size
  and SHA-256. See [Step 1](#step-1-get-a-release-folder). A release zip holds one, with the
  installer: see [From a release zip](#from-a-release-zip-macos).
- **A microSD card.** The layout takes 256 MiB for BB10, the size of the `system` and `vendor`
  images (3 GiB and 256 MiB in the current build) and at least 1 GiB for user data; the
  installer refuses a card that is too small. Writing through the phone is slow, about 1 MiB
  per second on the one phone and card it was measured with; whether a faster card changes that
  has not been measured.
  The card stays in the phone the whole time: it is written through the phone, never in a card
  reader.
- **A USB cable** that carries data.
- **Your SSH key for the phone's root account**, the one you put on the phone when you rooted
  it. The installer never reads the key file; it passes its path to `ssh`. It never asks for the
  device passcode.

## Back up first

- Rooting wipes the phone. Back up what you need from BB10 before you root.
- **Everything on the microSD card will be erased.** Copy it elsewhere first. The installer
  backs nothing up.
- After installation BB10 will see a small, empty partition on the card. If BB10 offers to
  format the card, decline.

## From a release zip (macOS)

*Not yet run from a published release: there is none yet. The zip, its checks and the launcher
have run only against the fake phone on a computer. What the launcher runs is the installer of
the [steps](#steps) below, which has run on one phone.*

A release is to be published as one zip, `bb2droid-<release>-standard.zip`, with a `.sha256`
file next to it. The zip holds the release folder, the installer and a launcher for macOS
([`tools/release/README.md`](../tools/release/README.md), "Release zip", says what is in it). On
a Mac:

1. **Check the download.** In Terminal, in the folder that holds both files:
   `shasum -a 256 -c bb2droid-<release>-standard.zip.sha256`. It must print `OK`.
2. **Unzip it**: double-click the zip. Finder makes a folder `bb2droid-<release>-standard`.
3. **Double-click `Install bb2droid.command`** in that folder. Terminal opens and runs it. If macOS
   does not open it because it cannot check it (the launcher is not signed): System Settings →
   Privacy & Security → **Open Anyway**; or type `sh` and a blank in Terminal, drag the file into
   the window and press Return. *Not verified for this page:* what macOS shows for the launcher
   of a downloaded zip.
4. **Python.** The launcher needs `python3` (3.8 or later) and says so when it is missing. On a
   Mac without the command line developer tools, macOS then offers to install them; they include
   `python3`. Install them and double-click the launcher again.
5. **Your key**, asked once: the path of the SSH key for the phone's root account (type it, or
   drag the key file into the window). It is remembered as `ssh_key=` in
   `~/.config/bb2droid/config` ([Step 2](#step-2-tell-the-installer-where-your-key-is)); the key
   file is never opened.
6. **The phone, read only.** After you press Return it runs `status` and `install --dry-run`
   ([Steps 3 and 4](#step-3-connect-the-phone-and-look-at-it)) and shows what they print. The
   installer finds the phone's USB network by itself; it did so on the Mac it ran on. If the
   installer refuses something, fix it and press Return to look again.
7. **What you will type.** It lists the phrases the installation will ask for: `open to anyone
   with a cable` for the `dev` flavour, and before the card is written `erase card <size> MiB`
   (a card without the bb2droid layout: the whole card is erased) or `update card <size> MiB` (a
   card that has the layout). When the dry run could read the card, it shows the exact phrase.
   Nothing is changed until you type `yes`.
8. **The installation** ([Step 5](#step-5-install)). Writing the card is slow: an update took
   about 13 minutes on the phone in the latest run (19 minutes in an earlier one). **Keep the
   phone unlocked, with its screen on, until the window says the installation has finished.**
   The Boot Chooser app is installed last, and BB10's app installer installs nothing while the
   phone is locked or its screen is off. If the phone has locked anyway, the installer stops
   before the app and keeps everything done so far; the window asks you to unlock the phone and
   press Return, and goes on with the app.
9. **What next.** The window ends with it: restart BB10 when the card was written
   ([Step 6](#step-6-restart-bb10)), then rehearse from the Boot Chooser app and arm the chooser
   ([Step 7](#step-7-rehearse-then-arm); it prints a command that arms it over SSH with your key),
   how to return to BB10, and the command that removes bb2droid again
   (`installer/bb2droid uninstall` in the unzipped folder, [Removal](#removal)).

The same from Terminal, in the unzipped folder: `installer/bb2droid guided --release release`,
or without the questions and explanations `installer/bb2droid install --release release`.
`shasum -a 256 -c SHA256SUMS` in that folder checks every file of it.

`install` and `guided` also take the zip itself: `--release bb2droid-<release>-standard.zip`.
The zip is checked before anything is unpacked and before the phone is contacted: one folder,
plain names, no links, every file listed in `SHA256SUMS` with its SHA-256, and every file of
`release.json` with its size and SHA-256. Its release folder is then unpacked into
`~/.config/bb2droid/cache/releases/`. That needs as much free space as the release folder holds
(about 3.5 GB for a release with raw images); unpacking a new release removes the one unpacked
before. Images packed with xz are unpacked into `~/.config/bb2droid/cache/` as well, as from any
release folder. Delete those folders after the installation if you need the space.

## Steps

All commands are run from the repository root on the computer. Under each heading is whether
the step has run on a device; "run on a device" always means one phone, once. The output blocks
are from the installer's host tests, where a folder stands in for the phone.

### Step 1: Get a release folder

*This step does not touch the phone. A `dev` folder made this way is what was installed on a
device; a `standard` folder has not been made or installed.*

There is no published release. A release folder is a plain folder with `release.json` and the
files it names; the format is described at the top of
[`installer/lib/release.py`](../installer/lib/release.py), and
[`tools/release/assemble.py`](../tools/release/README.md) makes one from build outputs. The
files are the outputs of the builds in [building.md](building.md): the five BB10 tools,
`boot-chooser.sh`, `start.sh`, `settings.example`, the boot bundle, the Boot Chooser app
package, `system.img` and `vendor.img` (optionally xz-compressed), and optionally the autostart
hook.

A release zip made by [`tools/release/package.py`](../tools/release/README.md#release-zip) holds such
a folder as `release/`, and `--release` takes the zip itself as well
([above](#from-a-release-zip-macos)).

The installer checks every file against `release.json` and refuses the whole folder when one
differs. That check protects against a damaged or mixed-up folder. It does not tell you who made
the files: nothing is signed.

### Step 2: Tell the installer where your key is

*Run on a device: the installer reached the phone with a key given this way.*

```sh
mkdir -p ~/.config/bb2droid && chmod 700 ~/.config/bb2droid
echo 'ssh_key=/path/to/your/private/key' > ~/.config/bb2droid/config
chmod 600 ~/.config/bb2droid/config
```

Or give `--ssh-key /path/to/your/private/key` with every command. Do not put the key inside the
repository.

The installer connects to `root@169.254.0.1`, the phone's address on its USB network, and to
nothing else. It keeps its own list of known host keys in `~/.config/bb2droid/known_hosts`: the
phone's host key is recorded at the first connection and has to be the same from then on. If you
reflash or re-root the phone, delete that file. The phone's SSH server is from 2015; the
installer asks `ssh` for the old algorithms it completes (an `ssh-rsa` key, and a key exchange,
cipher and MAC of that time), so your `ssh` must still have them.

### Step 3: Connect the phone and look at it

*Run on a device.*

Put the microSD card into the phone. Start the phone, unlock it and connect it by USB. After a
restart of the phone, root SSH answers only once the root boot chain has started: without an
autostart hook that means after BlackBerry World has been opened once.

```sh
installer/bb2droid status
```

This only reads. Output from the fake phone, before an installation:

```text
root shell:        yes
AutoRoot:          found
firmware files:    sizes of BB10 10.3.3.3216
card:              present
battery:           80 %
free space:        500000 KiB
installation:      none
autostart hook:    none
/var/rootdata:     sticky bit unset
Wi-Fi/BT files:    not copied
phone lock:        unlocked
on the phone:      nothing of bb2droid
other add-ons:     0
```

`phone lock` is whether the phone's own lock screen is up. The stock app installer installs
nothing while the phone is locked, so `install` needs it unlocked when it gets to the app.

### Step 4: Dry run

*Run on a device, on a phone that already had an installation.*

```sh
installer/bb2droid install --release /path/to/release --dry-run
```

Checks the release folder, looks at the phone and reports for each step whether it would be
done. It changes nothing on the phone or the card. On a phone without the tools it cannot yet
measure the card, so it cannot say whether the card is large enough.

### Step 5: Install

*Run on a device as an update: the card already had the bb2droid layout, so system and vendor
were replaced (1143 MiB written and read back in about 19 minutes) and the phrase was the
`update card` one. A second run then changed nothing. Not yet run on a device: a first
installation, which erases the whole card and asks for the phrase shown below; placing the
autostart hook.*

```sh
installer/bb2droid install --release /path/to/release
```

What it does, in this order. Each step first checks whether the phone already is as the step
would leave it and then skips it, so the command can be run again at any time: on an installed
phone it changes nothing, and after an interruption it continues.

| Step | What happens |
|---|---|
| release | Every file of the release is compared with `release.json`. A mismatch ends the run before the phone is contacted |
| probe | Read-only. Refuses: no root shell; no AutoRoot; another phone or firmware; no card; battery under 30 %; less than 32 MiB free; an installation made by hand before the project was renamed (`/var/addons/q20boot`); a `/var/addons/bb2droid` that was not placed by this installer; a start of Android in progress |
| tools | Places the BB10 tools, the boot chooser and the boot bundle under `/var/addons/bb2droid`, with the chooser turned off, and creates the secret key for the card markers on the phone |
| firmware | Compares the SHA-256 of the two stock programs with build 10.3.3.3216 |
| sticky | Sets the sticky bit on `/var/rootdata` if it is not set |
| card | Partitions the card and writes `system` and `vendor`, after you typed the phrase it shows. A card that already has the layout is updated instead: see [Updating](#options-and-special-cases) |
| wifi-bt | Copies BB10's own Wi-Fi firmware, Wi-Fi calibration file, Bluetooth patch file and GPU microcode into the card's firmware area, on the phone: see [Wi-Fi and Bluetooth files](#wi-fi-and-bluetooth-files) |
| app | Installs the Boot Chooser app through the stock installer. If the phone is locked at that moment, the run stops here and says so; unlock the phone and run the command again |
| hook | Records whether an autostart hook is on the phone; places one only with `--with-autostart` |
| finish | Turns the chooser on, in rehearsal mode, starts the service the app talks to, and asks the chooser whether that service runs and whether it accepts its run folder |

Everything placed is recorded in a manifest on the phone, `/var/addons/bb2droid/manifest`.
Removal follows that manifest.

Before the first write to the card the installer stops and shows what will be erased. From the
fake phone, with a 1536 MiB card:

```text
The microSD card in the phone: 1536 MiB, no partition table.
ERASED: THE WHOLE CARD. Every partition and every file on it is lost, including photos and other files BB10 stored there and the user data of an earlier Android installation.
Copy anything you need off the card before you continue.
To continue, type exactly:  erase card 1536 MiB
>
```

Anything other than the phrase ends the run with the card untouched. No option skips the
question.

The card is written through the phone, and that is slow: expect about 1 MiB per second,
writing and reading back together (measured once: 1143 MiB in about 19 minutes, an update
that replaced both images). A first installation writes a few MiB more than that; it has not
been timed. Each range is read back on the phone and compared by SHA-256, and the partition
table is written last. Keep the phone connected, awake and unlocked: the app step needs the
phone unlocked (see `phone lock` above), and comes after the card.

The run ends with a summary and the path of its log. Exit status: 0 done, 3 refused, 4 a step
failed.

### Step 6: Restart BB10

*Not yet run on a device after a first installation: the run on a device was an update, which
does not write the partition table.*

BB10 has to read the new partition table. Restart the phone. If BB10 offers to format the card,
decline. After the restart, unlock the phone (and open BlackBerry World once if you have no
autostart hook). After an update the installer asks for a restart as well, because it writes
the card with the card's BB10 partition unmounted; the same holds when it only wrote the
card's firmware area.

### Step 7: Rehearse, then arm

*Run on a device: a rehearsal, and a real start (which needs the chooser armed) that ended in
Android's setup wizard; also the chooser's start when BB10 starts, and its choice dialog. Not
yet run on a device: starting any of this from the app's button.*

A new installation is in rehearsal mode (`armed=0`). Open **Boot Chooser** on the BB10 home
screen and start Android: the boot chooser goes through every step except the handoff itself
and undoes its changes. If the app reports that the rehearsal passed, arm the chooser from a
root shell on the phone:

```sh
sh /var/addons/bb2droid/data/boot-chooser.sh set armed 1
```

The next start from the app is real. Leave automatic start off (the default).

The installer starts the service the app talks to at the end of the installation and says so in
its last lines. If it says the service did not start, restart the phone: the service starts at
every start of BB10.

What to expect of a start: after it begins, the chooser waits for the stock software to service
the TrustZone watchdog the next time, and until then the screen does not change. That wait was
up to about 8 minutes. It is not a hang.

## Options and special cases

**Not yet run on a device**, except where an item says otherwise.

- **Updating.** *Run on a device.* Run `install` with a newer release folder. On a card that
  already has the bb2droid layout only `system` and `vendor` are replaced; the partition table,
  the BB10 partition and the Android user data are kept, and the phrase to type is
  `update card <size> MiB`. The chooser goes back to rehearsal mode. When the card holds user
  data, the installer prints a note with the question: user data from a build with a different
  set of system apps may keep Android from starting. That was seen on a device: over user data
  left by a build that had Google apps, Android's system server restarted in a loop.
- **Erasing only the Android user data: `--wipe-android-data`.** For the case above, and for
  images signed with another certificate than the ones on the card (the installer refuses to
  update over those, because Android cannot use the existing user data then). On a card that
  already has the layout it replaces `system` and `vendor` as an update does and overwrites the
  first MiB of the user-data partition with zeros. Android formats a user-data partition that
  starts with zeros at its next start (seen on a device with a partition zeroed by hand: the
  formatting took 8 seconds and the boot completed). **Lost:** the apps installed in Android,
  their data, accounts and settings. **Kept:** the partition table and the card's BB10
  partition with the files BB10 stored there. The phrase to type is
  `erase android data <size of the user-data partition> MiB`.
- **Erasing the whole card again: `--wipe-data`.** On a card that already has the layout it
  writes the whole card anew, as a first installation does. **Lost:** everything on the card,
  the BB10 partition and its files included. The phrase is `erase card <size> MiB`. The two
  options exclude each other.
- **The autostart hook** is not placed by default. Without it, the boot chooser starts only
  after BlackBerry World has been opened once after each restart of the phone. With
  `--with-autostart` the installer places the hook, but only on a phone that has none: a hook
  file that is already there is recorded as not ours and never replaced or removed. The hook has
  a failsafe against a boot loop: after three starts of BB10 in a row that did not keep running
  for ten minutes it stops starting the boot chooser, and holding Volume Down while BB10 comes up
  skips it once ([`bb10/autostart-hook/README.md`](../bb10/autostart-hook/README.md)). *The
  failsafe has run only in host tests, not yet on a device;* that is why the hook is still not
  placed by default.
- **The dev flavour** (`--flavour dev`). *Run on a device; the `standard` flavour has not.* It
  installs the development boot bundle and images: Android
  then starts with a root shell on the USB port, a debug ramdisk and input logging. The phone is
  open to anyone with a cable, and the installer asks you to type exactly that.
- **After an interruption** (cable pulled, phone restarted) run the same command again. If the
  installer says its lock is still held and no other run is active, add `--break-lock`. To give
  up instead, `installer/bb2droid uninstall` removes what was placed.
- **Battery or free space cannot be read.** `--skip-check battery` or `--skip-check space`
  continues without that check.
- **A locked phone.** *Not yet run on a device; what it guards against was seen on one:* the
  stock app installer gave no answer for three minutes to an install while the phone was
  locked, twice, and installed the same file within seconds once it was unlocked. Right before
  the app step the installer reads whether the phone is locked. If it is, the run stops with a
  message, keeps everything done so far, and the next `install` continues with the app. If the
  phone locks itself during the app step, the run fails with the same advice. Removing the app
  (`uninstall`) works on a locked phone.
- `--show-phone-output` prints what the phone-side scripts answer. That output is never written
  to the log.

## Wi-Fi and Bluetooth files

*Not yet run on a device.* The paths and hashes of the files were read on a phone running BB10
10.3.3.3216.

Android needs three files that come with BB10: the Wi-Fi firmware of the BCM4334 chip, the Wi-Fi
calibration (NVRAM) file of the phone's hardware variant, and the Bluetooth patch file. They are
BlackBerry's and Broadcom's and may not be passed on, so no bb2droid image or release holds them.
A fourth file is copied the same way: the GPU microcode described [below](#the-gpu-microcode).
The installer's `wifi-bt` step takes them from your own phone:

- A script on the phone reads them where BB10 keeps them (`/lib/firmware/bcm/`,
  `/lib/firmware/bluetooth/`, `/usr/lib/graphics/msm8960/`), copies them into the installer's
  private folder on the phone and compares each copy with the size and SHA-256 of the file of
  BB10 10.3.3.3216
  ([`installer/lib/profile.py`](../installer/lib/profile.py)). The calibration file is the one
  BB10 itself uses: the one its links in `/var/wlan/` point to. Nothing that identifies the phone
  is read to choose it.
- The files that match are written into the card's **firmware area**: MiB 1 to 3 of the card,
  between the partition table and the BB10 partition, outside every partition, where BB10's apps
  cannot reach them. The area is read back and compared. Only states and hashes come back to the
  computer; the files never pass through it.
- Android reads the area at every boot, checks each file against its own list of SHA-256 values,
  and uses only files that match.

A file that is missing on the phone or is not the known one is left out, and the installer says
so. Android then runs without Wi-Fi when a Wi-Fi file is left out, and Bluetooth runs on the
chip's own firmware without the patch (how well that works is not known). If the installer says
your phone's calibration file is not one it knows, your phone may be another hardware variant:
please report it ([Filing an issue](#filing-an-issue)). For the GPU microcode, see below.

An update leaves the area alone when the files are unchanged. `uninstall` overwrites the area
with zeros ([removal.md](removal.md)).

### The GPU microcode

The fourth file is `/usr/lib/graphics/msm8960/pm4_microcode_a225_v2.fw`, the microcode of the
Adreno 225 GPU for MSM8960 chips of patch level 5. Android's kernel asks for it as
`a225p5_pm4.fw`, and only when the chip id it gives the GPU driver says patch level 5. By
default the Classic's kernel gives the id 2.2.0.6 (an MSM8960 v3), which uses two other
microcode files that are built into the kernel. No licence allows anyone to pass
`a225p5_pm4.fw` on, so no kernel image or release holds it, and the phone's own BB10 copy (the
same bytes) is its only source. It is copied for the case that someone changes the kernel
switch `board_q20_gpu.chipid` to give patch level 5 (`0x02020005`, or `0`, which makes the
driver read the chip's own value), a test aid; see
[`kernel/msm8960/README.md`](../kernel/msm8960/README.md). Like the other three files, it is
copied and checked on the phone and does not pass through the computer.

If it is missing or not the known file, the installer says that it was not copied. That has no
effect on a normal boot: the GPU works as before unless `board_q20_gpu.chipid` is changed in
that way.

## Logs

Every run writes a log to `~/.config/bb2droid/logs/`. A log holds only lines of a fixed form
(step names and values from a fixed list); nothing the phone prints is copied into it, so it
holds no PIN, serial number, address or network name.

```sh
installer/bb2droid logs             # show the last log
installer/bb2droid logs --collect   # also copy the boot chooser's logs from the phone into a file
```

`--collect` filters what it copies, but a filter cannot know everything: read the file before
you attach it to an issue.

## First boot

What is known from the phone this was developed on. It comes from builds that preceded the
current file and path names, except where an item says it was seen with an installation made by
the installer:

- After BB10 has booted and you have unlocked the phone, the root boot chain starts the boot
  chooser. This takes about three minutes from power-on, longer if the phone stays locked.
- Starting Android takes a further wait: the boot chooser waits for the stock software to
  service the TrustZone watchdog, which happens every eight minutes, so that Linux has a full
  period to take over. Until then the screen does not change (seen with an installation made
  by the installer: up to about 8 minutes). The app shows the steps and the time left.
- The first Android boot formats the user data when its partition is blank (after a first
  installation, `--wipe-android-data` or `--wipe-data`) and ends in the setup wizard. It took
  about three minutes: apps are optimised. Later boots took about one minute to the launcher.
  Seen once with a partition that had been zeroed by hand: the formatting itself took 8 seconds.
- The screen must be on at the moment of the handoff. The boot chooser wakes it.

### Returning to BB10

Restart Android from its power menu. The phone resets and boots BB10.

Not verified: powering off from Android, and what the phone does afterwards.

If Android hangs: hold the power key for about 15 seconds. The phone resets and boots BB10.

### Keeping the phone on BB10

- From a root shell on the phone:
  `sh /var/addons/bb2droid/data/boot-chooser.sh disable`. This turns the boot chooser off until
  `enable` is given.
- During the chooser's countdown, holding Volume Down keeps BB10.
- With the autostart hook: holding Volume Down for about half a minute from when the lock screen
  or home screen appears keeps the boot chooser from starting at all, this once. *Not yet run on
  a device.*

## Mobile network (`dev` images with telephony)

*Run on one phone.* Only images built with `Q20_WITH_TELEPHONY=true`
([android/README.md](../android/README.md), "Flavours") use the modem, and only with the test
kernel. Mobile data waits until `setprop vendor.q20.ril.data on` is given in a root shell. SMS and
calls also need the boot word `q20_modem_allow=wms,voice`, which `development.json` does not
carry. No VoLTE, no emergency calls, no airplane mode ([status](status.md)).

Before you start Android, set the mobile network APN on BB10 to your carrier's LTE APN:
Settings > Network Connections > Mobile Network > APN. The modem's LTE attach uses it. With an
APN the network does not know, the network refuses LTE and the phone stays on 3G.

## Google apps (optional)

bb2droid images contain no Google apps, and the installer does not add any.

Google apps can only be added at build time, from a package you supply:
[`android/gapps/README.md`](../android/gapps/README.md). Signing in to a Google account on an
uncertified device may require registering the device with Google.

## Removal

```sh
installer/bb2droid uninstall
```

See [removal.md](removal.md). In short: removal deletes what the installer placed on the phone
and can clear the card. The phone ends as it began: rooted BB10. Unrooting means reflashing
stock firmware, which bb2droid does not do.

## When something fails

- **The installer refuses.** It says why, and it has changed nothing, or nothing more. Fix the
  cause and run it again.
- **The installer stops before the app because the phone is locked.** Unlock the phone, keep it
  unlocked, and run the same command again; it continues with the app.
- **The installer fails in a step.** Run it again; it continues. `--show-phone-output` shows what
  the phone said.
- **The phone hangs or shows nothing.** Hold the power key for about 15 seconds.
- **The phone tries to start Android at every boot and fails.** After two attempts without a
  success marker the boot chooser stops starting Android by itself and only asks. Holding Volume
  Down during the countdown keeps BB10. From a root shell, `boot-chooser.sh disable` turns it
  off.
- **BB10 does not stay up after each start, or is unusable (with the autostart hook).** Restart
  the phone (hold the power key for about 15 seconds) before it has been up ten minutes. After the
  third such start in a row the hook stops starting the boot chain, and BB10 comes up as on a
  rooted phone without the hook; or hold Volume Down while BB10 comes up to skip it once. Opening
  BlackBerry World then starts the chain by hand, and if BB10 keeps running ten minutes after that,
  the hook is active again from the next boot. *Not yet run on a device.*
- **The Boot Chooser app reports a failed step.** It shows the cause and what to do. The boot
  chooser's logs are under `/var/addons/bb2droid/state/` (`boot.log`, `steps.log`,
  `handoff.log`); `installer/bb2droid logs --collect` copies them.
- **Android started but something is wrong.** After the phone is back in BB10, the kernel log of
  the last run can be read from preserved memory. There is no single command for that yet.

### Filing an issue

Use the issue forms of the repository. State the model, the OS version, the bb2droid version,
what you did and what happened, and attach the installer's log.

Before attaching any other log, remove serial numbers, the PIN, IMEI and MAC addresses and Wi-Fi
network names. With the current boot configurations the kernel log records the first key presses
and touches after boot, which can include a passcode: do not publish such a log unread.

Security problems are not reported in public issues; see [SECURITY.md](../SECURITY.md).

Building from source is described in [building.md](building.md), not here.
