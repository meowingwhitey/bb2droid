#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of libq20-ril (the QMI RIL): the library built for the computer with harness.c playing libril,
# against the simulated modem of tools/modem-sim/hosttest/fake_modem.py. test_ril.py says what each case
# checks. Needs python3 and a C compiler (CC, default cc): no container, no source tree, no phone.
# The harness and the library's logs go to a temporary folder, removed afterwards (never into the device
# tree: install-device-tree.sh copies the whole tree).
#
#   sh devices/classic/android/device/modem/ril/hosttest/run.sh [unittest arguments, e.g. -k missing]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/b2d-ril-XXXXXX")
trap 'rm -rf "$work"' EXIT
python3 -B -I "$here/test_ril.py" "$work" "$@"
