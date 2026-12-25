#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Runs one job of the continuous integration, the same way on your machine and in
# .github/workflows/ci.yml (which does nothing but call this script).
#
#   tools/ci/run.sh <job>
#
#   meta            checks of the tree itself: sign-off of the commits, identifier shapes,
#                   licence headers, wording, tracked files, Markdown links and paths, YAML
#                   under .github/, shell and Python lint
#   host-tests      the host tests that need only Python, a C compiler, ksh and dash (on a
#                   machine other than Linux the sensors and camera HAL tests run themselves in
#                   Docker)
#   bb10-host       the payload build and its emulator test, the host tests that need the
#                   payload (the boot bundle script's, and the release assembly's
#                   tools/release/hosttest/run.sh), and the BB10-side host tests that need no
#                   BlackBerry file (needs Docker; fetches NDK r23c and the fonts)
#   chooser         the boot chooser's host test (needs Docker and the network)
#   kernel-series   the patch series applies to the pinned base and gives the recorded tree
#   kernel-build    builds q20_defconfig, and q20_android_defconfig without the GPU microcode
#                   (no-gpu-firmware.config), runs their static checks, the second core's entry
#                   test and the Bluetooth tool's host test (needs Docker and the network; long)
#   links-external  http(s) links in the Markdown files (needs the network)
#
# Run tools/ci/setup.sh once before: it makes the Python environment tools/ci/out/venv that
# this script puts first in PATH. Every step of a job runs even when an earlier one failed;
# the last lines list each step with its result and time, and the exit status is 1 when a
# step failed. The steps print paths, counts and test results only.
#
# meta checks the sign-off only when it knows the commit range:
#   BB2DROID_CI_BASE=origin/main BB2DROID_CI_HEAD=HEAD tools/ci/run.sh meta
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 1
ci=tools/ci
venv=${BB2DROID_CI_VENV:-$root/$ci/out/venv}
if [ -x "$venv/bin/python3" ]; then
    PATH=$venv/bin:$PATH
    export PATH
fi
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin

summary=""
failed=0
step() { # <name> <command...>
    name=$1
    shift
    if [ "${GITHUB_ACTIONS:-}" = true ]; then echo "::group::$name"; else echo "=== $name"; fi
    start=$(date +%s)
    if "$@"; then result=ok; else result=FAILED; failed=$((failed + 1)); fi
    if [ "${GITHUB_ACTIONS:-}" = true ]; then
        echo "::endgroup::"
        [ "$result" = ok ] || echo "::error::$name failed"
    fi
    line=$(printf '%-7s %5ss  %s' "$result" "$(($(date +%s) - start))" "$name")
    echo "--- $line"
    summary="$summary$line
"
}
skipped() { # <name> <why>
    line=$(printf '%-7s %5s   %s (%s)' skipped - "$1" "$2")
    echo "--- $line"
    summary="$summary$line
"
}
cpus() { getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2; }
bb10_image() {
    docker image inspect bb2droid-bb10-build >/dev/null 2>&1 || docker build -q -t bb2droid-bb10-build bb10/common
}
tabletest() {
    mkdir -p bb10/loader/out/work &&
        cc -std=c11 -O1 -Wall -Wextra -I devices/classic/bb10 -o bb10/loader/out/work/tabletest bb10/loader/hosttest/tabletest.c &&
        bb10/loader/out/work/tabletest
}
zimage_hashes() {
    for config in q20_defconfig q20_android_defconfig-no-gpu-firmware; do
        echo "$config zImage sha256 $(shasum -a 256 "kernel/msm8960/out/$config/zImage" | awk '{print $1}')"
    done
}

job=${1:-}
case $job in
meta)
    if [ -n "${BB2DROID_CI_BASE:-}" ] && [ -n "${BB2DROID_CI_HEAD:-}" ]; then
        step "sign-off on every commit" $ci/check-dco.sh "$BB2DROID_CI_BASE" "$BB2DROID_CI_HEAD"
    else
        skipped "sign-off on every commit" "no commit range: set BB2DROID_CI_BASE and BB2DROID_CI_HEAD"
    fi
    step "identifier shapes" python3 -I $ci/check-identifiers.py
    step "licence headers" python3 -I $ci/check-spdx.py
    step "wording" python3 -I $ci/check-wording.py
    step "tracked files and XML" python3 -I $ci/check-tree.py
    step "Markdown links and paths" python3 -I $ci/check-links.py
    step "YAML under .github" python3 -I $ci/check-yaml.py
    step "shell and Python lint" python3 -I $ci/lint.py
    ;;
host-tests)
    step "make-atags.py selftest" python3 kernel/msm8960/make-atags.py selftest
    step "patch-crumb-addr.py selftest" python3 kernel/msm8960/patch-crumb-addr.py selftest
    step "tz-proto-test.py" python3 kernel/msm8960/tz-proto-test.py
    step "make-payload.py selftest" python3 bb10/payload/make-payload.py --selftest
    step "pack-bundle.py selftest" python3 bb10/loader/pack-bundle.py selftest
    step "sdcard.py selftest" python3 -I installer/sdcard/sdcard.py selftest
    step "regdump-compare.py selftest" python3 -I tools/register-dump/regdump-compare.py --selftest
    step "register dump host test" tools/register-dump/host-test.sh
    step "audio probe host test" sh tools/audio-probe/hosttest/run.sh
    step "camera probe host test" sh tools/camera-probe/hosttest/run.sh
    step "modem probe host test" sh tools/modem-probe/hosttest/run.sh
    step "modem SIM tools host test" sh tools/modem-sim/hosttest/run.sh
    step "IMS probe host test" sh tools/ims-probe/hosttest/run.sh
    step "boot picture host test" python3 artwork/boot-picture/host-draw-test.py
    step "sha256-file host test" sh bb10/boot-chooser/hosttest/sum-test.sh
    step "autostart hook failsafe host test" bb10/autostart-hook/hosttest/run.sh
    step "android host tests" android/hosttest/run.sh
    step "sensors HAL host test" devices/classic/android/device/sensors/hosttest/run.sh
    step "lights HAL host test" devices/classic/android/device/lights/hosttest/run.sh
    step "audio HAL configuration host test" sh devices/classic/android/device/audio/hosttest/run.sh
    step "camera HAL host test" sh devices/classic/android/device/camera/hosttest/run.sh
    step "camera test app host test" sh tools/camera-test-app/hosttest/run.sh
    step "QMI RIL host test" sh devices/classic/android/device/modem/ril/hosttest/run.sh
    step "modem agent settings checks host test" python3 -I devices/classic/android/device/modem/agent/hosttest/test_envcheck.py
    step "device performance properties host test" python3 -I devices/classic/android/device/perf/hosttest/test_perf_props.py
    step "WebView change host test" python3 -I devices/classic/android/device/webview/hosttest/test_patch_webview.py
    step "perf host test" python3 -I tools/perf/hosttest/test_perf.py
    step "SELinux denial list host test" sh tools/selinux/hosttest/run.sh
    step "serial watcher host test" python3 -I tools/serial/hosttest/test_watch.py
    step "installer host test" installer/hosttest/run.sh
    step "installer window host test" installer/hosttest/run-gui.sh
    step "release zip and launcher host test" tools/release/hosttest/package-test.sh
    ;;
bb10-host)
    step "fetch NDK r23c and the fonts" $ci/fetch-inputs.sh ndk fonts
    step "host test image" bb10_image
    step "payload build and static checks" bb10/payload/build.sh
    step "payload host tests" bb10/payload/hosttest/run.sh
    step "boot bundle script host test" bb10/loader/hosttest/bundle-test.sh
    step "release assembly host test" tools/release/hosttest/run.sh
    step "start-up code and link-map check host test" bb10/common/hosttest/run.sh
    step "loader table test" tabletest
    step "loader flow test" bb10/loader/hosttest/flow.sh
    step "preserved-memory host test" bb10/preserved-memory/hosttest/build-and-run.sh
    step "physmem-read host test" bb10/physmem-read/hosttest/build-and-run.sh
    step "boot chooser app host test" sh bb10/boot-chooser-app/hosttest.sh
    if [ -f "${BB2DROID_STOCK_DIR:-local/stock}/bide-msm8x60" ]; then
        step "tz-watchdog-state host test" bb10/tz-watchdog-state/hosttest/build-and-run.sh
    else
        skipped "tz-watchdog-state host test" "needs stock BB10 files"
    fi
    skipped "loader emulator tests, every BB10 build.sh" "need the BB10 NDK sysroot"
    ;;
chooser)
    step "boot chooser host test" sh bb10/boot-chooser/host-test.sh
    ;;
kernel-series)
    step "patch series against the recorded tree" $ci/kernel-series.sh
    ;;
kernel-build)
    # q20_android_defconfig names the GPU microcode, which a runner does not have: the fragment
    # empties CONFIG_EXTRA_FIRMWARE and the build goes to its own output folder.
    step "build q20_defconfig" env JOBS="$(cpus)" kernel/msm8960/build.sh q20_defconfig
    step "build q20_android_defconfig without the GPU microcode" env JOBS="$(cpus)" \
        CONFIG_FRAGMENT=no-gpu-firmware.config OUT_NAME=q20_android_defconfig-no-gpu-firmware \
        kernel/msm8960/build.sh q20_android_defconfig
    step "check-image.py q20_defconfig" python3 kernel/msm8960/check-image.py q20_defconfig
    step "check-image.py --android q20_android_defconfig" \
        python3 kernel/msm8960/check-image.py --android q20_android_defconfig-no-gpu-firmware
    step "check-android-config.py q20_android_defconfig" \
        python3 kernel/msm8960/check-android-config.py q20_android_defconfig-no-gpu-firmware
    step "second-core entry under the emulator" \
        python3 kernel/msm8960/smp-entry-test.py kernel/msm8960/out/q20_android_defconfig-no-gpu-firmware
    step "switch between processes under the emulator" \
        python3 kernel/msm8960/asid-switch-test.py kernel/msm8960/out/q20_android_defconfig-no-gpu-firmware
    step "Bluetooth tool host test" sh tools/bluetooth-hci/host-test.sh
    step "zImage hashes (for information)" zimage_hashes
    skipped "q20_android_defconfig with the microcode, q20_android_test_defconfig, their checks" "need the GPU microcode"
    ;;
links-external)
    step "external links" python3 -I $ci/check-links.py --external
    ;;
*)
    sed -n '5,32p' "$0" >&2
    exit 2
    ;;
esac

echo
echo "job $job:"
printf '%s' "$summary"
if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    { echo "### $job"; echo '```'; printf '%s' "$summary"; echo '```'; } >> "$GITHUB_STEP_SUMMARY"
fi
[ "$failed" -eq 0 ]
