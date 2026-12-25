#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of the camera HAL camera.q20 (../). No phone; nothing of this needs an Android source tree, except
# part 5, which runs only when one is named.
#   1. test_camera.py: the static configuration (the camera module and its return values, the static metadata
#      keys for the level the cameras claim, the paths the sources open, the init script, ueventd, SELinux, VINTF,
#      features, camcorder profiles, the property, the build switches, the boot configurations). Python only.
#   2. test_torch.c: the torch unit (../torch.c) against a fake kernel, and its node I/O (../torch_node.c).
#   3. test_preview.c: the preview picture (../preview.c) against the row source of ../isp.c, its output formats and
#      the focus measure. Its NEON loops against the plain ones run on ARM only (an ARM computer, or the phone:
#      the file says how); a line says so elsewhere.
#      test_capture.c: the image pipeline, 3A, output sizes, V4L2 code and capture engine against a stand-in for
#      the test kernel's capture driver (fake_v4l2.c: synthetic Bayer frames in real time, injected faults), with
#      the JPEG stand-in jpeg_stub.c.
#   4. test_yuv.c (../../gralloc-ion/hosttest/): the YUV buffer layouts of gralloc.q20ion that the camera writes.
#   5. test_hal3.c: the static metadata built with AOSP's camera_metadata library, and the camera3 device
#      (../hal3.c) driven as the camera provider drives it, with a stand-in gralloc. Needs the AOSP headers and
#      system/media/camera/src: BB2DROID_AOSP_HEADERS names a folder that holds hardware/libhardware/include,
#      system/media/camera/{include,src}, system/media/private/camera/include, system/core/libcutils/include and
#      system/core/libsystem/include. Skipped (with a line saying so) without it.
#   6. test_jpeg.c: the real JPEG encoder and EXIF (../jpeg.c) where libjpeg is installed (pkg-config libjpeg);
#      skipped with a line saying so elsewhere.
#
#   devices/classic/android/device/camera/hosttest/run.sh
#
# Parts 2 to 5 need Linux and a C compiler (CC, default cc). Elsewhere they run in a container of the image
# BB2DROID_CAMERA_TEST_IMAGE (default bb2droid-kernel-build, kernel/msm8960/Dockerfile; any Linux image with gcc
# does); BB2DROID_CAMERA_TEST_NAME names the container. Part 6 runs on this computer before that.
# Output: one line per case and "CAMERA-HOSTTEST pass=N fail=M" per binary; the exit status is 0 when every case
# that ran passed.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
hal=$(dirname "$here")
gralloc=$(dirname "$hal")/gralloc-ion
status=0

jpeg_test() {
    if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists libjpeg; then
        # GCC warns about two things clang does not: -Wmaybe-uninitialized in test_jpeg.c and -Wformat-truncation of
        # the EXIF date in jpeg.c.
        gcc_only=""
        case $("${CC:-cc}" --version 2>/dev/null | head -n 1) in
            *clang*) ;;
            *) gcc_only="-Wno-maybe-uninitialized -Wno-format-truncation" ;;
        esac
        # shellcheck disable=SC2046,SC2086 # pkg-config prints a list of words; so is gcc_only
        "${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter $gcc_only -I"$here/stub" -I"$hal" \
            $(pkg-config --cflags libjpeg) -o "$1/test_jpeg" "$here/test_jpeg.c" "$hal/jpeg.c" "$hal/isp.c" "$hal/preview.c" \
            $(pkg-config --libs libjpeg) -lm && "$1/test_jpeg"
    else
        echo "skipped: test_jpeg (no libjpeg here: pkg-config libjpeg finds none; e.g. libjpeg-turbo8-dev or Homebrew jpeg-turbo)"
    fi
}

if [ "${BB2DROID_CAMERA_TEST_INNER:-}" != 1 ]; then
    python3 -B -I "$here/test_camera.py"
fi

if [ "$(uname -s)" != Linux ]; then
    work=$(mktemp -d "${TMPDIR:-/tmp}/b2d-camera-XXXXXX")
    trap 'rm -rf "$work"' EXIT INT TERM
    jpeg_test "$work" || status=1
    command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
    command -v docker >/dev/null 2>&1 || { echo "camera host test: parts 2-5 need Linux, or Docker to run in a Linux container" >&2; exit 2; }
    aosp=""
    if [ -n "${BB2DROID_AOSP_HEADERS:-}" ]; then
        aosp="-v ${BB2DROID_AOSP_HEADERS}:/aosp:ro -e BB2DROID_AOSP_HEADERS=/aosp"
    fi
    # shellcheck disable=SC2086 # aosp is a list of words
    docker run --rm --name "${BB2DROID_CAMERA_TEST_NAME:-bb2droid-camera-hosttest-$$}" -e BB2DROID_CAMERA_TEST_INNER=1 \
        -e BB2DROID_CAMERA_JPEG_DONE=1 $aosp -v "$hal":/hal:ro -v "$gralloc":/gralloc:ro \
        "${BB2DROID_CAMERA_TEST_IMAGE:-bb2droid-kernel-build}" sh /hal/hosttest/run.sh || status=1
    exit $status
fi

[ -d /gralloc ] && gralloc=/gralloc
work=$(mktemp -d /tmp/b2d-camera-XXXXXX)
trap 'rm -rf "$work"' EXIT INT TERM
flags="-std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -pthread -I$here/stub -I$hal -I$here -DQ20_TEST_ROOT=\"$work/root\""
# shellcheck disable=SC2086 # flags is a list of words
"${CC:-cc}" $flags -o "$work/test_torch" "$hal/torch.c" "$here/test_torch.c"
# shellcheck disable=SC2086
"${CC:-cc}" $flags -DQ20_TEST_NODE_IO -o "$work/test_torch_node" "$hal/torch_node.c" "$here/test_torch.c"
# shellcheck disable=SC2086
"${CC:-cc}" $flags -o "$work/test_capture" "$here/test_capture.c" "$here/fake_v4l2.c" "$here/jpeg_stub.c" \
    "$hal/isp.c" "$hal/preview.c" "$hal/aaa.c" "$hal/streams.c" "$hal/v4l2.c" "$hal/engine.c" -lm
# shellcheck disable=SC2086
"${CC:-cc}" $flags -o "$work/test_preview" "$here/test_preview.c" "$hal/isp.c" "$hal/preview.c" -lm
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I"$gralloc" -o "$work/test_yuv" "$gralloc/hosttest/test_yuv.c"
"$work/test_torch" || status=1
"$work/test_torch_node" || status=1
"$work/test_preview" || status=1
"$work/test_capture" || status=1
"$work/test_yuv" || status=1

if [ -n "${BB2DROID_AOSP_HEADERS:-}" ]; then
    a=$BB2DROID_AOSP_HEADERS
    inc="-I$a/hardware/libhardware/include -I$a/system/media/camera/include -I$a/system/media/private/camera/include -I$a/system/core/libcutils/include -I$a/system/core/libsystem/include"
    # camera_metadata.c as AOSP has it (it leaves stddef.h and string.h to bionic's headers).
    # shellcheck disable=SC2086
    "${CC:-cc}" -std=gnu11 -O1 -w -I"$here/stub" $inc -include stddef.h -include string.h -c \
        "$a/system/media/camera/src/camera_metadata.c" -o "$work/camera_metadata.o"
    # shellcheck disable=SC2086
    "${CC:-cc}" $flags $inc -DLOG_TAG=\"camera.q20\" -o "$work/test_hal3" "$here/test_hal3.c" "$here/fake_v4l2.c" \
        "$here/jpeg_stub.c" "$hal/hal3.c" "$hal/metadata.c" "$hal/isp.c" "$hal/preview.c" "$hal/aaa.c" "$hal/streams.c" "$hal/v4l2.c" \
        "$hal/engine.c" "$work/camera_metadata.o" -lm
    "$work/test_hal3" || status=1
else
    echo "skipped: test_hal3 (BB2DROID_AOSP_HEADERS is not set: no AOSP camera headers and camera_metadata sources)"
fi

if [ "${BB2DROID_CAMERA_JPEG_DONE:-}" != 1 ]; then
    jpeg_test "$work" || status=1
fi
exit $status
