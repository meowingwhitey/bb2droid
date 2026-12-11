#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of tools/ims-probe. Does not contact a phone. macOS or Linux, Python 3.8 or newer, a C
# compiler (CC, default cc).
#
#   sh tools/ims-probe/hosttest/run.sh
#
#   1. Syntax: sh -n, ksh -n, dash -n (those found) of this script, bash -n of build.sh, a parse of
#      the Python files (no bytecode written).
#   2. milenage.py: AES-128 against FIPS 197 and Milenage against TS 35.208 test sets 1 and 2.
#   3. test_ims_reg.py: ims-reg built for the computer (cc -DIMS_REG_HOST) against fake_ims.py's
#      card (tools/modem-sim's simulated QMUX device with UIM card status, read, authenticate),
#      DNS server and P-CSCF on loopback: ISIM and USIM registrations, P-CSCF from EF_P-CSCF (FQDN
#      and IPv4 entries), the home and the default domain, sync failure, MAC failure, algorithm
#      choice, UDP and TCP, 423, 513, provisional answers, refusals, time-outs, a signal, XFRM and
#      rule failures, -C; the digest, Security-Verify, the XFRM requests (keys, SPIs, ports) and
#      the rule and table entry checked; no identifier in the output; the source rules.
#   4. The ARM build: when the NDK is there, build.sh (two identical builds, static ELF checks).
# Output under tools/ims-probe/out/work/hosttest/. Last line HOSTTEST pass=<n> fail=<m>.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$TOP/../.." && pwd)
W=$TOP/out/work/hosttest
host=$(uname -s | tr '[:upper:]' '[:lower:]')-x86_64
NDK=${BB2DROID_NDK_BIN:-$ROOT/local/android-ndk-r23c/toolchains/llvm/prebuilt/$host/bin}
passes=0
fails=0

ok() { echo "ok   $1"; passes=$((passes + 1)); }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

[ -n "$W" ] && rm -rf "$W"
mkdir -p "$W"

# ---------- 1. syntax ----------
for s in sh ksh dash; do
	if command -v "$s" > /dev/null 2>&1; then
		check "$s -n hosttest/run.sh" "$s -n '$HERE/run.sh'"
	fi
done
if command -v bash > /dev/null 2>&1; then
	check "bash -n build.sh" "bash -n '$TOP/build.sh'"
fi
check "Python files parse" \
	"python3 -I -B -c 'import ast, sys; [ast.parse(open(f).read(), f) for f in sys.argv[1:]]' '$HERE/milenage.py' '$HERE/fake_ims.py' '$HERE/test_ims_reg.py'"

# ---------- 2. AES and Milenage ----------
check "milenage.py: FIPS 197 and TS 35.208 sets 1, 2" "python3 -I -B '$HERE/milenage.py' > '$W/milenage.txt' 2>&1"

# ---------- 3. tests ----------
if python3 -I -B "$HERE/test_ims_reg.py" "$W" > "$W/tests.txt" 2>&1; then
	ok "test_ims_reg.py ($(sed -n 's/^Ran \([0-9]*\) tests* .*/\1/p' "$W/tests.txt") tests)"
else
	bad "test_ims_reg.py (see $W/tests.txt)"
	tail -30 "$W/tests.txt"
fi

# ---------- 4. ARM build ----------
if [ -x "$NDK/clang" ]; then
	if bash "$TOP/build.sh" > "$W/build.txt" 2>&1; then
		ok "build.sh: two identical builds, static ARM checks"
	else
		bad "build.sh (see $W/build.txt)"
	fi
else
	echo "skip ARM build: no NDK at $NDK"
fi

echo "HOSTTEST pass=$passes fail=$fails"
[ "$fails" = 0 ]
