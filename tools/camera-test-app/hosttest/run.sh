#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of the Q20 Camera Test app (tools/camera-test-app): manifest, module, source rules, build
# script, and the rotation arithmetic (CalcCheck.java) when the computer has a JDK. Needs python3.
# No container, no phone, no network.
#
#   sh tools/camera-test-app/hosttest/run.sh [unittest arguments, e.g. -k Sources]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
exec python3 -B "$here/test_camtest.py" "$@"
