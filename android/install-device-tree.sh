#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Install the BlackBerry Classic device tree into a LineageOS 19.1 source tree.
#
#   install-device-tree.sh <LineageOS source root> [--manifest-only | --tree-only | --check]
#
# Run inside the build container. android/build/run.sh mounts this repository's android/
# at /bb2droid/android, devices/ at /bb2droid/devices, tools/hwtest-app/ at /bb2droid/tools/hwtest-app,
# tools/camera-test-app/ at /bb2droid/tools/camera-test-app and local/ at /bb2droid/local, all
# read-only. The source root is the Docker volume /lineage.
#
#   run.sh '/bb2droid/android/install-device-tree.sh /lineage --manifest-only'   # before repo sync
#   run.sh '/bb2droid/android/install-device-tree.sh /lineage --tree-only'       # after repo sync, and after every edit of the device tree
#   run.sh '/bb2droid/android/install-device-tree.sh /lineage --check'           # only report whether volume and repository agree
#
# What it does
#   1) manifests/q20.xml -> <root>/.repo/local_manifests/q20.xml            (before repo sync)
#   2) devices/classic/android/device/ -> <root>/device/blackberry/classic/  (after repo sync)
#   3) the board flags and the driver file list from devices/classic/android/graphics/
#      -> <root>/device/blackberry/classic/graphics/
#   4) symbolic link hardware/qcom-caf/msm8960/Android.mk -> ../common/os_pickup.mk
#   5) Adreno 225 user-space driver -> <root>/vendor/blackberry/q20/proprietary/
#      Source: $BB2DROID_GFX_BLOBS_SRC (default <repository>/local/gpu-driver/patched, the output
#      of devices/classic/android/graphics/fetch-blobs.sh and patch-blobs.sh). Only the files
#      named in graphics/proprietary-files-graphics.txt are copied, each checked against the
#      sha256 recorded there.
#      If the source folder is missing the script stops. To build an image that can only
#      render in software, say so explicitly with BB2DROID_WITHOUT_GPU_DRIVER=1; such an image
#      must be booted with androidboot.q20.gfx=sw.
#   6) Wi-Fi and Bluetooth firmware, only with Q20_FIRMWARE_IN_IMAGE=true (dev builds for
#      bring-up; the standard flavour fixes it to false) -> <root>/vendor/blackberry/q20/proprietary-wifi/
#      Source: $BB2DROID_WIFI_BLOBS_SRC (default <repository>/local/firmware/android, the output
#      of tools/wifi-diagnostics/stage-wifi-firmware.sh). These files
#      come from the phone's stock BB10 image; they are supplied by the user and are never
#      repository content. Only the files named in the device tree's
#      wifi/proprietary-files-wifi.txt are copied, each checked against its sha256. Without the
#      switch the folder is removed: an installed phone gets the files from its own BB10 through
#      the installer (installer/phone/firmware.sh), and no copy left from an earlier build can
#      get into an image by accident.
#   7) Google apps, only on request -> <root>/vendor/q20-gapps/
#      Off by default. Set $BB2DROID_GAPPS_ZIP to a MindTheGapps 12.1.0 arm package that you
#      obtained yourself (for example /bb2droid/local/gapps/<file>.zip) to include them. The zip
#      is checked against a pinned sha256, then only the members named in
#      gapps/proprietary-files-gapps.txt are extracted, each checked against its sha256.
#      gapps/Android.mk and gapps/q20-gapps.mk are placed next to them. Google apps are never
#      part of this repository or of images published by the project.
#   8) Hardware test app: Android.bp, AndroidManifest.xml, res/ and src/ of the repository's
#      tools/hwtest-app -> <root>/device/blackberry/classic/hwtest-app/ (after step 2, every time).
#      The build compiles it from these sources as the module Q20HwTest, which device.mk puts
#      into every image. Nothing else of that folder is copied: its out/ holds the output of
#      tools/hwtest-app/build.sh and the signing key that script makes. A prebuilt copy of the
#      app placed by hand in <root>/vendor/blackberry/q20/hwtest/ is removed, because it would
#      define the module Q20HwTest a second time.
#      The camera test app likewise: the same four entries of tools/camera-test-app ->
#      <root>/device/blackberry/classic/camera-test-app/, compiled as the module Q20CamTest
#      (never its out/ or hosttest/).
#
# The patches (patches/apply-patches.sh) are applied separately so that they are easy to undo.
#
# The repository is the master copy of the device tree: the copy in the source tree is
# deleted and written again each time. Do not edit it in the source tree; --check shows
# such edits as differences, and they belong in the repository first.
set -euo pipefail

if [ $# -lt 1 ]; then
    # Usage: the comment block above, without the licence lines.
    awk 'NR > 3 && /^#/ { sub(/^# ?/, ""); print; next } NR > 3 { exit }' "$0" >&2
    exit 2
fi

ROOT=$(cd "$1" && pwd)
MODE=${2:-all}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
TREE_SRC="$REPO/devices/classic/android/device"
GFX_SRC="$REPO/devices/classic/android/graphics"
MANIFESTS="$HERE/manifests"
GAPPS_SRC="$HERE/gapps"
# Files of the graphics folder that the build reads (BoardConfig.mk includes the first)
# or that document what was installed (the second).
GFX_FILES="BoardConfigGraphics.mk proprietary-files-graphics.txt"
GFX_BLOBS_SRC=${BB2DROID_GFX_BLOBS_SRC:-$REPO/local/gpu-driver/patched}
GFX_BLOBS_DEST="$ROOT/vendor/blackberry/q20/proprietary"
WITHOUT_GPU_DRIVER=${BB2DROID_WITHOUT_GPU_DRIVER:-0}
WIFI_BLOBS_SRC=${BB2DROID_WIFI_BLOBS_SRC:-$REPO/local/firmware/android}
WIFI_BLOBS_DEST="$ROOT/vendor/blackberry/q20/proprietary-wifi"
# Empty: no Google apps.
GAPPS_ZIP=${BB2DROID_GAPPS_ZIP:-}
# sha256 of MindTheGapps-12.1.0-arm-20231025_200802.zip. When the package changes, update
# this value together with gapps/proprietary-files-gapps.txt.
GAPPS_ZIP_SHA256=b978e61d5b7dbe3b166b540ed763493d0ccae4becd7e9835c0023ba3b45662b0
GAPPS_DEST="$ROOT/vendor/q20-gapps"
GAPPS_FILES="Android.mk q20-gapps.mk proprietary-files-gapps.txt"
# The hardware test app: the files of tools/hwtest-app that the build needs, and the folder of
# the device tree they go to. android/build/flavour.py (HWTEST_APP_FILES) names the same files,
# so that the device tree state in the build record covers them.
HWTEST_SRC="$REPO/tools/hwtest-app"
HWTEST_FILES="Android.bp AndroidManifest.xml res src"
HWTEST_DIR=hwtest-app
# A prebuilt copy of the app placed here by hand would be a second Q20HwTest (removed, see step 8).
HWTEST_PREBUILT="$ROOT/vendor/blackberry/q20/hwtest"
# The camera test app: the same files of tools/camera-test-app, in camera-test-app/
# (CAMTEST_APP_FOLDER of android/build/flavour.py).
CAMTEST_SRC="$REPO/tools/camera-test-app"
CAMTEST_FILES="$HWTEST_FILES"
CAMTEST_DIR=camera-test-app
FIRMWARE_IN_IMAGE=${Q20_FIRMWARE_IN_IMAGE:-false}

if [ ! -d "$ROOT/.repo" ]; then
    echo "error: no .repo in $ROOT. Run repo init first." >&2
    exit 1
fi
for d in "$TREE_SRC" "$GFX_SRC" "$MANIFESTS" "$HWTEST_SRC" "$CAMTEST_SRC"; do
    [ -d "$d" ] || { echo "error: $d is missing (is the repository mounted completely?)" >&2; exit 1; }
done

DEST="$ROOT/device/blackberry/classic"

# File lists: "<path>|<sha256>" (comments and empty lines removed)
gfx_blob_list() {
    grep -v '^[[:space:]]*#' "$GFX_SRC/proprietary-files-graphics.txt" | grep '|' || true
}

wifi_blob_list() {
    grep -v '^[[:space:]]*#' "$TREE_SRC/wifi/proprietary-files-wifi.txt" | grep '|' || true
}

# Google apps list: "<path inside the zip>|<sha256>" (the set name in the first column is dropped)
gapps_list() {
    grep -v '^[[:space:]]*#' "$GAPPS_SRC/proprietary-files-gapps.txt" | grep '|' | cut -d'|' -f2- || true
}

# The local manifest that matches the base manifest: LineageOS-UL or official LineageOS.
manifest_src() {
    if grep -q 'LineageOS-UL' "$ROOT/.repo/manifests/snippets/losul.xml" 2>/dev/null; then
        echo "$MANIFESTS/q20.xml"
    else
        echo "$MANIFESTS/q20-for-upstream-lineage.xml"
    fi
}

if [ "$MODE" = "--check" ]; then
    rc=0
    if [ ! -d "$DEST" ]; then
        echo "check: $DEST does not exist" >&2; exit 1
    fi
    # Device tree. graphics/, hwtest-app/ and camera-test-app/ are compared separately (they
    # come from other folders of the repository).
    if ! diff -r -q -x graphics -x "$HWTEST_DIR" -x "$CAMTEST_DIR" "$TREE_SRC" "$DEST"; then rc=1; fi
    for f in $GFX_FILES; do
        if ! cmp -s "$GFX_SRC/$f" "$DEST/graphics/$f"; then echo "differs: graphics/$f"; rc=1; fi
    done
    extra=$(cd "$DEST/graphics" 2>/dev/null && ls | grep -v -x -F "$(echo $GFX_FILES | tr ' ' '\n')" || true)
    [ -z "$extra" ] || { echo "only in the volume: graphics/$extra"; rc=1; }
    for f in $HWTEST_FILES; do
        if ! diff -r -q "$HWTEST_SRC/$f" "$DEST/$HWTEST_DIR/$f"; then rc=1; fi
    done
    extra=$(cd "$DEST/$HWTEST_DIR" 2>/dev/null && ls -A | grep -v -x -F "$(echo $HWTEST_FILES | tr ' ' '\n')" || true)
    [ -z "$extra" ] || { echo "only in the volume: $HWTEST_DIR/$extra"; rc=1; }
    for f in $CAMTEST_FILES; do
        if ! diff -r -q "$CAMTEST_SRC/$f" "$DEST/$CAMTEST_DIR/$f"; then rc=1; fi
    done
    extra=$(cd "$DEST/$CAMTEST_DIR" 2>/dev/null && ls -A | grep -v -x -F "$(echo $CAMTEST_FILES | tr ' ' '\n')" || true)
    [ -z "$extra" ] || { echo "only in the volume: $CAMTEST_DIR/$extra"; rc=1; }
    [ ! -e "$HWTEST_PREBUILT" ] || { echo "present: vendor/blackberry/q20/hwtest (a second module Q20HwTest)"; rc=1; }
    cmp -s "$(manifest_src)" "$ROOT/.repo/local_manifests/q20.xml" || { echo "differs: .repo/local_manifests/q20.xml"; rc=1; }
    cmp -s "$MANIFESTS/q20-trim.xml" "$ROOT/.repo/local_manifests/q20-trim.xml" || { echo "differs: .repo/local_manifests/q20-trim.xml"; rc=1; }
    [ "$(readlink "$ROOT/hardware/qcom-caf/msm8960/Android.mk" 2>/dev/null)" = "../common/os_pickup.mk" ] \
        || { echo "missing: link hardware/qcom-caf/msm8960/Android.mk"; rc=1; }
    if [ "$WITHOUT_GPU_DRIVER" = 1 ]; then
        [ ! -e "$GFX_BLOBS_DEST" ] || { echo "present although BB2DROID_WITHOUT_GPU_DRIVER=1: vendor/blackberry/q20/proprietary"; rc=1; }
    else
        while IFS='|' read -r path sum; do
            [ -n "$path" ] || continue
            got=$(sha256sum "$GFX_BLOBS_DEST/$path" 2>/dev/null | cut -d' ' -f1)
            [ "$got" = "$sum" ] || { echo "GPU driver file differs or is missing: vendor/blackberry/q20/proprietary/$path"; rc=1; }
        done < <(gfx_blob_list)
    fi
    if [ "$FIRMWARE_IN_IMAGE" = true ]; then
        while IFS='|' read -r path sum; do
            [ -n "$path" ] || continue
            got=$(sha256sum "$WIFI_BLOBS_DEST/$path" 2>/dev/null | cut -d' ' -f1)
            [ "$got" = "$sum" ] || { echo "Wi-Fi firmware file differs or is missing: vendor/blackberry/q20/proprietary-wifi/$path"; rc=1; }
        done < <(wifi_blob_list)
    else
        [ ! -e "$WIFI_BLOBS_DEST" ] || { echo "present although Q20_FIRMWARE_IN_IMAGE is not true: vendor/blackberry/q20/proprietary-wifi"; rc=1; }
    fi
    if [ -n "$GAPPS_ZIP" ]; then
        for f in $GAPPS_FILES; do
            cmp -s "$GAPPS_SRC/$f" "$GAPPS_DEST/$f" || { echo "differs or is missing: vendor/q20-gapps/$f"; rc=1; }
        done
        while IFS='|' read -r path sum; do
            [ -n "$path" ] || continue
            got=$(sha256sum "$GAPPS_DEST/proprietary/$path" 2>/dev/null | cut -d' ' -f1)
            [ "$got" = "$sum" ] || { echo "Google apps file differs or is missing: vendor/q20-gapps/proprietary/$path"; rc=1; }
        done < <(gapps_list)
    else
        [ ! -e "$GAPPS_DEST" ] || { echo "present although BB2DROID_GAPPS_ZIP is not set: vendor/q20-gapps"; rc=1; }
    fi
    [ $rc = 0 ] && echo "check: device tree, graphics pieces, hardware test app, manifests and user-supplied files in the volume match the repository"
    exit $rc
fi

if [ "$MODE" != "--tree-only" ]; then
    mkdir -p "$ROOT/.repo/local_manifests"
    src=$(manifest_src)
    cp "$src" "$ROOT/.repo/local_manifests/q20.xml"
    case $src in
        */q20.xml) echo "manifest: q20.xml (base manifest: LineageOS-UL)" ;;
        *) echo "manifest: q20-for-upstream-lineage.xml (base manifest: official LineageOS; this combination is untested)" ;;
    esac
fi
[ "$MODE" = "--manifest-only" ] && exit 0

# Decide about the user-supplied inputs before anything in the source tree is changed.
if [ ! -d "$GFX_BLOBS_SRC" ] && [ "$WITHOUT_GPU_DRIVER" != 1 ]; then
    cat >&2 <<EOF
error: the Adreno 225 driver folder $GFX_BLOBS_SRC does not exist.
       Either fetch and prepare it (on the host, from the repository root):
           devices/classic/android/graphics/fetch-blobs.sh
           devices/classic/android/graphics/patch-blobs.sh
       or point BB2DROID_GFX_BLOBS_SRC at a prepared copy,
       or build without it on purpose: BB2DROID_WITHOUT_GPU_DRIVER=1.
       Without the driver the image can only render in software and must be booted with
       androidboot.q20.gfx=sw (the default boot configuration selects adreno).
EOF
    exit 1
fi
if [ -n "$GAPPS_ZIP" ] && [ ! -f "$GAPPS_ZIP" ]; then
    echo "error: BB2DROID_GAPPS_ZIP is set but $GAPPS_ZIP does not exist." >&2
    exit 1
fi

rm -rf "$DEST"
mkdir -p "$DEST"
cp -R "$TREE_SRC/." "$DEST/"
echo "device tree: $DEST"

# Graphics pieces. The fetch and patch tools and the documentation are not needed by the
# build, so only the makefile and the file list are copied.
mkdir -p "$DEST/graphics"
for f in $GFX_FILES; do
    cp "$GFX_SRC/$f" "$DEST/graphics/$f"
done

# Hardware test app, compiled from these sources by the build (module Q20HwTest in device.mk).
# Only the files the build needs: never out/, which holds the APK of tools/hwtest-app/build.sh
# and the key that script signs with.
mkdir -p "$DEST/$HWTEST_DIR"
for f in $HWTEST_FILES; do
    cp -R "$HWTEST_SRC/$f" "$DEST/$HWTEST_DIR/"
done
echo "hardware test app: $DEST/$HWTEST_DIR (module Q20HwTest, built from source)"

# Camera test app, the same way (module Q20CamTest in device.mk). Never out/ or hosttest/.
mkdir -p "$DEST/$CAMTEST_DIR"
for f in $CAMTEST_FILES; do
    cp -R "$CAMTEST_SRC/$f" "$DEST/$CAMTEST_DIR/"
done
echo "camera test app: $DEST/$CAMTEST_DIR (module Q20CamTest, built from source)"

# Guard makefile for the msm8960 CAF HALs. The official and the LineageOS-UL manifests
# create this link only for msm8974 and later.
CAF="$ROOT/hardware/qcom-caf"
if [ -d "$CAF/msm8960" ] && [ -f "$CAF/common/os_pickup.mk" ]; then
    ln -sfn ../common/os_pickup.mk "$CAF/msm8960/Android.mk"
    echo "link: hardware/qcom-caf/msm8960/Android.mk -> ../common/os_pickup.mk"
else
    echo "warning: hardware/qcom-caf/msm8960 or common/os_pickup.mk is missing. Run again after repo sync." >&2
fi

# GPU driver. Same place as Q20_GFX_BLOBS in the device tree (default
# vendor/blackberry/q20/proprietary).
if [ -d "$GFX_BLOBS_SRC" ]; then
    n=0
    while IFS='|' read -r path sum; do
        [ -n "$path" ] || continue
        got=$(sha256sum "$GFX_BLOBS_SRC/$path" 2>/dev/null | cut -d' ' -f1)
        if [ "$got" != "$sum" ]; then
            echo "error: GPU driver file missing or sha256 mismatch: $GFX_BLOBS_SRC/$path" >&2
            exit 1
        fi
        mkdir -p "$(dirname "$GFX_BLOBS_DEST/$path")"
        cp "$GFX_BLOBS_SRC/$path" "$GFX_BLOBS_DEST/$path"
        n=$((n + 1))
    done < <(gfx_blob_list)
    echo "GPU driver: $n files -> $GFX_BLOBS_DEST (sha256 verified)"
else
    # BB2DROID_WITHOUT_GPU_DRIVER=1 (checked above). Remove an earlier copy so that the image
    # really is built without the driver.
    rm -rf "$GFX_BLOBS_DEST"
    echo "GPU driver: left out on request (BB2DROID_WITHOUT_GPU_DRIVER=1). The image renders in software only; boot it with androidboot.q20.gfx=sw."
fi

# Wi-Fi and Bluetooth firmware, only with Q20_FIRMWARE_IN_IMAGE=true. Same place as Q20_WIFI_BLOBS
# in the device tree (default vendor/blackberry/q20/proprietary-wifi).
if [ "$FIRMWARE_IN_IMAGE" != true ]; then
    rm -rf "$WIFI_BLOBS_DEST"
    echo "Wi-Fi and Bluetooth firmware: not in the image (Q20_FIRMWARE_IN_IMAGE is not true); the installer copies them from the phone to the card."
elif [ -d "$WIFI_BLOBS_SRC" ]; then
    n=0
    rm -rf "$WIFI_BLOBS_DEST"
    while IFS='|' read -r path sum; do
        [ -n "$path" ] || continue
        got=$(sha256sum "$WIFI_BLOBS_SRC/$path" 2>/dev/null | cut -d' ' -f1)
        if [ "$got" != "$sum" ]; then
            echo "error: Wi-Fi firmware file missing or sha256 mismatch: $WIFI_BLOBS_SRC/$path" >&2
            exit 1
        fi
        mkdir -p "$(dirname "$WIFI_BLOBS_DEST/$path")"
        cp "$WIFI_BLOBS_SRC/$path" "$WIFI_BLOBS_DEST/$path"
        n=$((n + 1))
    done < <(wifi_blob_list)
    echo "Wi-Fi firmware: $n files -> $WIFI_BLOBS_DEST (sha256 verified)"
else
    echo "warning: Q20_FIRMWARE_IN_IMAGE=true but no Wi-Fi firmware folder $WIFI_BLOBS_SRC. The vendor image will lack the files; a phone gets them from the card's firmware area only." >&2
fi

# Google apps, only when BB2DROID_GAPPS_ZIP names a package. The device tree inherits
# vendor/q20-gapps/q20-gapps.mk when that file exists and Q20_WITH_GMS is true.
# The zip is untrusted input: its sha256 is checked first, then only the names in the list
# are extracted and each is checked against its own sha256; no other name or path from the
# zip is used. Python runs with -I so that it does not load modules from the current folder.
if [ -n "$GAPPS_ZIP" ]; then
    got=$(sha256sum "$GAPPS_ZIP" | cut -d' ' -f1)
    if [ "$got" != "$GAPPS_ZIP_SHA256" ]; then
        echo "error: Google apps zip sha256 mismatch: $GAPPS_ZIP ($got)" >&2
        exit 1
    fi
    rm -rf "$GAPPS_DEST"
    mkdir -p "$GAPPS_DEST/proprietary"
    gapps_list > "$GAPPS_DEST/.list"
    python3 -I - "$GAPPS_ZIP" "$GAPPS_DEST/proprietary" "$GAPPS_DEST/.list" <<'PYEOF'
import hashlib, os, sys, zipfile
zpath, dest, listf = sys.argv[1:4]
want = [l.strip().split('|') for l in open(listf) if '|' in l]
with zipfile.ZipFile(zpath) as z:
    for name, sha in want:
        if name.startswith('/') or '..' in name.split('/'):
            sys.exit('error: suspicious path in the list: ' + name)
        data = z.read(name)
        if hashlib.sha256(data).hexdigest() != sha:
            sys.exit('error: sha256 mismatch: ' + name)
        out = os.path.join(dest, name)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, 'wb') as f:
            f.write(data)
print('Google apps: %d files (sha256 verified)' % len(want))
PYEOF
    rm -f "$GAPPS_DEST/.list"
    for f in $GAPPS_FILES; do
        cp "$GAPPS_SRC/$f" "$GAPPS_DEST/$f"
    done
    echo "Google apps: -> $GAPPS_DEST"
else
    rm -rf "$GAPPS_DEST"
    echo "Google apps: not requested (BB2DROID_GAPPS_ZIP is not set). The system image is built without them."
fi

# The hardware test app comes from the device tree (above). A prebuilt copy placed by hand would
# be a second module Q20HwTest and stop the build.
if [ -e "$HWTEST_PREBUILT" ]; then
    rm -rf "$HWTEST_PREBUILT"
    echo "hardware test app: removed the prebuilt copy $HWTEST_PREBUILT (a second module Q20HwTest)"
fi
