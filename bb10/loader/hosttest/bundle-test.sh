#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of make-boot-bundle.sh: which kernel and boot configuration it takes, and that it
# refuses a command line whose switches the kernel has no code for. The kernels are made-up
# folders (a zImage that only looks like one to patch-crumb-addr.py and make-atags.py, a
# build-info.txt and a kernel.config); the boot configurations are the real
# devices/classic/boot/default.json (with a stand-in of the release kernel) and development.json
# (with a stand-in of the test kernel, whose words the release kernel refuses). Needs bb10/payload/out/payload.bin
# (bb10/payload/build.sh) and python3; no phone, no Docker.
#
#   bb10/loader/hosttest/bundle-test.sh       (run.sh calls it)
#
# Intermediates go to BB2DROID_LOADER_WORK (default bb10/loader/out/work)/bundle-test.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
root=$(cd "$src/../.." && pwd)
work=${BB2DROID_LOADER_WORK:-$src/out/work}/bundle-test
boot=$root/devices/classic/boot
[[ -f $root/bb10/payload/out/payload.bin ]] || { echo "missing bb10/payload/out/payload.bin: run bb10/payload/build.sh first" >&2; exit 1; }
rm -rf "$work"
mkdir -p "$work"

# The options of q20_android_defconfig that the boot configurations ask for (the Classic's drivers).
release_options="Q20_USB Q20_STAY_AWAKE Q20_TFT_WDT Q20_WIFI Q20_TZ_WDT Q20_SD Q20_FB Q20_INPUT Q20_SMP Q20_GPU
MSM_KGSL KGSL_PER_PROCESS_PAGE_TABLE Q20_CLK_MEASURE Q20_USB_WATCH Q20_BATT Q20_VIB Q20_SENSORS Q20_BT"
# q20_android_test_defconfig: the release options and the test aids that the words of development.json switch on
# (q20_touch=debug, androidboot.q20.data=ram, q20_audio=, q20_audio_amp=, q20_audio_voice=, q20_idle=, q20_torch=,
# q20_cam=v4l2, q20_cpufreq=, q20_screenoff=, q20_charge=, q20_standby=, q20_modem=). It builds in the test initramfs.
test_options="$release_options Q20_INPUT_LOG Q20_TMPFS_USER_XATTR Q20_AUDIO_PROBE Q20_AUDIO_PLAY SND_SOC_VOICE Q20_IDLE
Q20_TORCH Q20_CAMERA_PROBE Q20_CAMERA_CAPTURE Q20_CPUFREQ_MUX Q20_SCREENOFF Q20_CHARGE Q20_STANDBY Q20_MODEM"
test_initramfs=/src/q20-initramfs-test/initramfs.list
# What q20_android_defconfig had before it got the drivers: the watchdogs, USB and Wi-Fi only.
minimal_options="Q20_USB Q20_STAY_AWAKE Q20_TFT_WDT Q20_WIFI Q20_TZ_WDT"

# kernel <folder> <options...>: a made-up build output of the kernel.
kernel() {
    local dir=$1
    shift
    mkdir -p "$dir"
    python3 -I - "$dir" "$@" <<'PY'
import hashlib, os, struct, sys
out, options = sys.argv[1], sys.argv[2:]
size, block, low, high = 0x1000, 0x220, 0xBFEFB000, 0xBFFF7000
image = bytearray(hashlib.sha256(b'zImage').digest() * (size // 32))
struct.pack_into('<5I', image, 0x24, 0x016F2818, 0, size, 0x42303251, block)
for at in range(0x1A0, 0x220, 4):
    struct.pack_into('<I', image, at, 0xE1A00000)
for index, value in enumerate((low & 0xFFFF, low >> 16, high & 0xFFFF, high >> 16)):
    struct.pack_into('<I', image, 0x1E4 + 4 * index,
                     (0xE3403000 if index % 2 else 0xE3003000) | ((value & 0xF000) << 4) | (value & 0xFFF))
struct.pack_into('<4I', image, block, 0x50303251, 0xBFEFC000, 0xBFEFC000 ^ 0xFFFFFFFF, 0xBFEFC000)
open(os.path.join(out, 'zImage'), 'wb').write(image)
open(os.path.join(out, 'build-info.txt'), 'w').write(
    'phys_offset=0x90000000\nzImage_size=%d\nzImage_sha256=%s\nsym__end=0xc0100000\nzsym__end=0x00001400\n'
    % (len(image), hashlib.sha256(image).hexdigest()))
open(os.path.join(out, 'kernel.config'), 'w').write(''.join(
    ['CONFIG_PHYS_OFFSET=0x90000000\n', 'CONFIG_Q20_RAM_CONSOLE_PHYS=0xBFF3B000\n', 'CONFIG_Q20_RAM_CONSOLE_SIZE=0x40000\n',
     'CONFIG_Q20_BREADCRUMB=y\n', 'CONFIG_Q20_BREADCRUMB_PHYS=0xBFEFC000\n', 'CONFIG_INITRAMFS_SOURCE=""\n']
    + ['CONFIG_%s=y\n' % o for o in options]))
PY
}

pass=0
fail=0
out=$work/case.txt
# t <name> <expected exit status: 0, 1 (any failure) or - (either)> <must contain (ERE) or -> <must not contain (ERE) or ->
#   [VAR=value ...]       (a ramdisk is given unless BB2DROID_BUNDLE_RAMDISK= is among them)
t() {
    local name=$1 want=$2 must=$3 must_not=$4 rc problem=""
    shift 4
    env BB2DROID_BUNDLE_WORK="$work/bundle" BB2DROID_BUNDLE_PARK=0xbff7b000 BB2DROID_BUNDLE_RAMDISK="$work/ramdisk.img" "$@" \
        sh "$src/make-boot-bundle.sh" 0xbfefb000 0x12080001 > "$out" 2>&1
    rc=$?
    if [[ $want == 0 && $rc != 0 ]] || [[ $want != 0 && $want != - && $rc == 0 ]]; then problem="exit status $rc"; fi
    if [[ $must != - ]] && ! grep -Eq -- "$must" "$out"; then problem="$problem, no /$must/"; fi
    if [[ $must_not != - ]] && grep -Eq -- "$must_not" "$out"; then problem="$problem, has /$must_not/"; fi
    if [[ -z $problem ]]; then
        pass=$((pass + 1))
        echo "ok   $name"
    else
        fail=$((fail + 1))
        echo "FAIL $name:$problem"
        sed 's/^/     | /' "$out"
    fi
}

# shellcheck disable=SC2086 # the option lists are split on purpose
kernel "$work/release" $release_options
# shellcheck disable=SC2086
kernel "$work/test" $test_options
sed -i.orig "s|^CONFIG_INITRAMFS_SOURCE=\"\"\$|CONFIG_INITRAMFS_SOURCE=\"$test_initramfs\"|" "$work/test/kernel.config"
grep -qx "CONFIG_INITRAMFS_SOURCE=\"$test_initramfs\"" "$work/test/kernel.config" ||
    { echo "bundle-test: the stand-in test kernel has no test initramfs" >&2; exit 1; }
# shellcheck disable=SC2086
kernel "$work/minimal" $minimal_options
# shellcheck disable=SC2086
kernel "$work/no-sd" $release_options
sed -i.orig '/^CONFIG_Q20_SD=y$/d' "$work/no-sd/kernel.config"
# Only its size and gzip header matter here; the bundle carries it as the third segment.
python3 -I -c 'import gzip, sys; open(sys.argv[1], "wb").write(gzip.compress(b"070701" + bytes(4090), mtime=0))' "$work/ramdisk.img"

t "default configuration, kernel with the Classic's drivers" 0 '^BUNDLE OK ' 'BUNDLE FAIL' \
    BB2DROID_BUNDLE_KERNEL="$work/release"
grep -q 'q20_park=0xbff7b000' "$work/bundle/atags.txt" && grep -q 'q20_sd=rw' "$work/bundle/atags.txt" &&
    ! grep -q 'androidboot.q20.usb=acm' "$work/bundle/atags.txt" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL the command line of default.json and q20_park= are not in the ATAG list"; }
t "the BUNDLE cmdline line shows the whole q20_park= word" 0 '^BUNDLE cmdline q20_park=0xbff7b000$' - \
    BB2DROID_BUNDLE_KERNEL="$work/release"
t "development.json named explicitly, test kernel" 0 '^BUNDLE OK ' 'BUNDLE FAIL' \
    BB2DROID_BUNDLE_KERNEL="$work/test" BB2DROID_BUNDLE_CONFIG="$boot/development.json"
grep -q 'androidboot.q20.usb=acm' "$work/bundle/atags.txt" && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL development.json: androidboot.q20.usb=acm is not in the ATAG list"; }
rm -f "$work/bundle/boot.bundle"
# development.json carries words of the test configuration: the release kernel has no code for them.
t "development.json with the release kernel is refused (test words)" 1 \
    'q20_charge=on: the kernel has no CONFIG_Q20_CHARGE' '^BUNDLE OK' \
    BB2DROID_BUNDLE_KERNEL="$work/release" BB2DROID_BUNDLE_CONFIG="$boot/development.json"
grep -Eq 'q20_standby=[a-z,]+: the kernel has no CONFIG_Q20_STANDBY' "$out" && [[ ! -e $work/bundle/boot.bundle ]] &&
    pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL the release kernel's refusal of development.json does not name q20_standby, or a bundle was written"; }
t "default.json with the test kernel" 0 '^BUNDLE OK ' 'BUNDLE FAIL' BB2DROID_BUNDLE_KERNEL="$work/test"
rm -f "$work/bundle/boot.bundle"
t "kernel without the drivers (watchdogs, USB, Wi-Fi only) is refused" 1 \
    'q20_sd=rw: the kernel has no CONFIG_Q20_SD' '^BUNDLE OK' BB2DROID_BUNDLE_KERNEL="$work/minimal"
grep -Eq 'q20_fb=takeover: the kernel has no CONFIG_Q20_FB' "$out" && grep -Eq 'q20_smp=boot: the kernel has no CONFIG_Q20_SMP' "$out" &&
    [[ ! -e $work/bundle/boot.bundle ]] && pass=$((pass + 1)) ||
    { fail=$((fail + 1)); echo "FAIL the refusal does not name every missing option, or a bundle was written"; }
t "one option missing is named" 1 '^error: q20_sd=rw: the kernel has no CONFIG_Q20_SD' 'CONFIG_Q20_FB' \
    BB2DROID_BUNDLE_KERNEL="$work/no-sd"
t "a kernel without a built-in initramfs needs the ramdisk" 1 '^error: the kernel has no built-in initramfs' '^BUNDLE OK' \
    BB2DROID_BUNDLE_KERNEL="$work/release" BB2DROID_BUNDLE_RAMDISK=
t "the ramdisk is carried as the third segment" 0 '^BUNDLE initrd .*ramdisk\.img -> 0x93000000' - \
    BB2DROID_BUNDLE_KERNEL="$work/release"
t "the default kernel folder is out/q20_android_defconfig" - 'kernel/msm8960/out/q20_android_defconfig/zImage' - \
    BB2DROID_BUNDLE_KERNEL=
t "the default boot configuration is default.json" 1 'make-atags.py refused the boot parameters for .* with .*/devices/classic/boot/default\.json' - \
    BB2DROID_BUNDLE_KERNEL="$work/minimal"

echo "bundle-test: $pass passed, $fail failed"
[[ $fail -eq 0 ]]
