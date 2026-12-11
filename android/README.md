<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Android build

Everything needed to build LineageOS 19.1 (Android 12L, 32-bit ARM) for the BlackBerry
Classic: a Docker build environment, the local manifests, the patches applied on top of
the LineageOS sources, the script that installs the device tree, and the tool that turns
the built ramdisk into the one the phone boots.

The device tree itself is in `devices/classic/android/device`, the kernel in
`kernel/msm8960`, and the boot parameters in `devices/classic/boot`.

| Folder | Contents |
|---|---|
| `build/` | `Dockerfile` (Ubuntu 20.04 build image), `run.sh` (enter the container), `sync.sh` (source sync), `build.sh` (lunch and `m`, with logs and a build record), `flavour.py` (reads the flavour definition, checks switches and signing keys, writes the build record), `export.sh` (copies the images and the build record out of the volume) |
| `manifests/` | `q20.xml` (local manifest for the LineageOS-UL base), `q20-for-upstream-lineage.xml` (the same for the official LineageOS manifest; never built), `q20-trim.xml` (drops projects this build does not need) |
| `patches/` | `series.txt` (what is applied, in order), the patch files, `apply-patches.sh` |
| `install-device-tree.sh` | Copies the manifest, the device tree, the sources of the hardware test app (`tools/hwtest-app`) and the user-supplied binaries into the source tree |
| `ramdisk/` | `mk-q20-ramdisk.py`: ramdisk for booting; plain by default, a debug ramdisk with `--debug` |
| `gapps/` | Optional Google apps from a package you supply yourself; off by default. See `gapps/README.md` |
| `hosttest/` | Host test of the flavour definition, `flavour.py` and `mk-q20-ramdisk.py` |

## Flavours

Every image is built as one of two flavours. The definition is
[`devices/classic/android/flavours.json`](../devices/classic/android/flavours.json); `build/build.sh` and
[`tools/release/assemble.py`](../tools/release/README.md) both read it.

| | `standard` | `dev` |
|---|---|---|
| For | people who use the phone | developing on your own phone |
| Signing | your own keys, required; the AOSP test keys are refused | any; the public AOSP test keys by default |
| Ramdisk in the boot bundle | plain (the build's, repacked) | debug (`mk-q20-ramdisk.py --debug`: adb without authorisation, debuggable system) |
| Boot configuration | `devices/classic/boot/default.json` | `devices/classic/boot/development.json` |
| USB root shell (`androidboot.q20.usb=acm`) | never starts, whatever the command line says | starts when the command line asks |
| Logcat copied into the kernel log, GL test at boot | never | when the command line asks |
| debugfs | not mounted | mounted |
| Lock screen | stock (shown) | off by default (`overlay-dev/`) |
| Setup wizard, screen timeout | stock (wizard shown, timeout left alone) | wizard skipped, screen kept on while powered; `androidboot.q20.suw` and `.stayon` change both |
| Hardware test app (`/vendor/app/Q20HwTest`, built from `tools/hwtest-app`) | included | included |
| Primary audio HAL (`Q20_AUDIO_HAL`) | stub `audio.primary.default`, no sound, fixed (the release kernel has no sound card) | CAF `audio.primary.msm8960` by default, for the test kernel's sound card: speaker and handset microphone (mono), 48 kHz (`devices/classic/android/device/audio/`); the release assembly wants `q20_audio=play` and `q20_audio_amp=` on the command line |
| Camera HAL (`Q20_CAMERA_HAL`) | none, fixed (the release kernel has neither the torch nor the capture driver) | `camera.q20` by default (`devices/classic/android/device/camera/`): rear and front cameras through the test kernel's capture nodes (`q20_cam=v4l2`), preview, YUV and JPEG made on the CPU, and the torch (`q20_torch=on`) as the rear camera's flash and the flashlight tile's torch; without capture nodes, the torch only |
| Telephony (`Q20_WITH_TELEPHONY`) | off, fixed (no decision yet; the release kernel has no QMUX devices) | off by default; `true` (from the environment) builds rild with the QMI RIL `libq20-ril` (`devices/classic/android/device/modem/ril/`) for the test kernel's `/dev/smdcntl0` and `rmnet0` (boot word `q20_modem=data`): SIM, registration, signal and mobile data (held until `setprop vendor.q20.ril.data on`, see `ril.prop`); SMS and calls with the boot word `q20_modem_allow=wms,voice` (`ril-dev.prop`), a call's audio with `q20_audio_voice=on`. See the APN note below |
| BB10's Wi-Fi and Bluetooth files, and the GPU microcode `a225p5_pm4.fw` of the driver files, in the vendor image (`Q20_FIRMWARE_IN_IMAGE=true`) | refused: the installer copies them from the phone to the card | allowed, for bring-up without the installer |
| Release assembly | needs the build record, a release kernel configuration and a command line without the debug switches | no extra rules |

The image carries its flavour as `ro.vendor.q20.flavour` in `/vendor/build.prop`; the init scripts take
their defaults from it, so a standard image keeps those guarantees even when booted with a development
command line. What `standard` still does not have (SELinux enforcing, a `user` build, encrypted user
data, verified boot, hardware-backed keys) is listed in [`docs/security.md`](../docs/security.md).

With telephony, on BB10, set the mobile network APN to your carrier's LTE APN (Settings > Network
Connections > Mobile Network > APN) before starting Android. The modem's LTE attach uses it; with
an APN the network does not know, the network refuses LTE and the phone stays on 3G.

## What you need

- Docker with about 200 GB for its volumes (about 90 GB of sources, the rest build output
  and ccache) and 16 GB or more of memory for the Docker VM. On Apple silicon the image
  runs as `linux/amd64` under emulation, which is slow.
- Inputs that are not in this repository, placed in the git-ignored `local/` folder at the
  repository root (`run.sh` mounts it read-only at `/bb2droid/local`):

  | Path | What | Needed |
  |---|---|---|
  | `local/gpu-driver/patched/` | Adreno 225 user-space driver, made by `devices/classic/android/graphics/fetch-blobs.sh` and `patch-blobs.sh`. Proprietary; read `devices/classic/android/graphics/README.md` first | Yes, unless you set `BB2DROID_WITHOUT_GPU_DRIVER=1` (software rendering only) |
  | `local/firmware/android/` | Wi-Fi and Bluetooth firmware taken from your own phone's stock BB10 image, staged by `tools/wifi-diagnostics/stage-wifi-firmware.sh`; the file list is in the device tree's `wifi/proprietary-files-wifi.txt` | No; `dev` only, with `Q20_FIRMWARE_IN_IMAGE=true`, to put the files into the vendor image as well. An installed phone gets them from its own BB10: the installer copies them into the card's firmware area, and Android checks them at boot (`q20-boot.sh firmware-import`) |
  | `local/gapps/<file>.zip` | A MindTheGapps package you downloaded yourself | No. Used only when `BB2DROID_GAPPS_ZIP` names it |

  Every file copied from `local/` is checked against a sha256 recorded in this repository.

## Build

All commands are run from the repository root on the host. The Docker image is
`bb2droid-android-build`; the volumes are `bb2droid-android-src`,
`bb2droid-android-out` and `bb2droid-android-ccache` (`BB2DROID_ANDROID_IMAGE` and
`BB2DROID_ANDROID_{SRC,OUT,CCACHE}_VOLUME` name others).

```sh
docker build --platform linux/amd64 -t bb2droid-android-build android/build

# 1. Sources
android/build/run.sh '/bb2droid/android/build/sync.sh init'
android/build/run.sh '/bb2droid/android/install-device-tree.sh /lineage --manifest-only'
BB2DROID_ANDROID_DETACH=1 android/build/run.sh 'BB2DROID_SYNC_CONFIRM=1 /bb2droid/android/build/sync.sh sync'

# 2. Patches, device tree, user-supplied binaries
android/build/run.sh '/bb2droid/android/patches/apply-patches.sh /lineage'
android/build/run.sh '/bb2droid/android/install-device-tree.sh /lineage --tree-only'

# 3. Build (dev flavour, AOSP test keys)
BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=dev BB2DROID_BUILD_CONFIRM=1 /bb2droid/android/build/build.sh systemimage vendorimage ramdisk'

# 3. Build (standard flavour, your own keys; see "Signing keys")
BB2DROID_SIGNING_KEYS=/Volumes/bb2droid-keys/keys BB2DROID_ANDROID_DETACH=1 android/build/run.sh \
    'BB2DROID_FLAVOUR=standard BB2DROID_BUILD_CONFIRM=1 /bb2droid/android/build/build.sh systemimage vendorimage ramdisk'

# 4. Copy the images and the build record out of the volume
android/build/export.sh <new folder>
```

Variables for the scripts inside the container go inside the quoted command, as above;
for example `'BB2DROID_WITHOUT_GPU_DRIVER=1 /bb2droid/android/install-device-tree.sh /lineage --tree-only'`.
Each script documents its variables in the comment at its top and prints that comment when
called without arguments.

`BB2DROID_FLAVOUR` is required. `build.sh` checks the flavour's fixed switches and the signing keys
before it starts, so a refusal comes before hours of building.

The images end up in the `bb2droid-android-out` volume under `target/product/classic/`, next to
`bb2droid-build.json`, the build record: flavour, switches, the signing certificates, the SHA-256 and
file list of each image built, the certificate of every app and the state of the device tree.
`export.sh` copies the images the record names and the record itself to a new folder and checks them
against each other; [`tools/release/assemble.py`](../tools/release/README.md) takes them from there and
makes the boot ramdisk itself. By hand, the ramdisk for booting is made from the built one:

```sh
python3 -I android/ramdisk/mk-q20-ramdisk.py <folder>/ramdisk.img -o <folder>/boot-ramdisk.img
```

By default this is the **plain ramdisk**: the build's ramdisk repacked, nothing added. `--debug` makes
a **debug ramdisk** for the dev flavour: adb without authorisation, a debuggable system, and several
core services made non-fatal. The comment at the top of `mk-q20-ramdisk.py` lists exactly what it
weakens. `--list` prints what a ramdisk holds.

## Signing keys

Images are signed while they are built. Without keys the build uses the public AOSP test keys
of `<source tree>/build/make/target/product/security`, with which anyone can sign an app the phone
treats as a system app; only the `dev` flavour accepts that. A `standard` image is signed with a key folder of your own:
`releasekey`, `platform`, `shared`, `media`, `networkstack` and `testkey`, each as `<name>.x509.pem` and
`<name>.pk8`, as the AOSP tool `development/tools/make_key` writes them. Every certificate must differ
from the others and from the AOSP test certificates; `build.sh` refuses otherwise.

The build system only takes a key folder inside the source tree. `run.sh` therefore mounts the folder
that `BB2DROID_SIGNING_KEYS` names on the computer read-only at `vendor/bb2droid-keys` of the source
volume (an empty mount point stays behind) and passes that place to `build.sh`, which hands it to the
device tree (`PRODUCT_DEFAULT_DEV_CERTIFICATE`). Only the certificates of the folder are read by the
checks; the private keys are read by the build's signing steps only. `ro.build.tags` of such an image
reads `dev-keys`.

Make the keys once, for a private build as for a release, and keep them off the repository and every
Docker volume. One way on macOS, with the keys in an encrypted disk image:

```sh
mkdir -p ~/.bb2droid-private && chmod 700 ~/.bb2droid-private
hdiutil create -size 64m -fs APFS -encryption AES-256 -volname bb2droid-keys \
    ~/.bb2droid-private/bb2droid-keys.dmg            # asks for a passphrase
hdiutil attach ~/.bb2droid-private/bb2droid-keys.dmg
mkdir /Volumes/bb2droid-keys/keys
docker run --rm -it --platform linux/amd64 -v /Volumes/bb2droid-keys/keys:/keys \
    -v bb2droid-android-src:/lineage:ro bb2droid-android-build bash -c '
  for k in releasekey platform shared media networkstack testkey; do
    /lineage/development/tools/make_key /keys/$k "/CN=bb2droid/O=bb2droid"
  done'                                             # press Enter at each password prompt
python3 android/build/flavour.py check-keys standard keys --root /Volumes/bb2droid-keys
hdiutil detach /Volumes/bb2droid-keys
```

The last command but one checks the folder as the build will and prints the platform certificate's
SHA-256, which `release.json` carries. For a build, attach the image read-only
(`hdiutil attach -readonly …`) and detach it after the build container has ended. Keep two copies of
the disk image on separate offline media.

**Losing or replacing the keys means every phone that runs images signed with them must erase its
Android user data to install an image signed with other keys.** The same holds for the first change
from the AOSP test keys to your own. Say so in the release notes.

The repository is the master copy of the device tree. After editing it, run
`install-device-tree.sh /lineage --tree-only` again; `--check` reports differences between
the repository and the source volume without changing anything.

## Patches

`patches/series.txt` lists every change with a grade (`required`, `recommended`, `held`),
the project it applies to and where it comes from. Patches whose file name carries a
commit id are unmodified copies of commits from the named project and keep their authors'
headers. `apply-patches.sh` tags each project `q20-base` before the first change, so
`git reset --hard q20-base` in that project undoes them. `apply-patches.sh --dry-run`
only checks that they apply.

Each patch is under the licence of the project it applies to.

One binary is changed during the build instead of by a patch: the prebuilt system WebView of
`external/chromium-webview`. The device tree's module `Q20WebView`
(`devices/classic/android/device/webview/`) runs `patch-webview.py` on it, which changes a few
instructions of `libwebviewchromium.so` so that the WebView can use the Adreno 225 (OpenGL ES 2.0)
while WebGL, WebGL 2 and WebGPU stay off for web pages, and replaces the stock module `webview`. The script accepts only the WebView it was written for
(158.0.8127.92, by SHA-256). A sync that brings another WebView stops the build there until the
change has been found again in the new library; the head of the script says how.

## Reproducibility

`manifests/q20.xml` pins every project it adds or replaces to a commit. The base manifest
(LineageOS-UL `android`, branch `lineage-19.1`) and the `repo` tool are not pinned, so two
syncs at different times can give different sources.

## Tests

```sh
android/hosttest/run.sh
```

checks the flavour definition, `build/flavour.py` (switches, key folders made of stand-in certificate
files, the build record, the device tree state), `mk-q20-ramdisk.py` (plain and debug output, refusals,
same bytes for the same input), that the init scripts, `device.mk`, the overlays and `run.sh` do what
the definition says, and that the hardware test app is in every image as an ordinary app (manifest,
module definition, no logging or file calls in its source). No container, source tree, network or key is
needed.

The rest needs the sources: `apply-patches.sh --dry-run` against a synced tree, and
`install-device-tree.sh /lineage --check`.
