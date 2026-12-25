#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host flow test: handoff-loader.c compiled natively against hosttest/shim (fake QNX calls, fake physical
# memory, C models of the masked sections) and run through every subcommand and failure path.
# It checks argument parsing, preparation order, verdicts and exit codes. It does not run the
# assembly (emu.py does) and says nothing about QNX or the device.
#
#   hosttest/flow.sh            (run.sh calls it)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
root=$(cd "$src/../.." && pwd)
work=${BB2DROID_LOADER_WORK:-$src/out/work}
profile=$root/devices/${DEVICE:-classic}/bb10
bin=$work/handoff-loader-host
mkdir -p "$work"
cc -std=gnu17 -O1 -g -Wall -Wextra -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast \
    -DLOADER_HOSTTEST -include "$here/shim/shim.h" -I "$here/shim" -I "$profile" \
    -o "$bin" "$src/handoff-loader.c" "$here/shim/shim.c" || { echo "flow: host build failed"; exit 1; }

pass=0
fail=0
out=$work/flow-case.txt

# out() of bb10/common/toolio.h formats into 400 bytes: a longer line loses its end and its newline, and
# the next line is glued to it. True when no line of the tool is that long and none starts mid-line.
cut_lines() {
    [[ -z $(awk '!/^SHIM/ && (length($0) >= 399 || index($0, "LOADER ") > 1)' "$1") ]]
}

# t <expected rc> <expected verdict> <must contain (ERE) or -> <must not contain (ERE) or -> [VAR=value ...] -- args...
t() {
    local want_rc=$1 want_verdict=$2 must=$3 must_not=$4 rc problem=""
    shift 4
    local envs=()
    while [[ $1 != -- ]]; do envs+=("$1"); shift; done
    shift
    env ${envs[@]+"${envs[@]}"} "$bin" "$@" > "$out" 2>&1
    rc=$?
    [[ $rc == "$want_rc" ]] || problem+=" rc=$rc(want $want_rc)"
    grep -q "^LOADER RESULT rc=$want_rc $want_verdict\$" "$out" || problem+=" verdict($(grep '^LOADER RESULT' "$out"))"
    [[ $must == - ]] || grep -Eq "$must" "$out" || problem+=" missing[$must]"
    [[ $must_not == - ]] || ! grep -Eq "$must_not" "$out" || problem+=" unexpected[$must_not]"
    cut_lines "$out" || problem+=" a-line-was-cut(out() holds 399 bytes)"
    if [[ -z $problem ]]; then
        pass=$((pass + 1))
        echo "ok   rc=$rc $want_verdict :: ${envs[*]+${envs[*]} }handoff-loader $*"
    else
        fail=$((fail + 1))
        echo "FAIL$problem :: ${envs[*]+${envs[*]} }handoff-loader $*"
        tail -5 "$out"
    fi
}

E='^LOADER ENTER'      # the section was entered
M='masked=0x600001df'  # interrupts and asynchronous aborts were really masked

# --- normal runs
t 0 INFO-OK 'ttbr1 cpu0=.* cpu1=' "$E" -- info
t 0 INFO-OK 'cycles_per_sec=0x019bfcc000000000 .*' "$E" -- info
t 0 INFO-OK 'cpuinfo cpu1 .*clockcycles_incr_bit=32' "$E" -- info
t 0 INFO-OK 'callout \+0x00: e59f0010 e5900000' "$E" -- info
t 0 INFO-OK 'callout=0x00000000 \(none' "$E" BB2DROID_FAKE_CLOCK=plain -- info
t 0 IRQOFF-OK "$M.*after=0x6000001f" - -- irqoff 0 1
t 0 IRQOFF-OK 'abort-mask took effect \(CPSR.A before=0 after cpsid=1 restored=0\)' - -- irqoff 0 10
t 0 IRQOFF-OK 'abort-mask ignored' - BB2DROID_FAKE_NOAMASK=1 -- irqoff 0 10
t 0 IRQOFF-OK 'mpidr=0x80000001' - -- irqoff 1 100
t 0 IRQOFF-OK 'hold exit=iteration-cap .*agree=n/a' - -- --notimer irqoff 0 10
t 0 IRQOFF-DRY-OK 'variant=dry' "$M" -- --dry irqoff 0 10
t 0 RALLY-OK 't1 state=DONE.*masked=0x600001df.*parked_exit=word-changed' - -- rally 10
t 0 RALLY-DRY-OK 't1_seen=PARKED' "$M" -- --dry rally 10
t 0 CACHE-OK 'L2\(csselr=2\).*ways=8 sets=256' - -- cache 0
t 0 CACHE-OK 'mpidr=0x80000001' - -- cache 1
t 0 CACHE-DRY-OK - "$M" -- --dry cache 0
t 0 FLUSH-OK 'op=DCCISW' - -- flush 0
t 0 FLUSH-OK 'op=DCCSW .*' - -- flush 1 --clean-only
t 0 FLUSH-DRY-OK - "$M" -- --dry flush 0
t 0 TTBR-OK 'inside=0x9090202b after=0x81cc802b probe=0x51c0ffee crumb=0xb00db' - -- ttbr 0
t 0 MMUCYCLE-OK 'crumb=0xb80fb' - -- mmucycle --stage 2 --solo
t 0 MMUCYCLE-OK 'crumb=0xf80ff' - -- mmucycle --stage 2
t 0 MMUCYCLE-OK 'crumb=0xbfffb' - -- mmucycle --stage 5 --solo
t 0 MMUCYCLE-OK 'crumb=0xfffff' - -- mmucycle --stage 5
t 0 TTBR-OK 'mpidr=0x80000001' - -- ttbr 1
t 0 TTBR-DRY-OK 'inside=0x81cc802b' "$M" -- --dry ttbr 0
t 0 MMUCYCLE-STAGE1-TABLE-OK 'placement=free-slot.*|verify_bad_words=0' "$E" -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK - "$E" -- mmucycle --stage 1
for stage in 2 3 4 5; do
    t 0 MMUCYCLE-OK "ttbcr seen=0x1 inside=0x0 after=0x1" - -- mmucycle --stage $stage --solo
    t 0 MMUCYCLE-OK "t1 state=DONE.*parked_exit=word-changed" - -- mmucycle --stage $stage
    t 0 MMUCYCLE-DRY-OK "ttbcr seen=0x1 inside=0x1 after=0x1" "$M" -- --dry mmucycle --stage $stage
done
t 0 MMUCYCLE-OK 'read_while_off=0x10c5787c after=0x10c5787d' - -- mmucycle --stage 4 --solo
t 0 MMUCYCLE-OK 'placement=already-identity-section' - BB2DROID_FAKE_SLOT=identity -- mmucycle --stage 3 --solo
t 0 MMUCYCLE-OK - - BB2DROID_FAKE_NOEXEC=1 -- mmucycle --stage 3 --solo
t 0 MMUCYCLE-DRY-OK - - BB2DROID_FAKE_NOEXEC=1 -- --dry mmucycle --stage 3 --solo
# --- timer variants (the default is the device: both counters clear on match)
t 0 IRQOFF-OK 'timer DGT .*usable=0 \(not enabled\)' - BB2DROID_FAKE_TIMER=gptonly -- irqoff 0 10
t 0 IRQOFF-OK 'timer DGT .*usable=0 \(period too short\)' - BB2DROID_FAKE_TIMER=short -- irqoff 0 10
t 0 IRQOFF-OK 'timer chosen=none' - BB2DROID_FAKE_TIMER=dead -- irqoff 0 10
t 0 IRQOFF-OK 'hold exit=iteration-cap' - BB2DROID_FAKE_TIMER=dead -- irqoff 0 10
t 0 CACHE-OK 'mlockall skipped' - BB2DROID_FAKE_NOMLOCK=1 -- --nolock cache 0
t 0 INFO-OK 'cpu1 .*(no answer|timed out|not read)' "$E" BB2DROID_FAKE_CPU1_OFFLINE=1 -- info

# --- usage errors: nothing may start
t 1 USAGE - 'prepare|ENTER' -- bogus
t 1 USAGE - 'prepare|ENTER' -- irqoff 2 1
t 1 USAGE - 'prepare|ENTER' -- irqoff 0 0
t 1 USAGE - 'prepare|ENTER' -- irqoff 0 500
t 1 USAGE - 'prepare|ENTER' -- irqoff 0 20000 --long
t 1 USAGE - 'prepare|ENTER' -- irqoff 0 3001 --long
t 1 USAGE - 'prepare|ENTER' -- rally 300
t 1 USAGE - 'prepare|ENTER' -- flush 0 --long
t 1 USAGE - 'prepare|ENTER' -- mmucycle --stage 6
t 1 USAGE - 'prepare|ENTER' -- mmucycle --stage 0
t 1 USAGE - 'prepare|ENTER' -- ttbr
t 1 USAGE - 'prepare|ENTER' -- cache 0 extra
t 1 USAGE - 'prepare|ENTER' --

# --- refusals and preparation failures: the section must not be entered
t 3 REFUSED-PREPARE 'irqoff --long needs a timer' "$E" -- --notimer irqoff 0 500 --long
t 3 REFUSED-PREPARE 'irqoff --long needs a timer' "$E" BB2DROID_FAKE_TIMER=dead -- irqoff 0 500 --long
t 3 REFUSED-PREPARE 'irqoff --long needs a timer' "$E" BB2DROID_FAKE_TIMER=fast -- irqoff 0 500 --long
t 2 PREPARE-FAILED 'calibrate failed: clock_gettime' "$E" BB2DROID_FAKE_CLOCK=stuck -- irqoff 0 10
t 2 PREPARE-FAILED 'calibrate round=0 n=100000 wall_ns=0 ' "$E" BB2DROID_FAKE_CLOCK=stuck -- rally 10
t 4 RALLY-FAIL 'T1 left the park by its iteration cap .*crumb=0x' - BB2DROID_FAKE_T0_NORELEASE=1 -- rally 10
t 3 CPU1-UNAVAILABLE 'Nothing was masked' "$E" BB2DROID_FAKE_CPU1_OFFLINE=1 -- rally 10
t 3 CPU1-UNAVAILABLE 'Nothing was masked' "$E" BB2DROID_FAKE_CPU1_OFFLINE=1 -- mmucycle --stage 5
t 0 MMUCYCLE-OK - - BB2DROID_FAKE_CPU1_OFFLINE=1 -- mmucycle --stage 5 --solo
t 3 CPU1-UNAVAILABLE 'state=WRONGCPU' "$E" BB2DROID_FAKE_CPU1_STUCK0=1 -- rally 10
t 3 REFUSED-PREPARE 'wrong core' "$E" BB2DROID_FAKE_CPU1_STUCK0=1 -- irqoff 1 10
t 2 PREPARE-FAILED 'no SYS mode' "$E" BB2DROID_FAKE_NOPRIV=1 -- irqoff 0 10
t 2 INFO-NO-CORE 'no SYS mode' "$E" BB2DROID_FAKE_NOPRIV=1 -- info
t 2 PREPARE-FAILED 'ThreadCtl failed' "$E" BB2DROID_FAKE_CTLFAIL=1 -- cache 0
t 2 PREPARE-FAILED 'mlockall failed' "$E" BB2DROID_FAKE_NOMLOCK=1 -- cache 0
# --- placement of the table and the trampoline (larger buffers are held until one
#     reaches a megabyte whose identity slot is free; all the others are unmapped before the section)
L=BB2DROID_FAKE_LIVE_REPORT=1
t 0 MMUCYCLE-OK 'place buf 0 .*pa=0x90901000 .*: free-slot' 'place buf 1 ' -- mmucycle --stage 2 --solo
t 0 MMUCYCLE-OK 'place released=0 buffers \(0 KiB\) munmap_failed=0 kept=1' - -- mmucycle --stage 2 --solo
t 0 MMUCYCLE-OK 'place buf 1 .*pa=0x90911000 len=0x1000000 .*: free-slot' - BB2DROID_FAKE_SLOT=conflict -- mmucycle --stage 2 --solo
t 0 MMUCYCLE-OK 'place using buf 1: table pa=0x90a00000 trampoline pa=0x90a04000 slot=0x90a ' - BB2DROID_FAKE_SLOT=conflict -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place released=1 buffers \(64 KiB\) munmap_failed=0 kept=1' - BB2DROID_FAKE_SLOT=conflict -- mmucycle --stage 3 --solo
t 0 MMUCYCLE-OK 'SHIM anonymous buffers still mapped at exit=1 of 2' - $L BB2DROID_FAKE_SLOT=conflict -- mmucycle --stage 3 --solo
# the memory map read on the phone: the small buffer and three 16 MiB ones land under the full part
# of the kernel table, the fifth spans 0x8fe..0x90d and is used from 0x90c00000
t 0 MMUCYCLE-OK 'place buf 0 .*pa=0x82d20000 len=0x10000 .*slots 0x82d\.\.0x82d .*CONFLICT' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place buf 3 .*pa=0x85000000 len=0x1000000 .*slots 0x850\.\.0x85f .*CONFLICT' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place buf 4 .*pa=0x8fe00000 len=0x1000000 .*slots 0x8fe\.\.0x90d held=65600 KiB: free-slot' 'place buf 5 ' BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place released=4 buffers \(49216 KiB\) munmap_failed=0 kept=1' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'mmucycle table pa=0x90c00000 trampoline pa=0x90c04000 slot=0x90c kernel entry there=0x00000000 placement=free-slot' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'section=0x90c1140e .*verify_bad_words=0' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'crumb=0xfffff' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'SHIM anonymous buffers still mapped at exit=1 of 5' - $L BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5 --solo
t 0 MMUCYCLE-DRY-OK 'place using buf 4: table pa=0x90c00000' "$M" BB2DROID_FAKE_PHYS=device -- --dry mmucycle --stage 5
t 0 MMUCYCLE-STAGE1-TABLE-OK 'place using buf 4: table pa=0x90c00000' "$E" BB2DROID_FAKE_PHYS=device -- mmucycle --stage 1
t 0 MMUCYCLE-OK - - BB2DROID_FAKE_PHYS=device BB2DROID_FAKE_NOEXEC=1 -- mmucycle --stage 3 --solo
t 0 MMUCYCLE-DRY-OK 'exec=0 .*: free-slot' - BB2DROID_FAKE_PHYS=device BB2DROID_FAKE_NOEXEC=1 -- --dry mmucycle --stage 3 --solo
# the first eight buffers conflict (one small, seven of 16 MiB), the ninth is high enough
t 0 MMUCYCLE-OK 'place buf 7 .*pa=0x89000000 .*CONFLICT' - BB2DROID_FAKE_PHYS=low8 -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place buf 8 .*pa=0x8fe00000 .*: free-slot' 'place buf 9 ' BB2DROID_FAKE_PHYS=low8 -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'place released=8 buffers \(114752 KiB\) munmap_failed=0 kept=1' - BB2DROID_FAKE_PHYS=low8 -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'SHIM anonymous buffers still mapped at exit=1 of 9' - $L BB2DROID_FAKE_PHYS=low8 -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'ident_read=0x[0-9a-f]{8} .*t1_seen=PARKED' - BB2DROID_FAKE_PHYS=low8 -- mmucycle --stage 5
# no 16 MiB or 8 MiB run: the size is halved, the fourth 4 MiB buffer is high enough
t 0 MMUCYCLE-OK 'place alloc len=0x1000000 failed errno=[0-9]+' - BB2DROID_FAKE_PHYS=fragmented -- mmucycle --stage 4 --solo
t 0 MMUCYCLE-OK 'place buf 4 .*pa=0x91000000 len=0x400000 .*: free-slot' - BB2DROID_FAKE_PHYS=fragmented -- mmucycle --stage 4 --solo
t 0 MMUCYCLE-OK 'place released=4 buffers \(12352 KiB\)' - BB2DROID_FAKE_PHYS=fragmented -- mmucycle --stage 4 --solo
# a mapping whose contiguous run is shorter than its length: only the run is searched
t 0 MMUCYCLE-OK 'place buf 1 .*len=0x1000000 contiguous=0x200000 .*slots 0x909\.\.0x90b .*: free-slot' - BB2DROID_FAKE_SLOT=conflict BB2DROID_FAKE_SHORTRUN=1 -- mmucycle --stage 3 --solo
t 0 MMUCYCLE-OK 'contiguous=0x200000 .*slots 0x8fe\.\.0x8ff .*CONFLICT' - BB2DROID_FAKE_PHYS=device BB2DROID_FAKE_SHORTRUN=1 -- mmucycle --stage 3 --solo
# refusals: everything is unmapped again and nothing was entered
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'within the --ballast cap \(17 buffers, 262144 KiB' "$E" BB2DROID_FAKE_SLOT=allconflict -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'place released=17 buffers \(262208 KiB\) munmap_failed=0 kept=0' "$E" BB2DROID_FAKE_SLOT=allconflict -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'SHIM anonymous buffers still mapped at exit=0 of 17' "$E" $L BB2DROID_FAKE_SLOT=allconflict -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'SHIM anonymous buffers still mapped at exit=0 of 17' "$E" $L BB2DROID_FAKE_SLOT=allconflict -- --dry mmucycle --stage 5
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'within the --ballast cap \(1 buffers, 0 KiB' 'place buf 1 ' BB2DROID_FAKE_SLOT=conflict -- mmucycle --stage 2 --solo --ballast 0
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'within the --ballast cap \(4 buffers, 49152 KiB of large buffers, cap 48 MiB' "$E" BB2DROID_FAKE_PHYS=device -- mmucycle --stage 2 --solo --ballast 48
t 0 MMUCYCLE-OK 'place using buf 4' - BB2DROID_FAKE_PHYS=device -- mmucycle --stage 2 --solo --ballast 64
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'within no contiguous memory left for the smallest buffer' "$E" BB2DROID_FAKE_PHYS=exhausted -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'SHIM anonymous buffers still mapped at exit=0 of [0-9]+' "$E" $L BB2DROID_FAKE_PHYS=exhausted -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'within the buffer count cap \(32 buffers, 31744 KiB' "$E" BB2DROID_FAKE_MAXALLOC=100000 BB2DROID_FAKE_SLOT=allconflict -- mmucycle --stage 2 --solo
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'SHIM anonymous buffers still mapped at exit=0 of 32' "$E" $L BB2DROID_FAKE_MAXALLOC=100000 BB2DROID_FAKE_SLOT=allconflict -- mmucycle --stage 2 --solo
t 1 USAGE - 'prepare|ENTER' -- mmucycle --ballast 513
t 1 USAGE - 'prepare|ENTER' -- ttbr 0 --ballast 16
t 1 USAGE - 'prepare|ENTER' -- mmucycle --ballast
t 0 INFO-OK 'kernel level-2 entry for va=0x82d24000 is 0x8765445e \(maps something else\)' "$E" BB2DROID_FAKE_PHYS=device -- info
t 0 INFO-OK - 'kernel level-2 entry' -- info
# what the device does (second run): the F bit cannot be set, A and I can
t 0 IRQOFF-OK 'masked=0x6000019f.*after=0x6000001f' - BB2DROID_FAKE_NOFMASK=1 -- irqoff 0 10
t 0 IRQOFF-OK 'fiq-mask ignored: FIQ stays enabled' - BB2DROID_FAKE_NOFMASK=1 -- irqoff 1 10
t 0 RALLY-OK 't1 state=DONE.*masked=0x6000019f.*parked_exit=word-changed' - BB2DROID_FAKE_NOFMASK=1 -- rally 10
t 0 TTBR-OK 'masked=0x6000019f' - BB2DROID_FAKE_NOFMASK=1 -- ttbr 1
t 0 MMUCYCLE-OK 'masked=0x6000019f' - BB2DROID_FAKE_NOFMASK=1 BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 3 REFUSED-ATTRIBUTES 'no normal-memory region' "$E" BB2DROID_FAKE_PRRR=0 -- mmucycle
t 3 'REFUSED-[A-Z-]*' 'TTBCR' "$E" BB2DROID_FAKE_TTBCR=0 -- mmucycle --stage 2 --solo
t 3 'REFUSED-[A-Z-]*' 'TTBCR' "$E" BB2DROID_FAKE_TTBCR=2 -- mmucycle --stage 2 --solo
t 0 TTBR-OK 'words=1024' - BB2DROID_FAKE_TTBCR=2 -- ttbr 0

# --- the table copy after system calls: a mismatch is listed and the copy repeated
t 0 MMUCYCLE-STAGE1-TABLE-OK 'verify_bad_words=0 table_retries=0$' 'table diff' -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK 'mmucycle table first verification \(after the system calls that followed the copy\): differing_words=8$' - BB2DROID_FAKE_TABLE_FLIP=1 -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK 'mmucycle table diff index=0xff0 \(va 0xff000000, kernel half\) copy=0x[0-9a-f]{8} live=0x[0-9a-f]{8}$' - BB2DROID_FAKE_TABLE_FLIP=1 -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK 'mmucycle table diff index=0xff7 ' 'index=0xfe|index=0xff8' BB2DROID_FAKE_TABLE_FLIP=1 -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK 'table copy repeated back to back: retries=1 of 3 differing_words=0 placement=ok$' - BB2DROID_FAKE_TABLE_FLIP=1 -- mmucycle
t 0 MMUCYCLE-STAGE1-TABLE-OK 'verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 -- mmucycle
t 0 MMUCYCLE-OK 'verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5
t 0 MMUCYCLE-OK 'BACK mmucycle stage=5 \(table copy right before the section: tries=1\)$' - BB2DROID_FAKE_TABLE_FLIP=1 BB2DROID_FAKE_PHYS=device -- mmucycle --stage 5

# --- handoff. Blobs come from bb10/payload/make-payload.py; the shim plays the
# preservedmem table of contents, the word page and the KPSS block. A real run "jumps" into the
# shim's model, which prints SHIM JUMP lines and leaves with _exit(0): there is no RESULT line.
mk="python3 -I $root/bb10/payload/make-payload.py"
B=$work/ow-hold.blob
$mk build --preset hold --pmem-base 0xbfefb000 --run-id 0x12030001 -o "$B" > "$work/ow-hold.build.txt" 2>&1 &&
    $mk build --preset hold --pmem-base 0xbfefc000 --run-id 0x12030002 -o "$work/ow-otherbase.blob" > /dev/null 2>&1 &&
    $mk build --preset hold --pmem-base 0xbfefb000 --ring-pa 0xbfffb000 --run-id 0x12030003 -o "$work/ow-ring.blob" > /dev/null 2>&1 &&
    $mk build --preset hold --words-pa 0 --log-pa 0xbfefd000 --log-len 0x3e000 --run-id 0x12030004 -o "$work/ow-nowords.blob" > /dev/null 2>&1 ||
    { echo "flow: make-payload.py could not build the test blobs"; exit 1; }
python3 -I - "$B" "$work" <<'PY'
import sys
blob = bytearray(open(sys.argv[1], "rb").read())
flipped = bytearray(blob); flipped[0x300] ^= 1
open(sys.argv[2] + "/ow-flipped.blob", "wb").write(flipped)
open(sys.argv[2] + "/ow-short.blob", "wb").write(blob[:0x100])
open(sys.argv[2] + "/ow-long.blob", "wb").write(blob + bytes(0x40000))
PY
O="handoff --blob $B --pmem-base bfefb000 --park-base bff7b000"
J='^SHIM JUMP'
s() { echo "handoff --blob $work/ow-seg-$1.bundle --pmem-base bfefb000 --park-base bff7b000"; }
python3 -I "$here/mkfake.py" "$root/bb10/payload/make-payload.py" "$src/pack-bundle.py" "$work" ||
    { echo "flow: mkfake.py could not build the segment bundles"; exit 1; }
t 0 HANDOFF-CHECK-OK 'version=9 ' "$E|$J|LAST LINE" -- --check $O
t 0 HANDOFF-CHECK-OK 'header check: OK' "$E|$J" -- $O --check
t 0 HANDOFF-CHECK-OK 'blob mem_size=0x3000 checksum=0x[0-9a-f]{8} id=0x12030001 kpss=0x0208a000 words=0xbfefb000 log=0xbfefd000\+0x3e000 ring=0x00000000 deny_ranges=6' - -- --check $O
t 0 HANDOFF-CHECK-OK 'preservedmem object bb2droid_trace pa=0xbfefb000 size=0x80000 .*--pmem-base=0xbfefb000' - -- --check $O
t 0 HANDOFF-CHECK-OK 'would jump to 0x90909000 \(blob checksum 0x[0-9a-f]{8} id 0x12030001 mem_size 0x3000\)' - -- --check $O
t 0 HANDOFF-CHECK-OK 'blob read back checksum=0x([0-9a-f]{8}) \(header 0x\1\) differing_bytes=0; table verify_bad_words=0' - -- --check $O
t 0 HANDOFF-CHECK-OK 'SHIM EXIT word page w0=0x57443242 w1=0x11110000 w80=0x51320080 loader: kpss \+0x38=0$' - BB2DROID_FAKE_PMEM_REPORT=1 -- --check $O
t 0 HANDOFF-CHECK-OK 'AP watchdog \(read-only\) EN=0x1 STS=0x80000000 BARK=0x18ff38 BITE=0x1b7f24 pet=once' - -- --check $O
# rehearsal: real masked code, comes back, clears nothing
t 0 HANDOFF-DRY-OK 'ENTER handoff rehearsal' "$J|LAST LINE" -- --dry $O
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0' - -- $O --dry
t 0 HANDOFF-DRY-OK "$M.*after=0x6000001f" - -- --dry $O
t 0 HANDOFF-DRY-OK 'crumb=0xdff3ff' - -- --dry $O
t 0 HANDOFF-DRY-OK 'sctlr before=0x10c5787d written_last=0x10c57878 read_while_off=0x10c57878 after=0x10c5787d t1_seen=PARKED' - -- --dry $O
t 0 HANDOFF-DRY-OK 't1 state=DONE result=0\(ok\).*parked_exit=word-changed' - -- --dry $O
t 0 HANDOFF-DRY-OK 'after the cache off/on round trip: blob checksum=0x[0-9a-f]{8} \(same\) table verify_bad_words=0 loader stage words wrong=0$' - -- --dry $O
t 0 HANDOFF-DRY-OK 'rehearsal done: a real run would have jumped to 0x90909000' - -- --dry $O
t 0 HANDOFF-DRY-OK 'SHIM EXIT word page w0=0x57443242 w1=0x11110000 w80=0x51320080 loader: c0=513200c0 c1=513200c1 c2=513200c2 c3=513200c3 c8=513200c8 c9=513200c9 ca=513200ca cc=513200cc ce=513200ce cf=513200cf d0=513200d0 d2=513200d2 kpss \+0x38=1$' - BB2DROID_FAKE_PMEM_REPORT=1 -- --dry $O
t 0 HANDOFF-DRY-OK 'pet=no \(--no-pet\)' - -- --dry $O --no-pet
t 0 HANDOFF-DRY-OK 'kpss \+0x38=0$' - BB2DROID_FAKE_PMEM_REPORT=1 -- --dry $O --no-pet
t 0 HANDOFF-DRY-OK 'masked=0x6000019f' - BB2DROID_FAKE_NOFMASK=1 -- --dry $O
t 0 HANDOFF-DRY-OK 'place using buf [1-9][0-9]*: table pa=0x90c00000 trampoline pa=0x90c04000 slot=0x90c' - BB2DROID_FAKE_PHYS=device -- --dry $O
t 0 HANDOFF-DRY-OK 'blob pa=0x90c05000\.\.0x90c07fff .*placement check: OK' - BB2DROID_FAKE_PHYS=device -- --dry $O
t 0 HANDOFF-DRY-OK 'below the lowest address allowed for the blob' - BB2DROID_FAKE_PHYS=device -- --dry $O
t 0 HANDOFF-DRY-OK 'SHIM anonymous buffers still mapped at exit=1 of' - BB2DROID_FAKE_PHYS=device BB2DROID_FAKE_LIVE_REPORT=1 -- --dry $O
t 0 HANDOFF-DRY-OK 'placement=free-slot' - BB2DROID_FAKE_PHYS=low8 -- --dry $O
t 0 HANDOFF-DRY-OK 'ring pa=0xbfffb000 first word=0xbeefeeee expected=0xbeefeeee' - -- --dry handoff --blob "$work/ow-ring.blob" --pmem-base bfefb000 --park-base bff7b000
t 0 HANDOFF-DRY-OK 'place buf' - -- --dry $O --ballast 64
# the real run: no RESULT line, the model of the section "jumps"
j() {
    local must=$1 must_not=$2 rc problem="" log=${JLOG:-$work/flow-handoff.log}
    shift 2
    local envs=()
    while [[ $1 != -- ]]; do envs+=("$1"); shift; done
    shift
    rm -f "$log"
    env ${envs[@]+"${envs[@]}"} "$bin" -l "$log" "$@" > "$out" 2>&1
    rc=$?
    [[ $rc == 0 ]] || problem+=" rc=$rc"
    ! grep -q '^LOADER RESULT' "$out" || problem+=" has-RESULT"
    grep -Eq "$must" "$out" || problem+=" missing[$must]"
    [[ $must_not == - ]] || ! grep -Eq "$must_not" "$out" || problem+=" unexpected[$must_not]"
    [[ $(grep -c 'LOADER handoff LAST LINE' "$out") == 1 ]] || problem+=" LAST-LINE-count"
    [[ $(grep -n '^LOADER' "$out" | tail -1) == *"handoff LAST LINE"* ]] || problem+=" output-after-LAST-LINE"
    [[ $(tail -1 "$log") == "LOADER handoff LAST LINE"*"nothing comes back after this line"* ]] || problem+=" log-does-not-end-with-LAST-LINE"
    cut_lines "$out" || problem+=" a-line-was-cut(out() holds 399 bytes)"
    if [[ -z $problem ]]; then
        pass=$((pass + 1))
        echo "ok   jump :: ${envs[*]+${envs[*]} }handoff-loader $*"
    else
        fail=$((fail + 1))
        echo "FAIL$problem :: ${envs[*]+${envs[*]} }handoff-loader $*"
        tail -5 "$out"
    fi
}
# x <what> <command...>: one more check on files of the case before (pass/fail counted here)
x() {
    local what=$1
    shift
    if "$@" > "$work/flow-x.txt" 2>&1; then
        pass=$((pass + 1))
        echo "ok   $what"
    else
        fail=$((fail + 1))
        echo "FAIL $what"
        tail -3 "$work/flow-x.txt"
    fi
}
j 'SHIM JUMP pc=0x90909000 cpu=0 sctlr=0x10c57878 cpsr=0x600001df t1=PARKED t0_cmd=4 wdt_rst_written=1$' 'BACK handoff' -- $O
j 'ENTER handoff REAL RUN ttbr0 0x81cc802b -> 0x9090402b ttbcr 1 -> 0 trampoline entry=0x90908000 param=0x90908800 blob=0x90909000; cpu1: trampoline 3=0x90908400 park=0xbff7b000 mode=wfe return=0x909084f0$' - -- $O
j 'LAST LINE blob_pa=0x90909000 checksum=0x[0-9a-f]{8} id=0x12030001 segments=0 entry=0x00000000 ttbr0=0x9090402b ttbcr=0 cpu1_park=0xbff7b000 cpu1_release_word=0xbff7b208 park_mode=wfe: nothing comes back' - -- $O
j 'SHIM JUMP blob id=0x12030001 rt_magic=0x4c443242 rt_words=484c0009,90909000,90904000,90908000,6000001f,10c5787d,[0-9a-f]{8},00000000$' - -- $O
j 'SHIM JUMP word page w0=0x00000000 w1=0x12030001 w2=0x00000000 w80=0x00000000 loader: c0=513200c0 c1=513200c1 c2=513200c2 c3=513200c3 c8=513200c8 c9=513200c9 ca=513200ca cb=513200cb cc=513200cc cd=513200cd ce=513200ce cf=513200cf$' - -- $O
j 'SHIM JUMP kpss writes: \+0x38=1$' - -- $O
j 'SHIM JUMP kpss writes:$' - -- $O --no-pet
j 'SHIM JUMP pc=0x90c05000 cpu=0 .*cpsr=0x6000019f t1=PARKED' - BB2DROID_FAKE_PHYS=device BB2DROID_FAKE_NOFMASK=1 -- $O
j 'SHIM JUMP blob id=0x12030003' - -- handoff --blob "$work/ow-ring.blob" --pmem-base bfefb000 --park-base bff7b000
# the GPU before the jump: read only, bounded, never a reason to stay in BB10
j 'handoff gpu: clock register 0x80ff08a0, running in 0 of [0-9]+ looks, waited ([4-9][0-9]|[1-9][0-9]{2}) ms: it has stopped$' - -- $O
j 'handoff gpu: clock register 0x80ff08a0, running in [1-9][0-9]* of [0-9]+ looks, waited (3[4-9][0-9]|[4-9][0-9]{2}) ms: it has stopped$' - BB2DROID_FAKE_GPU=300 -- $O
j 'handoff gpu: clock register 0x80ff08a5, running in ([0-9]+) of \1 looks, waited (2999|3[0-9]{3}) ms: it does NOT stop, going on' - BB2DROID_FAKE_GPU=always -- $O
j 'handoff gpu: the clock register cannot be mapped, going on without a look$' - BB2DROID_FAKE_GPU=nomap -- $O
t 0 HANDOFF-DRY-OK 'handoff gpu: .* it has stopped$' - -- --dry $O
t 0 HANDOFF-CHECK-OK - 'handoff gpu:' BB2DROID_FAKE_GPU=always -- --check $O
# refusals: nothing masked, nothing written to the word page or the watchdog
W='SHIM EXIT word page w0=0x57443242 w1=0x11110000 w80=0x51320080 loader: kpss \+0x38=0$'
R=BB2DROID_FAKE_PMEM_REPORT=1
t 1 USAGE - 'prepare|ENTER' -- handoff --blob "$B"
t 1 USAGE - 'prepare|ENTER' -- handoff --pmem-base bfefb000
t 1 USAGE - 'prepare|ENTER' -- handoff
t 1 USAGE - 'prepare|ENTER' -- handoff --blob "$B" --pmem-base bfefb000
t 1 USAGE - 'prepare|ENTER' -- handoff --blob "$B" --pmem-base bfefb000 --park-base 0xzz
t 1 USAGE - 'prepare|ENTER' -- $O --park sleep
t 1 USAGE - 'prepare|ENTER' -- $O --park
t 1 USAGE - 'prepare|ENTER' -- mmucycle --park-base bff7b000
t 1 USAGE - 'prepare|ENTER' -- mmucycle --park poll
t 1 USAGE - 'prepare|ENTER' -- --dry --check $O
t 1 USAGE - 'prepare|ENTER' -- $O extra
t 1 USAGE - 'prepare|ENTER' -- $O --notimer
t 1 USAGE - 'prepare|ENTER' -- $O --solo
t 1 USAGE - 'prepare|ENTER' -- $O --stage 5
t 1 USAGE - 'prepare|ENTER' -- handoff --blob "$B" --pmem-base 0xzz --park-base bff7b000
t 1 USAGE - 'prepare|ENTER' -- mmucycle --blob "$B"
t 1 USAGE - 'prepare|ENTER' -- mmucycle --pmem-base bfefb000
t 1 USAGE - 'prepare|ENTER' -- ttbr 0 --check
t 1 USAGE - 'prepare|ENTER' -- rally 10 --no-pet
t 2 BLOB-READ-FAILED 'cannot open' "prepare|$E" $R -- handoff --blob "$work/no-such.blob" --pmem-base bfefb000 --park-base bff7b000
t 2 BLOB-READ-FAILED 'is longer than 0x40000 bytes' "prepare|$E" -- handoff --blob "$work/ow-long.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-HEADER 'header check: CHECKSUM' "prepare|$E|map-r" -- handoff --blob "$work/ow-flipped.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-HEADER "$W" - $R -- handoff --blob "$work/ow-flipped.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-HEADER 'header check: LENGTH' "prepare|$E" -- handoff --blob "$work/ow-short.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-HEADER 'header check: CHECKSUM' "prepare|$E" -- handoff --blob "$root/bb10/payload/out/payload.bin" --pmem-base bfefb000 --park-base bff7b000
# A file that is no blob at all: the start of this test's own executable (the whole of it can be larger than a blob may be).
head -c 4096 "$bin" > "$work/not-a-blob.bin"
t 3 REFUSED-BLOB-HEADER 'header check: (MAGIC|LENGTH)' "prepare|$E" -- handoff --blob "$work/not-a-blob.bin" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-PMEM-NOT-RESERVED 'has no "bb2droid_trace" entry in this boot: run `pmem-object reserve bb2droid_trace 80000`' "prepare|$E|map-rw" BB2DROID_FAKE_PMEM=none -- $O
t 3 REFUSED-PMEM-NOT-RESERVED 'has a damaged "bb2droid_trace" entry' "prepare|$E|map-rw" BB2DROID_FAKE_PMEM=badsum -- $O
t 3 REFUSED-PMEM-MOVED 'pa=0xbfdfb000 size=0x80000 .*--pmem-base=0xbfefb000' "prepare|$E|map-rw" BB2DROID_FAKE_PMEM=moved -- $O
t 3 REFUSED-PMEM-MOVED 'the object is not where --pmem-base says' "prepare|$E|map-rw" -- handoff --blob "$B" --pmem-base bfefc000 --park-base bff7b000
t 3 REFUSED-PMEM-MOVED - "prepare|$E|map-rw" -- --dry handoff --blob "$B" --pmem-base bfefc000 --park-base bff7b000
t 3 REFUSED-BLOB-CHANNELS 'channel check: PMEM-OBJECT' "prepare|$E|map-rw" BB2DROID_FAKE_PMEM=moved -- handoff --blob "$B" --pmem-base bfdfb000 --park-base bff7b000
t 3 REFUSED-BLOB-CHANNELS 'channel check: WORD-PAGE' "prepare|$E|map-rw" -- handoff --blob "$work/ow-otherbase.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-CHANNELS "$W" - $R -- handoff --blob "$work/ow-otherbase.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-RING-MAGIC 'first word=0x00000000 expected=0xbeefeeee' "prepare|$E|map-rw" BB2DROID_FAKE_RING=bad -- handoff --blob "$work/ow-ring.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-TTBCR 'TTBCR is not 1' "$E|map-rw" BB2DROID_FAKE_TTBCR=0 -- $O
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'no usable identity slot' "$E|map-rw" BB2DROID_FAKE_SLOT=allconflict -- $O
t 3 REFUSED-NO-FREE-IDENTITY-SLOT "$W" - $R BB2DROID_FAKE_PHYS=exhausted -- $O
t 3 REFUSED-NO-FREE-IDENTITY-SLOT 'SHIM anonymous buffers still mapped at exit=0 of' "$E|map-rw" BB2DROID_FAKE_PHYS=exhausted BB2DROID_FAKE_LIVE_REPORT=1 -- $O
j 'SHIM JUMP pc=0x91005000 cpu=0' - BB2DROID_FAKE_PHYS=fragmented -- $O
t 3 REFUSED-ATTRIBUTES 'no normal-memory region' "$E|map-rw" BB2DROID_FAKE_PRRR=0 -- $O
t 2 WORD-PAGE-MAP-FAILED 'map-rw pa=0xbfefb000 failed errno=' "$E" BB2DROID_FAKE_RWFAIL=1 -- $O
t 2 KPSS-MAP-FAILED 'map-rw pa=0x0208a000 failed' "$E" BB2DROID_FAKE_RWFAIL=1 -- handoff --blob "$work/ow-nowords.blob" --pmem-base bfefb000 --park-base bff7b000
t 2 PREPARE-FAILED 'no SYS mode' "$E|map-rw" BB2DROID_FAKE_NOPRIV=1 -- $O
t 2 PREPARE-FAILED 'mlockall failed' "$E|map-rw" BB2DROID_FAKE_NOMLOCK=1 -- $O
t 3 CPU1-UNAVAILABLE 't1 not READY' "$E|$J|LAST LINE" BB2DROID_FAKE_CPU1_OFFLINE=1 -- $O
t 3 CPU1-UNAVAILABLE 'loader: c0=513200c0 c1=513200c1 kpss \+0x38=0$' - $R BB2DROID_FAKE_CPU1_OFFLINE=1 -- --dry $O
t 3 CPU1-UNAVAILABLE 't1 not READY' "$E|$J|LAST LINE" BB2DROID_FAKE_CPU1_STUCK0=1 -- $O
# T0 backs out before the point of no return: both threads return, the log is reopened
rm -f "$work/flow-handoff.log"
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'BACK handoff REAL RUN: it backed out before the point of no return rc=2\(t1-not-parked\)' "$J" BB2DROID_FAKE_T1_SLOW=1 -- -l "$work/flow-handoff.log" $O
if grep -q '^LOADER RESULT rc=3 HANDOFF-ABORTED-CPU1-NOT-PARKED$' "$work/flow-handoff.log" &&
    [[ $(grep -c 'LAST LINE' "$work/flow-handoff.log") == 1 ]]; then
    pass=$((pass + 1)); echo "ok   the log was reopened after the backed-out real run"
else
    fail=$((fail + 1)); echo "FAIL the log of the backed-out real run has no RESULT line"
fi
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'loader: c0=513200c0 c1=513200c1 c2=513200c2 c3=513200c3 c8=513200c8 d1=513200d1 kpss \+0x38=1$' "$J" $R BB2DROID_FAKE_T1_SLOW=1 -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 't1 state=DONE' "$J" BB2DROID_FAKE_T1_SLOW=1 -- --dry $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'cpsr before=0x6000001f masked=0x600001df end=0x600001df after=0x6000001f' "$J" BB2DROID_FAKE_T1_SLOW=1 -- $O
# the same back-out as a phone showed it once: T1 was READY, then did not run while T0 polled and saw only ABORT.
# The lines say so: the heartbeat, T1's thread status, the poll's length, and no word that was never written
A=BB2DROID_FAKE_T1_AWAY=1
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 't1 state=ABORTED result=6\(t1-aborted\)' "$J" $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 't1 heartbeat \(turns left of its wait for GO, of [1-9][0-9]*\): [1-9][0-9]* when T0 had masked, [1-9][0-9]* when T0.s poll ended, [1-9][0-9]* when T1 saw a command: T1 did NOT RUN one turn while T0 polled' 'T1 was running' $A -- $O
x "the heartbeat did not move while T0 polled, and T1's wait ended one turn after it" awk '/t1 heartbeat/ { for (i = 1; i <= NF; i++) if ($i == "when") n[++k] = $(i - 1); ok = (k == 3 && n[1] == n[2] && n[3] == n[2] - 1) } END { exit ok ? 0 : 1 }' "$out"
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'handoff t1 right after the section: state word=(READY|ABORTED); thread tid=[0-9]+ state=2\(READY\) priority=10 real_priority=10 policy=RR last_cpu=1$' 'NOT T1' $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'handoff rally t1_seen=READY poll turns used=([1-9][0-9]*) of [1-9][0-9]* \([1-9][0-9]* us by the calibration\) timer ticks=[1-9][0-9]* \([1-9][0-9]* us, wraps counted' 'COUNT JUMPED' $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'NOTE T0 left before the table switch \(crumb=0x80003\)' 't0 saw t1=IDLE|t0 saw state=0x00000000' $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'cpu1 stub: T0 did not send CPU1 there \(it backed out before CMD_PARK\); park page now state=0x00000000\(none\) looks=0 release=0x00000000 taken=0x00000000$' - $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'time timer=DGT period=[0-9]+ start=0x[0-9a-f]{8} rally=0x00000000 end=0x[0-9a-f]*[1-9a-f][0-9a-f]* ' - $A -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'timer ticks=0 \(0 us, no timer\)' - $A BB2DROID_FAKE_TIMER=dead -- $O
t 0 HANDOFF-DRY-OK 'handoff rally t1_seen=PARKED poll turns used=[0-9]+ of [1-9][0-9]* ' 't1 heartbeat|right after the section|NOTE T0 left' -- --dry $O
# --- scheduling: printed always, changed only with --prio
t 0 HANDOFF-CHECK-OK 'prepare sched policy=RR priority=10 \(read error=0\): what the loader was started with$' 'SHIM sched' -- --check $O
t 0 HANDOFF-DRY-OK 'sched t1 policy=RR priority=10 \(read error=0\), left as it is \(no --prio\)$' 'SHIM sched|back to policy' -- --dry $O
t 0 HANDOFF-DRY-OK 'sched t0 policy=RR priority=10 \(read error=0\), left as it is \(no --prio\)$' 'SHIM sched|back to policy' -- --dry $O
t 0 RALLY-OK 'sched t1 policy=RR priority=10 \(read error=0\), left as it is \(no --prio\)$' 'SHIM sched' -- rally 10
t 0 HANDOFF-DRY-OK 'sched t1 policy=RR priority=10 before; --prio 20: now FIFO at that level until the section returns \(error=0\)$' - -- --dry $O --prio 20
t 0 HANDOFF-DRY-OK 'sched t0 policy=RR priority=10 before; --prio 20: now FIFO at that level until the section returns \(error=0\)$' - -- --dry $O --prio 20
t 0 HANDOFF-DRY-OK 'sched t0 back to policy=RR priority=10 \(error=0\)$' - -- --dry $O --prio 20
t 0 HANDOFF-DRY-OK 'sched t1 back to policy=RR priority=10 \(error=0\)$' - -- --dry $O --prio 20
x "--prio: each thread is raised once and put back once, T1 first" awk '/^SHIM sched/ { s = s $3 ":" $4 ":" $5 " " } END { exit (s == "cpu=1:policy=FIFO:priority=20 cpu=0:policy=FIFO:priority=20 cpu=0:policy=RR:priority=10 cpu=1:policy=RR:priority=10 " || s == "cpu=1:policy=FIFO:priority=20 cpu=0:policy=FIFO:priority=20 cpu=1:policy=RR:priority=10 cpu=0:policy=RR:priority=10 ") ? 0 : 1 }' "$out"
t 0 HANDOFF-DRY-OK 'sched t0 policy=RR priority=10 before; --prio 11: WARNING the change failed, the thread runs as before \(error=1\)$' 'SHIM sched|back to policy' BB2DROID_FAKE_SCHED=eperm -- --dry $O --prio 11
t 0 HANDOFF-DRY-OK 'sched t0 policy=\? priority=0 \(read error=3\), left as it is: it could not be read, so --prio was not applied$' 'SHIM sched|back to policy' BB2DROID_FAKE_SCHED=noget -- --dry $O --prio 20
j 'sched t0 policy=RR priority=10 before; --prio 20: now FIFO at that level until the section returns' 'back to policy' -- $O --prio 20
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'thread tid=[0-9]+ state=2\(READY\) priority=20 real_priority=20 policy=FIFO last_cpu=1$' "$J" $A -- $O --prio 20
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'sched t0 back to policy=RR priority=10 \(error=0\)$' "$J" $A -- $O --prio 20
t 3 HANDOFF-ABORTED-CPU1-NOT-PARKED 'sched t1 back to policy=RR priority=10 \(error=0\)$' "$J" $A -- $O --prio 20
t 1 USAGE - 'prepare|ENTER' -- $O --prio 10
t 1 USAGE - 'prepare|ENTER' -- $O --prio 21
t 1 USAGE - 'prepare|ENTER' -- $O --prio
t 1 USAGE - 'prepare|ENTER' -- rally 10 --prio 20
t 1 USAGE - 'prepare|ENTER' -- mmucycle --stage 5 --prio 20
# --- CPU1's park stub: the bb2droid_park object, the stub page, the round trip, the back-outs
P='SHIM EXIT park page first_word=0x0badc0de magic=0x00000000 state=0x4b500001 release=0x00000000 looks=0 taken=0x00000000'
t 0 HANDOFF-CHECK-OK 'preservedmem object bb2droid_park pa=0xbff7b000 size=0x1000 .*--park-base=0xbff7b000' - -- --check $O
t 0 HANDOFF-CHECK-OK 'park page pa=0xbff7b000 \(stub 212 bytes, words from \+0x200, release word pa=0xbff7b208\) mode=wfe against .* 0 destinations: OK$' - -- --check $O
t 0 HANDOFF-CHECK-OK 'park page before: magic=0x00000000 state=0x4b500001\(PARKED\) release=0x00000000' 'park page written' -- --check $O
t 0 HANDOFF-CHECK-OK 'CPU1 would park first: TTBR0 0x9090402b TTBCR 0 .*, trampoline 3 pa=0x90908400, SCTLR.M=0 C=0, stub pa=0xbff7b000 mode=wfe, release word pa=0xbff7b208 .*releases it to pa=0x909084f0\)$' - -- --check $O
t 0 HANDOFF-CHECK-OK "$P" - $R -- --check $O
t 0 HANDOFF-CHECK-OK 'stub pa=0xbff7b000 mode=poll,' - -- --check $O --park poll
t 0 HANDOFF-DRY-OK 'park page written: stub 212 bytes first_word=0xee110f10 mode=wfe delay=[1-9][0-9]* cap=0 release=0 read back wrong_words=0$' - -- --dry $O
t 0 HANDOFF-DRY-OK 'cpu1 stub: t0 saw state=0x4b500001\(PARKED\) wait_left=[1-9][0-9]* of [1-9][0-9]*; park page now state=0x4b500002\(RELEASED\) looks=1 release=0x909084f0 taken=0x909084f0 sctlr_in_stub=0x10c57878 mpidr=0x80000001; t0 saw t1=BACK after the release, wait_left=[1-9]' 'DID NOT COME BACK' -- --dry $O
t 0 HANDOFF-DRY-OK 'cpu1 path: ttbr0 seen=0x81cc802b after=0x81cc802b ttbcr seen=0x1 after=0x1 sctlr before=0x10c5787d after=0x10c5787d ident_read=0xe3888002 crumb=0x1f$' - -- --dry $O
t 0 HANDOFF-DRY-OK 'cpu1 stub looks=1 in mode=wfe ' - -- --dry $O --park wfe
t 0 HANDOFF-DRY-OK 'rehearsal done: a real run would have jumped to 0x90909000 with CPU1 left in the stub at 0xbff7b000$' - -- --dry $O
t 0 HANDOFF-DRY-OK 'SHIM EXIT park page first_word=0xee110f10 magic=0x4b303251 state=0x4b500002 release=0x909084f0 looks=1 taken=0x909084f0 mode=0 cap=0$' - $R -- --dry $O
t 0 HANDOFF-DRY-OK 'park page written: .* mode=poll delay=[1-9][0-9]* cap=3000 release=0 read back wrong_words=0$' - -- --dry $O --park poll
t 0 HANDOFF-DRY-OK 'cpu1 stub looks=[1-9][0-9]* in mode=poll ' - -- --dry $O --park poll
t 0 HANDOFF-DRY-OK 'ENTER handoff rehearsal .*; cpu1: trampoline 3=0x90908400 park=0xbff7b000 mode=poll return=0x909084f0$' - -- --park poll --dry $O
t 0 HANDOFF-DRY-OK 'park page pa=0xbff7b000 .* 2 destinations: OK$' - -- --dry $(s ok)
j 'SHIM JUMP cpu1 stub pa=0xbff7b000 state=PARKED sctlr=0x10c57878 mpidr=0x80000001 release=0x00000000 mode=wfe cap=0 rehearsal_flag=0$' 'MODEL FAULT' -- $O
j 'SHIM JUMP cpu1 stub pa=0xbff7b000 state=PARKED .* release=0x00000000 mode=poll cap=0 rehearsal_flag=0$' 'MODEL FAULT' -- $O --park poll
j 'LAST LINE .* cpu1_release_word=0xbff7b208 park_mode=poll: nothing comes back' - -- $O --park poll
j 'park page written: .* mode=wfe delay=[1-9][0-9]* cap=0 release=0 read back wrong_words=0$' - -- $O
t 3 REFUSED-PARK-NOT-RESERVED 'has no "bb2droid_park" entry in this boot: run `pmem-object reserve bb2droid_park 1000` first and give the address it prints as --park-base' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=none -- $O
t 3 REFUSED-PARK-NOT-RESERVED 'has a damaged "bb2droid_park" entry' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=badsum -- --dry $O
t 3 REFUSED-PARK-MOVED 'bb2droid_park pa=0xbff7c000 size=0x1000 .*--park-base=0xbff7b000' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=moved -- $O
t 3 REFUSED-PARK-MOVED 'the object is not where --park-base says$' "prepare|$E|map-rw" -- handoff --blob "$B" --pmem-base bfefb000 --park-base bff7c000
t 3 REFUSED-PARK-PLACEMENT 'bb2droid_park pa=0xbff7b000 size=0x800 ' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=small -- $O
t 3 REFUSED-PARK-PLACEMENT 'park page pa=0xbff7b000 .*: PARK-PAGE$' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=small -- --check $O
t 3 REFUSED-PARK-PLACEMENT 'park page pa=0xbfe00000 .*: PARK-PAGE$' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=outside -- handoff --blob "$B" --pmem-base bfefb000 --park-base bfe00000
t 3 REFUSED-PARK-PLACEMENT 'park page pa=0xbfefe000 .*: PARK-PAGE$' "prepare|$E|map-rw" BB2DROID_FAKE_PARK=onobject -- handoff --blob "$B" --pmem-base bfefb000 --park-base bfefe000
t 3 REFUSED-PARK-PLACEMENT "$W" - $R BB2DROID_FAKE_PARK=small -- $O
t 3 REFUSED-PARK-PLACEMENT "$P" - $R BB2DROID_FAKE_PARK=small -- $O
t 3 REFUSED-PARK-NOT-RESERVED "$P" - $R BB2DROID_FAKE_PARK=none -- --dry $O
t 2 PARK-PAGE-MAP-FAILED 'map-rw pa=0xbff7b000 failed errno=' "$E" BB2DROID_FAKE_RWFAIL=park -- $O
t 2 PARK-PAGE-MAP-FAILED "$W" - $R BB2DROID_FAKE_RWFAIL=park -- --dry $O
t 0 HANDOFF-CHECK-OK 'park page 0xbff7b000\.\.0xbff7bfff against the 1 memory banks of the ATAG list: OK \(in none: the kernel does not map it\)$' - -- --check $(s ok)
t 0 HANDOFF-DRY-OK 'park page 0xbff7b000\.\.0xbff7bfff against the 2 memory banks of the ATAG list: OK ' - -- --dry $(s twobanks)
t 3 REFUSED-PARK-IN-LINUX-MEMORY 'against the 1 memory banks of the ATAG list: PARK-IN-LINUX-MEMORY$' "$E|$J|map-rw|LAST LINE" -- $(s membank)
t 3 REFUSED-PARK-IN-LINUX-MEMORY 'against the 0 memory banks of the ATAG list: ATAG-LIST$' "$E|$J|map-rw|LAST LINE" -- --dry $(s nomem)
t 3 REFUSED-PARK-IN-LINUX-MEMORY "$P" - $R -- $(s membank)
# CPU1 does not show up in the stub: T0 backs out before COMMIT (real run too), CPU1 returns late
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'BACK handoff REAL RUN: it backed out before the point of no return rc=7\(cpu1-not-in-stub\)' "$J" BB2DROID_FAKE_T1_NOSTUB=1 -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 't1 state=DONE result=0\(ok\)' "$J" BB2DROID_FAKE_T1_NOSTUB=1 -- --dry $O
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'loader: c0=513200c0 c1=513200c1 c2=513200c2 c3=513200c3 c8=513200c8 c9=513200c9 ca=513200ca d1=513200d1 kpss \+0x38=1$' "$J" $R BB2DROID_FAKE_T1_NOSTUB=1 -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'cpsr before=0x6000001f masked=0x600001df end=0x600001df after=0x6000001f' "$J" BB2DROID_FAKE_T1_NOSTUB=1 -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 't1 state=BADTT result=3\(ttbr0-changed\)' "$J|DID NOT COME BACK" BB2DROID_FAKE_T1_BADTT=1 -- $O
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'cpu1 path: ttbr0 seen=0x81ccc02b after=0x00000000 ' "$J" BB2DROID_FAKE_T1_BADTT=1 -- --dry $O
# CPU1 does not come back from the stub in a rehearsal: reported, with the way out for the person
t 4 HANDOFF-CPU1-LOST 'BACK handoff rehearsal rc=8\(cpu1-not-back\)' "$J" BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
t 4 HANDOFF-CPU1-LOST 'CPU1 DID NOT COME BACK from the park path \(rc=cpu1-not-back\): t1 is not joined\. .*hold the power key for 15 seconds, then read the park page \(pmem-object read pa:bff7b000:1000 200 40\)' - BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
t 4 HANDOFF-CPU1-LOST 't1 still PARKED after 4000 ms \(not joined\)' - BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
t 4 HANDOFF-CPU1-LOST 'park page now state=0x4b500001\(PARKED\) looks=0 release=0x909084f0 taken=0x00000000 .*; t0 saw t1=PARKED after the release, wait_left=0 of' - BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
t 4 HANDOFF-CPU1-LOST 'loader: c0=513200c0 c1=513200c1 c2=513200c2 c3=513200c3 c8=513200c8 c9=513200c9 ca=513200ca cc=513200cc ce=513200ce cf=513200cf d1=513200d1 kpss' - $R BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
# CPU1 lost on the way to the stub (no marker, never back): the same verdict as lost in the stub, real run included
t 4 HANDOFF-CPU1-LOST 'CPU1 DID NOT COME BACK from the park path \(rc=cpu1-not-in-stub\): t1 is not joined' "$J" BB2DROID_FAKE_T1_NOSTUB=1 BB2DROID_FAKE_T1_NOBACK=1 -- $O
t 4 HANDOFF-CPU1-LOST 't1 still PARKED after 4000 ms \(not joined\)' 'came back LATE' BB2DROID_FAKE_T1_NOSTUB=1 BB2DROID_FAKE_T1_NOBACK=1 -- --dry $O
# the table copy in handoff: repeated after a mismatch on every path
t 0 HANDOFF-CHECK-OK 'handoff table first verification .*: differing_words=8$' - BB2DROID_FAKE_TABLE_FLIP=1 -- --check $O
t 0 HANDOFF-CHECK-OK 'table verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 -- --check $O
t 0 HANDOFF-CHECK-OK 'table verify_bad_words=0 table_retries=0$' 'table diff' -- --check $O
t 0 HANDOFF-DRY-OK 'table verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 -- --dry $O
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0\(ok\) \(table copy right before the section: tries=1\)$' - BB2DROID_FAKE_TABLE_FLIP=1 -- --dry $O
j 'table verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 -- $O

# --- handoff with relocation segments. hosttest/mkfake.py writes the bundles: a
# 1 KiB "zImage" with the Q20 breadcrumb block and a real ATAG list, made into blobs by make-payload.py
# (--preset kernel) and into bundles by pack-bundle.py; the damaged ones are patched copies.
python3 -I "$src/pack-bundle.py" selftest || { fail=$((fail + 1)); echo "FAIL pack-bundle.py selftest"; }
S=$(s ok)
K='SHIM EXIT kernel breadcrumb page nonzero_words'
# normal: check, rehearsal, real run
t 0 HANDOFF-CHECK-OK 'length=0x1fec blob part=0x1b80 header check: OK$' "$E|$J" -- --check $S
t 0 HANDOFF-CHECK-OK 'segments=2 entry=0x92000000 r0=0x0 r1=4960 r2=0x90000100 segment table check: OK$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'segment 0 destination=0x92000000\.\.0x92000400 len=0x401 source pa=0x9090c000 va=0x[0-9a-f]+ \(runtime \+0x184\) read back checksum=0x([0-9a-f]{8}) \(header 0x\1\)$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'segment 1 destination=0x90000100\.\.0x9000[0-9a-f]{4} len=0x[0-9a-f]+ source pa=0x9090d000 va=0x[0-9a-f]+ \(runtime \+0x188\) read back checksum=0x([0-9a-f]{8}) \(header 0x\1\)$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'own memory 0x90904000\.\.0x9090dfff \(table, trampoline page, blob, 2 segment sources\) against the destinations and the traces: OK$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'linux zImage=segment 0 \(rc 0\) breadcrumb page=0xbfefc000 want object\+0x1000=0xbfefc000; atags=segment 1 \(rc 0\) q20_ramcon=0x40000@0xbff3b000 want object\+0x40000=0xbff3b000 within object size 0x80000: OK$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'map-rw pa=0xbfefc000 len=0x1000' - -- --check $S
t 0 HANDOFF-CHECK-OK 'kernel breadcrumb page pa=0xbfefc000 before: 42303251 00000007 00000000 00000000' - BB2DROID_FAKE_KERNEL_PAGE=stale -- --check $S
t 0 HANDOFF-CHECK-OK "$K=3\$" - $R BB2DROID_FAKE_KERNEL_PAGE=stale -- --check $S
t 0 HANDOFF-CHECK-OK 'would jump to 0x90909000 .*; the payload then copies 2 segments and enters 0x92000000$' - -- --check $S
t 0 HANDOFF-CHECK-OK 'q20_ramcon=0x40000@0xbff3b000 .*: OK$' - -- --check $(s ramconk)
t 0 HANDOFF-DRY-OK 'BACK handoff rehearsal rc=0' "$J|LAST LINE" -- --dry $S
t 0 HANDOFF-DRY-OK 'after the round trip: segment sources with a changed checksum=0 of 2; no destination was written' - -- --dry $S
t 0 HANDOFF-DRY-OK "$K=3\$" - $R BB2DROID_FAKE_KERNEL_PAGE=stale -- --dry $S
t 0 HANDOFF-DRY-OK 'place using buf [1-9][0-9]*: table pa=0x90c00000 .*slot=0x90c' - BB2DROID_FAKE_PHYS=device -- --dry $S
j 'SHIM JUMP segments=2 entry=0x92000000 r1=4960 r2=0x90000100 kernel_page_nonzero_words=0 src0=0x9090c000->0x92000000\+0x401 src1=0x9090d000->0x90000100\+0x[0-9a-f]+$' 'BACK handoff|MODEL FAULT' -- $S
j 'SHIM JUMP segments=2 .*kernel_page_nonzero_words=0 ' 'MODEL FAULT' BB2DROID_FAKE_KERNEL_PAGE=stale -- $S
j 'LAST LINE blob_pa=0x90909000 checksum=0x[0-9a-f]{8} id=0x12030801 segments=2 entry=0x92000000 ttbr0=0x9090402b ttbcr=0 cpu1_park=0xbff7b000 cpu1_release_word=0xbff7b208 park_mode=wfe: nothing comes back' - -- $S
j 'SHIM JUMP pc=0x90c05000 cpu=0 ' 'MODEL FAULT' BB2DROID_FAKE_PHYS=device -- $S
j 'SHIM JUMP segments=2 .* src0=0x90c08000->0x92000000\+0x401 src1=0x90c09000->' 'MODEL FAULT' BB2DROID_FAKE_PHYS=device -- $S
# overlap: our own memory on a destination is avoided by taking the next buffer; destinations on
# each other or on the trace object are refused
t 0 HANDOFF-CHECK-OK 'place buf 0 .*: the bytes needed would lie on a segment destination \(holding it, trying the next\)$' - -- --check $(s own)
t 0 HANDOFF-CHECK-OK 'own memory 0x90914000\.\.0x9091dfff .*: OK$' - -- --check $(s own)
j 'SHIM JUMP segments=2 entry=0x9090a000 .* src0=0x9091c000->0x9090a000\+0x401 ' 'MODEL FAULT' -- $(s own)
t 3 REFUSED-BLOB-SEGMENTS 'segment table check: SEGMENT-OVERLAP$' "prepare|$E|map-rw" -- $(s dstdst)
t 3 REFUSED-BLOB-SEGMENTS 'segment table check: SEGMENT-DESTINATION$' "prepare|$E|map-rw" -- $(s onobject)
t 3 REFUSED-BLOB-SEGMENTS 'segment table check: ENTRY$' "prepare|$E|map-rw" -- $(s entry)
t 3 REFUSED-BLOB-SEGMENTS 'segments=0 entry=0x92000000 .*segment table check: ENTRY$' "prepare|$E|map-rw" -- handoff --blob "$work/ow-seg-entryonly.blob" --pmem-base bfefb000 --park-base bff7b000
t 3 REFUSED-BLOB-HEADER 'header check: SEGMENTS$' "prepare|$E|map-r" -- $(s nine)
t 3 REFUSED-BLOB-SEGMENTS "$W" - $R -- --dry $(s dstdst)
# address mismatch: the kernel or its command line points at another object than --pmem-base
t 3 REFUSED-KERNEL-ADDRESSES 'breadcrumb page=0xbfefd000 want object\+0x1000=0xbfefc000; .*: BREADCRUMB-ADDRESS$' "$E|$J|map-rw|LAST LINE" -- $(s crumb)
t 3 REFUSED-KERNEL-ADDRESSES 'zImage=segment 0 \(rc -4\) .*: NOT-A-Q20-ZIMAGE$' "$E|$J|map-rw" -- $(s crumbhalf)
t 3 REFUSED-KERNEL-ADDRESSES 'zImage=segment 0 \(rc -1\) .*: NOT-A-Q20-ZIMAGE$' "$E|$J|map-rw" -- --dry $(s nozimage)
t 3 REFUSED-KERNEL-ADDRESSES 'q20_ramcon=0x40000@0xbff3c000 want object\+0x40000=0xbff3b000 .*: RAMCON-ADDRESS$' "$E|$J|map-rw|LAST LINE" -- $(s ramcon)
t 3 REFUSED-KERNEL-ADDRESSES 'q20_ramcon=0x80000@0xbff3b000 .*: RAMCON-ADDRESS$' "$E|$J|map-rw" -- $(s ramconbig)
t 3 REFUSED-KERNEL-ADDRESSES 'q20_ramcon=0x40000@0xbff00000 .*: RAMCON-ADDRESS$' "$E|$J|map-rw" -- $(s ramconlast)
t 3 REFUSED-KERNEL-ADDRESSES 'atags=segment 1 \(rc -4\) .*: RAMCON-ADDRESS$' "$E|$J|map-rw" -- $(s ramconoff)
t 3 REFUSED-KERNEL-ADDRESSES 'atags=segment 1 \(rc -3\) .*: RAMCON-ADDRESS$' "$E|$J|map-rw" -- $(s noramcon)
t 3 REFUSED-KERNEL-ADDRESSES 'atags=segment 1 \(rc -1\) .*: ATAG-LIST$' "$E|$J|map-rw" -- $(s noatags)
t 3 REFUSED-KERNEL-ADDRESSES 'atags=segment -1 \(rc -1\) .*: ATAG-LIST$' "$E|$J|map-rw" -- $(s r2)
t 3 REFUSED-KERNEL-ADDRESSES "$W" - $R -- $(s crumb)
t 3 REFUSED-PMEM-MOVED 'the object is not where --pmem-base says' "prepare|$E|map-rw" BB2DROID_FAKE_PMEM=moved -- $S
# checksum damage and wrong lengths
t 3 REFUSED-SEGMENT-CHECKSUM 'segment 0 .* read back checksum=0x[0-9a-f]{8} \(header 0x[0-9a-f]{8}\) MISMATCH$' "$E|$J|map-rw|LAST LINE" -- $(s sum)
t 3 REFUSED-SEGMENT-CHECKSUM 'segment 1 .* MISMATCH$' "$E|$J|map-rw" -- --dry $(s sum2)
t 3 REFUSED-SEGMENT-CHECKSUM "$W" - $R -- $(s sum)
t 3 REFUSED-BLOB-HEADER 'length=0x1fe8 blob part=0x1b80 header check: BUNDLE-LENGTH$' "prepare|$E|map-r" -- $(s short)
t 3 REFUSED-BLOB-HEADER 'header check: BUNDLE-LENGTH$' "prepare|$E|map-r" -- $(s long)
t 3 REFUSED-BLOB-HEADER 'header check: BUNDLE-LENGTH$' "prepare|$E|map-r" -- $(s nodata)
t 3 REFUSED-BLOB-HEADER 'header check: CHECKSUM$' "prepare|$E|map-r" -- $(s hdr)
t 2 KERNEL-PAGE-MAP-FAILED 'map-rw pa=0xbfefc000 failed' "$E" BB2DROID_FAKE_RWFAIL=kernel -- $S
t 0 HANDOFF-DRY-OK 'table verify_bad_words=0 table_retries=1$' - BB2DROID_FAKE_TABLE_FLIP=1 -- --dry $S

# --- the TrustZone pet. Blobs: make-payload.py presets
# one pet and eight pets; state files: mkfake.py in the format of `tzwdt-state export`, made-up
# tokens. The shim plays bide (/proc/1957923/as, counter 0x1a4 at 0x0806af74), the stock buffer
# page 0x81ed0000 and a clock that starts at 1000 s; the files say the next stock pet is at 1450 s.
# Paths relative to the work folder: the tool's first line repeats every argument, and with two more
# absolute paths of the host it would pass the 399 bytes of out() (on the device the paths are short).
cd "$work" || exit 1
JLOG=flow-handoff.log
PET1="handoff --blob ow-hold-tzpet.blob --pmem-base bfefb000 --park-base bff7b000"
PET8="handoff --blob ow-hold-tzpet-long.blob --pmem-base bfefb000 --park-base bff7b000"
tv() { echo "handoff --blob ow-hold-tzpet-$1.blob --pmem-base bfefb000 --park-base bff7b000"; }
bs() { echo "--tzwdt-state bide-$1.txt"; }
C=BB2DROID_FAKE_MONO_BASE=1000000000000
D=BB2DROID_FAKE_TZ_DUMP=$work/tz-dump.bin
K='[0-9a-f]{20}'       # no line may carry more of a token than its first eight bytes
LEFT='4[45][0-9]{4}'   # 450 s minus what the run took
# the line after the "tz last look" line is the ENTER line (lines of the tool only)
last_look_then_enter() {
    [[ $(grep '^LOADER' "$out" | grep -A1 'handoff tz last look' | tail -1) == "LOADER ENTER handoff"* ]]
}
tzcmp() { python3 -I "$here/mkfake.py" tzcmp "$root/bb10/payload/make-payload.py" "$@"; }
cc -std=c11 -O1 -I "$profile" -o "$work/tabletest-flow" "$here/tabletest.c" || { echo "flow: tabletest.c did not build"; exit 1; }
# the pure functions against the reference: parse + table by tabletest, table by make_tz_table()
x "tabletest tztab == make_tz_table() (16 tokens)" bash -c "'$work/tabletest-flow' tztab '$work/bide-ok.txt' 449123 1a4 37 '$work/tz-dump.bin' && python3 -I '$here/mkfake.py' tzcmp '$root/bb10/payload/make-payload.py' '$work/bide-ok.txt' '$work/tz-dump.bin'"
x "tabletest tztab == make_tz_table() (30 in the file, 24 in the table)" bash -c "'$work/tabletest-flow' tztab '$work/bide-30.txt' 1 1a4 2 '$work/tz-dump.bin' && python3 -I '$here/mkfake.py' tzcmp '$root/bb10/payload/make-payload.py' '$work/bide-30.txt' '$work/tz-dump.bin' 24"
rm -f "$work/tz-dump.bin"
# --check: every check and the table, one look at the counter, nothing masked
t 0 HANDOFF-CHECK-OK 'TrustZone pet blob \(header version 2, F_TZ_PET\): pets=1 smc_limit=4096 buffer window=0x81cc5000\.\.0x86432fff deny_ranges=6 table room=0x1d30 header check: OK$' "$E|$J|$K" $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide state file=.*bide-ok.txt bytes=[0-9]+ parse: OK$' "$K" $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide state: pid=1957923 counter=0x000001a4 counter_va=0x0806af74 tzbuf_pa=0x81ed0000 tzbuf_check=MATCH tokens=16 \(table takes 16, the blob sends 1\) period_s=480 export_epoch=1796307000 token\[0x000001a5\]=[0-9a-f]{16}\.\. \(first 8 of 32 bytes\)$' - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide counter \(first look\): /proc/1957923/as at 0x0806af74 reads 0x000001a4, the export says 0x000001a4: same$' 'SHIM bide counter read 2|tz last look' $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'tz buffer page pa=0x81ed0000 against the window 0x81cc5000\.\.0x86432fff, our own memory 0x90904000\.\.0x9090cfff, the bb2droid_trace object, the ring and the park page: OK$' - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'tz buffer page pa=0x81ed0000 reads \+0=0xc \+4=0xc \+8=0x1 .*never writes this page\): OK$' - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'SHIM tz buffer page mapped read-only \(prot=0x800001\)$' - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK "next stock pet \(when the table is written\): in $LEFT ms, needs at least 420 s: OK\$" - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK "tz token table pa=0x9090b2d0 \(blob \+ 0x22d0, 0x400 bytes\): tokens=16 first_counter=0x000001a5 buffer=0x81ed0000 left_ms=$LEFT info=0x000001a4,[0-9]+ checksum=0x[0-9a-f]{8} read back differing_bytes=0\$" - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK "the payload would pet TrustZone 1 time\(s\): counters 0x000001a5\.\., buffer 0x81ed0000, next stock pet in $LEFT ms\." - $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK "$W" - $R $C -- --check $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'pets=8 smc_limit=4096 .*header check: OK$' - $C -- --check $PET8 $(bs ok)
t 0 HANDOFF-CHECK-OK 'tokens=30 \(table takes 24, the blob sends 8\)' "$K" $C -- --check $PET8 $(bs 30)
t 0 HANDOFF-CHECK-OK 'tokens=4 \(table takes 4, the blob sends 1\)' - $C -- --check $PET1 $(bs 4)
t 0 HANDOFF-CHECK-OK 'needs at least 0 s: OK$' - $C -- --check $PET1 $(bs left300) --min-left-s 0
t 0 HANDOFF-CHECK-OK 'in 29[0-9]{4} ms, needs at least 250 s: OK$' - $C -- --check $PET1 $(bs left300) --min-left-s 250
# rehearsal: the same, the second look right before ENTER, the table as make_tz_table() writes it
t 0 HANDOFF-DRY-OK "tz last look: /proc/1957923/as counter 0x000001a4 \(export 0x000001a4\) next stock pet in $LEFT ms \(needs 420 s\) [0-9]+ s since the export table checksum=0x[0-9a-f]{8} differing_bytes=0: OK\$" "$J|LAST LINE|$K" $C $D -- --dry $PET1 $(bs ok)
x "the last look is the line before ENTER (rehearsal)" last_look_then_enter
x "the table of the rehearsal == make_tz_table()" tzcmp "$work/bide-ok.txt" "$work/tz-dump.bin"
t 0 HANDOFF-DRY-OK "SHIM TZ table at blob\+0x22d0 magic=0x5a303251 count=16 buf=0x81ed0000 first=0x000001a5 sum=0x[0-9a-f]{8} left_ms=$LEFT info=0x000001a4,[0-9]+\$" - $C -- --dry $PET1 $(bs ok)
t 0 HANDOFF-DRY-OK 'SHIM bide counter read 2 at 0x0806af74 -> 0x000001a4$' 'SHIM bide counter read 3' $C -- --dry $PET1 $(bs ok)
t 0 HANDOFF-DRY-OK 'after the round trip: tz token table differing_bytes=0 checksum=0x[0-9a-f]{8}; no TrustZone call was made' - $C -- --dry $PET1 $(bs ok)
t 0 HANDOFF-DRY-OK 'rehearsal done: a real run would have jumped to 0x90909000' - $C -- --dry $PET1 $(bs ok)
t 0 HANDOFF-DRY-OK 'SHIM TZ table at blob\+0x22d0 magic=0x5a303251 count=24 ' "$K" $C $D -- --dry $PET8 $(bs 30)
x "the table of 24 of 30 tokens == make_tz_table()" tzcmp "$work/bide-30.txt" "$work/tz-dump.bin" 8
t 0 HANDOFF-DRY-OK 'next stock pet in 29[0-9]{4} ms \(needs 0 s\) .*: OK$' - $C -- --dry $PET1 $(bs left300) --min-left-s 0
t 0 HANDOFF-DRY-OK 'next stock pet in 40[0-9]{4} ms \(needs 380 s\) .*: OK$' - $C BB2DROID_FAKE_MONO_LATE=40 -- --dry $PET1 $(bs ok) --min-left-s 380
t 0 HANDOFF-DRY-OK 'blob pa=0x90c05000\.\.0x90c08fff .*placement check: OK' - $C BB2DROID_FAKE_PHYS=device -- --dry $PET1 $(bs ok)
# the real run
j "LAST LINE blob_pa=0x90909000 checksum=0x[0-9a-f]{8} id=0x1203a101 segments=0 entry=0x00000000 ttbr0=0x9090402b ttbcr=0 cpu1_park=0xbff7b000 cpu1_release_word=0xbff7b208 park_mode=wfe tzbuf_pa=0x81ed0000 tz_first=0x000001a5 tz_tokens=16 tz_left_ms=$LEFT: nothing comes back after this line\.\$" "BACK handoff|$K" $C $D -- $PET1 $(bs ok)
x "the last look is the line before ENTER (real run)" last_look_then_enter
x "the table of the real run == make_tz_table()" tzcmp "$work/bide-ok.txt" "$work/tz-dump.bin"
j "SHIM TZ table at blob\+0x22d0 magic=0x5a303251 count=16 buf=0x81ed0000 first=0x000001a5 sum=0x[0-9a-f]{8} left_ms=$LEFT info=0x000001a4,[0-9]+\$" - $C -- $PET1 $(bs ok)
j 'SHIM JUMP blob id=0x1203a101 rt_magic=0x4c443242 rt_words=484c0009,90909000,90904000,90908000,6000001f,10c5787d,[0-9a-f]{8},00000000$' - $C -- $PET1 $(bs ok)
j 'SHIM JUMP pc=0x90909000 cpu=0 sctlr=0x10c57878 cpsr=0x600001df t1=PARKED t0_cmd=4 wdt_rst_written=1$' - $C -- $PET1 $(bs ok) --min-left-s 60
j 'tz_tokens=24 tz_left_ms=' - $C -- $PET8 $(bs 30) --park poll
rm -f "$work/tz-dump.bin"
# a version 2 blob without the flag is a version 1 blob; a version 1 blob takes no state
t 0 HANDOFF-CHECK-OK 'header check: OK' 'TrustZone|tz token|bide' -- --check $(tv noflag)
t 0 HANDOFF-DRY-OK 'rehearsal done' 'TrustZone|tz token|bide' -- --dry $(tv noflag)
t 3 REFUSED-TZ-STATE-WITHOUT-TZ-BLOB 'the blob has no F_TZ_PET' "prepare|$E|bide state" $C -- --check $(tv noflag) $(bs ok)
t 3 REFUSED-TZ-STATE-WITHOUT-TZ-BLOB "$W" - $R $C -- $O $(bs ok)
t 3 REFUSED-BLOB-HEADER 'header check: VERSION$' "prepare|$E|bide state|bide counter" $C -- --check $(tv v1flag) $(bs ok)
# refusals. Up to the table nothing of the trace or the watchdog was touched.
t 3 REFUSED-TZ-NO-STATE 'it needs --tzwdt-state' "prepare|$E|$J|map-r" -- $PET1
t 3 REFUSED-TZ-NO-STATE "$W" - $R -- --dry $PET1
t 3 REFUSED-TZ-NO-STATE 'it needs --tzwdt-state' "prepare|$E" -- --check $PET8
t 3 REFUSED-TZ-HEADER 'deny_ranges=8 .*header check: TZ-DENY-COUNT$' "prepare|$E|bide state|bide counter" $C -- --check $(tv deny8) $(bs ok)
t 3 REFUSED-TZ-HEADER 'buffer window=0x81cc5800\.\.0x86432fff .*header check: TZ-WINDOW$' "prepare|$E|bide state|bide counter" $C -- --check $(tv winodd) $(bs ok)
t 3 REFUSED-TZ-HEADER 'buffer window=0x81cc5000\.\.0x8f7fffff .*header check: TZ-WINDOW$' "prepare|$E|bide state|bide counter" $C -- $(tv wintz) $(bs ok)
t 3 REFUSED-TZ-HEADER 'pets=0 .*header check: TZ-PET-COUNT$' "prepare|$E|bide state|bide counter" $C -- --check $(tv count0) $(bs ok)
t 3 REFUSED-TZ-HEADER 'pets=25 .*header check: TZ-PET-COUNT$' "prepare|$E|bide state|bide counter" $C -- --dry $(tv count25) $(bs ok)
t 3 REFUSED-TZ-HEADER 'smc_limit=0 .*header check: TZ-PET-COUNT$' "prepare|$E|bide state|bide counter" $C -- --check $(tv nocap) $(bs ok)
t 3 REFUSED-TZ-HEADER 'header check: TZ-KPSS-BASE$' "prepare|$E|bide state|bide counter" $C -- --check $(tv kpss0) $(bs ok)
t 3 REFUSED-TZ-HEADER "$W" - $R $C -- $(tv deny8) $(bs ok)
t 3 REFUSED-TZ-MIN-LEFT 'a real run takes at least 60' "prepare|$E|$J|bide state" $C -- $PET1 $(bs ok) --min-left-s 59
t 2 TZ-STATE-READ-FAILED 'cannot open the bide state' "prepare|$E" $C -- --check $PET1 --tzwdt-state no-such-state.txt
for c in nofirst:EXPORT-INCOMPLETE noend:EXPORT-INCOMPLETE cut:EXPORT-INCOMPLETE repeat:EXPORT-REPEATED-KEY \
    noeq:EXPORT-LINE empty:EXPORT-SIZE big:EXPORT-SIZE mismatch:EXPORT-TZBUF-CHECK unavailable:EXPORT-TZBUF-CHECK \
    notimer:EXPORT-TIMER nova:EXPORT-FIELD gap:EXPORT-TOKENS skip:EXPORT-TOKENS from2:EXPORT-TOKENS \
    shorttoken:EXPORT-TOKENS; do
    t 3 REFUSED-TZ-STATE "bide state file=.* parse: ${c#*:}\$" "prepare|$E|$J|bide counter|$K" $C -- --check $PET1 $(bs ${c%%:*})
done
t 3 REFUSED-TZ-STATE 'parse: EXPORT-TZBUF-CHECK$' "prepare|$E|$J|LAST LINE" $C -- $PET1 $(bs mismatch)
t 3 REFUSED-TZ-STATE 'parse: EXPORT-TOKENS$' "prepare|$E|$J" $C -- --dry $PET1 $(bs gap)
t 3 REFUSED-TZ-STATE "$W" - $R $C -- $PET1 $(bs cut)
t 3 REFUSED-TZ-STATE 'the export holds 4 tokens, the blob sends 8 pets' "prepare|$E|bide counter" $C -- --check $PET8 $(bs 4)
# the counter: bide gone, another pid, nothing at the address, a stock pet after the export
t 3 REFUSED-TZ-COUNTER 'bide counter \(first look\): cannot open /proc/1957923/as at 0x0806af74' "prepare|$E|$J" $C BB2DROID_FAKE_BIDE=gone -- --check $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'cannot open /proc/1957924/as' "prepare|$E|$J" $C -- $PET1 $(bs pid)
t 3 REFUSED-TZ-COUNTER 'cannot read /proc/1957923/as at 0x0806af74' "prepare|$E|$J" $C BB2DROID_FAKE_BIDE=noread -- --dry $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'cannot read /proc/1957923/as at 0x0806af78' "prepare|$E|$J" $C -- --check $PET1 $(bs va)
t 3 REFUSED-TZ-COUNTER 'reads 0x000001a5, the export says 0x000001a4: DIFFERENT \(a stock pet came after the export: export again\)$' "prepare|$E|$J|LAST LINE" $C BB2DROID_FAKE_BIDE_COUNTER=1a5 -- $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'reads 0x000001a5, the export says 0x000001a4: DIFFERENT' "prepare|$E" $C BB2DROID_FAKE_BIDE_COUNTER=1a5 -- --check $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'reads 0x000001a4, the export says 0x000001a3: DIFFERENT' "prepare|$E" $C -- --dry $PET1 $(bs oldcounter)
t 3 REFUSED-TZ-COUNTER "$W" - $R $C BB2DROID_FAKE_BIDE_COUNTER=1a5 -- $PET1 $(bs ok)
# ... between the two looks: refused at the last line before ENTER, nothing masked
t 3 REFUSED-TZ-COUNTER 'tz last look: /proc/1957923/as counter 0x000001a5 \(export 0x000001a4\) .*: REFUSED, the counter is not the export.s \(a stock pet came in between: export again\)$' "$E|$J|LAST LINE|BACK" $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'tz last look: .*REFUSED, the counter is not the export' "$E|$J|BACK" $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- --dry $PET1 $(bs ok)
t 3 REFUSED-TZ-COUNTER 'SHIM EXIT word page .* kpss \+0x38=0$' - $R $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- $PET1 $(bs ok)
t 0 HANDOFF-CHECK-OK 'first look\).*: same$' 'last look' $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- --check $PET1 $(bs ok)
# the time to the next stock pet
t 3 REFUSED-TZ-LEFT 'next stock pet \(when the table is written\): in 29[0-9]{4} ms, needs at least 420 s: REFUSED: wait for the next stock pet \(tzwdt-state watch\), export again and start within the first minute after it$' "$E|$J|LAST LINE|map-rw" $C -- $PET1 $(bs left300)
t 3 REFUSED-TZ-LEFT 'tz token table pa=.* read back differing_bytes=0$' "$E|$J" $C -- --dry $PET1 $(bs left300)
t 3 REFUSED-TZ-LEFT 'needs at least 420 s: REFUSED' "$E|$J" $C -- --check $PET1 $(bs left300)
t 3 REFUSED-TZ-LEFT "$W" - $R $C -- $PET1 $(bs left300)
t 3 REFUSED-TZ-LEFT 'in 0 ms \(due or overdue\), needs at least 420 s: REFUSED: wait' "$E|$J" $C -- --check $PET1 $(bs overdue)
t 3 REFUSED-TZ-LEFT 'in 0 ms \(due or overdue\), needs at least 0 s: REFUSED' "$E|$J" $C -- --dry $PET1 $(bs overdue) --min-left-s 0
t 3 REFUSED-TZ-LEFT 'in 0 ms \(more than one period\), needs at least 420 s: REFUSED, the export does not belong to this boot.s clock$' "$E|$J" $C -- --check $PET1 $(bs far)
t 3 REFUSED-TZ-LEFT 'tz last look: .* next stock pet in 40[0-9]{4} ms \(needs 420 s\) .*: REFUSED, too close to the next stock pet: wait for it \(tzwdt-state watch\), export again and start within the first minute$' "$E|$J|LAST LINE|BACK" $C BB2DROID_FAKE_MONO_LATE=40 -- $PET1 $(bs ok)
t 3 REFUSED-TZ-LEFT 'tz last look: .*REFUSED, too close' "$E|$J|BACK" $C BB2DROID_FAKE_MONO_LATE=40 -- --dry $PET1 $(bs ok)
t 3 REFUSED-TZ-LEFT 'tz last look: .*next stock pet in 0 ms .*REFUSED, too close' "$E|$J|BACK" $C BB2DROID_FAKE_MONO_LATE=460 -- --dry $PET1 $(bs ok) --min-left-s 0
# the buffer page
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x81ed0800 against .*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer|tz token table" $C -- --check $PET1 $(bs bufodd)
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x8ec00000 against the window 0x81cc5000\.\.0x86432fff.*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- $PET1 $(bs bufout)
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x81cc4000 against .*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- --dry $PET1 $(bs buflow)
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x81ed0000 against the window 0x81cc5000\.\.0x81cc5fff.*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- --check $(tv win1) $(bs ok)
t 3 REFUSED-TZ-BUFFER 'reads \+0=0xc \+4=0xc \+8=0x0 .*: NOT the answer of a stock pet$' "$E|$J|tz token table" $C BB2DROID_FAKE_TZBUF=other -- $PET1 $(bs ok)
t 3 REFUSED-TZ-BUFFER "$W" - $R $C BB2DROID_FAKE_TZBUF=other -- $PET1 $(bs ok)
t 2 TZ-BUFFER-MAP-FAILED 'map-ro pa=0x81ed0000 len=0x1000 prot=READ\|NOCACHE' "$E|$J|tz token table" $C BB2DROID_FAKE_TZBUF=nomap -- --check $PET1 $(bs ok)
t 2 TZ-BUFFER-MAP-FAILED 'map-ro pa=0x81ed1000' "$E|$J|tz token table" $C -- --check $PET1 $(bs bufelse)
# arguments
t 1 USAGE - 'prepare|ENTER' -- $PET1 --min-left-s 100
t 1 USAGE - 'prepare|ENTER' -- $PET1 $(bs ok) --min-left-s 481
t 1 USAGE - 'prepare|ENTER' -- $PET1 $(bs ok) --min-left-s x
t 1 USAGE - 'prepare|ENTER' -- $PET1 --tzwdt-state
t 1 USAGE - 'prepare|ENTER' -- mmucycle $(bs ok)
t 1 USAGE 'tzwdt-state <tzwdt-state export file> \[--min-left-s <0\.\.480, default 420>\]' - -- handoff

# --- kernel bundle: (A) a kernel bundle (segments, no F_TZ_PET) with --tzwdt-state gets the Q20Z block
# at park page + 0x400; (B) an initrd as the third segment; q20_park= and ATAG_INITRD2 of the ATAG
# list. Bundles and state files: mkfake.py. The contract's layout is q20z_reference() of mkfake.py
# (written from the text, no code shared with the loader); the shim's section model checks the block
# where CPU1 would be parked and writes it to BB2DROID_FAKE_Q20Z_DUMP.
sb() { echo "handoff --blob ow-seg-$1.bundle --pmem-base bfefb000 --park-base bff7b000"; }
P=$(sb park)
Z=BB2DROID_FAKE_Q20Z_DUMP=$work/q20z-dump.bin
zcmp() { python3 -I "$here/mkfake.py" zcmp "$@"; }
QZ='SHIM EXIT park page q20z magic'
x "tabletest q20z == the contract's layout" bash -c "'$work/tabletest-flow' q20z bide-ok.txt 449123 0 q20z-dump.bin && python3 -I '$here/mkfake.py' zcmp bide-ok.txt q20z-dump.bin"
x "tabletest q20z == the contract's layout, H cleared (what a rehearsal leaves)" bash -c "'$work/tabletest-flow' q20z bide-ok.txt 7 1 q20z-dump.bin && python3 -I '$here/mkfake.py' zcmp bide-ok.txt q20z-dump.bin cleared"
x "a block with H is not the cleared one" bash -c "'$work/tabletest-flow' q20z bide-ok.txt 7 0 q20z-dump.bin && ! python3 -I '$here/mkfake.py' zcmp bide-ok.txt q20z-dump.bin cleared"
x "tabletest q20z refuses an export without h" bash -c "! '$work/tabletest-flow' q20z bide-noh.txt 7 0 q20z-dump.bin"
rm -f q20z-dump.bin
# --check: every check, one look at the counter, the park page is left as it was
t 0 HANDOFF-CHECK-OK 'kernel bundle with --tzwdt-state: the kernel gets the Q20Z block at park page \+0x400 \(0x80 bytes\)$' "$E|$J|$K" $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide state: pid=1957923 counter=0x000001a4 counter_va=0x0806af74 tzbuf_pa=0x81ed0000 tzbuf_check=MATCH period_ms=480000 export_epoch=1796307000 h=present, 32 bytes \(for the Q20Z block: the kernel.s first pet is counter 0x000001a5\)$' 'token' $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide state: h=[0-9a-f]{16}\.\. \(first 8 of 32 bytes\)$' "$K" $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'bide counter \(first look\): /proc/1957923/as at 0x0806af74 reads 0x000001a4, the export says 0x000001a4: same$' 'SHIM bide counter read 2|tz last look' $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'tz buffer page pa=0x81ed0000 against the three QNX sysram ranges, our own memory 0x90904000\.\.0x9090dfff, the bb2droid_trace object, the ring, the park page and the 2 destinations: OK$' - $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'tz buffer page pa=0x81ed0000 reads \+0=0xc \+4=0xc \+8=0x1 .*never writes this page\): OK$' - $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK "next stock pet \(when the Q20Z block is prepared\): in $LEFT ms, needs at least 420 s: OK\$" - $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'atags q20_park=0xbff7b000 --park-base=0xbff7b000: OK$' 'NOTE the ATAG' $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'atags initrd: no ATAG_INITRD2 \(2 segments: the kernel uses none of them as an initrd\)$' - $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK "the kernel would get the Q20Z block at pa=0xbff7b400 \(park page \+ 0x400, 0x80 bytes\): counter=0x000001a4 \(its first pet is 0x000001a5\) buffer=0x81ed0000 period_ms=480000 pid=1957923, next stock pet in $LEFT ms\. Written right before ENTER" - $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK "$W" - $R $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK "$QZ=0x00000000 h_nonzero_words=0\$" - $R $C -- --check $P $(bs ok)
t 0 HANDOFF-CHECK-OK 'needs at least 0 s: OK$' - $C -- --check $P $(bs left300) --min-left-s 0
t 0 HANDOFF-CHECK-OK 'NOTE the ATAG command line has no q20_park= word: the kernel is not told where the park page and the Q20Z block is \(--park-base=0xbff7b000\)$' - $C -- --check $(sb ok) $(bs ok)
# rehearsal: the block is written right before ENTER, read back, and its H cleared again
t 0 HANDOFF-DRY-OK "tz last look: /proc/1957923/as counter 0x000001a4 \(export 0x000001a4\) next stock pet in $LEFT ms \(needs 420 s\) [0-9]+ s since the export q20z block pa=0xbff7b400 written, read back, H cleared again \(rehearsal\) differing_bytes=0: OK\$" "$J|LAST LINE|$K|MODEL FAULT" $C $Z -- --dry $P $(bs ok)
x "the last look is the line before ENTER (rehearsal, kernel bundle)" last_look_then_enter
x "the block of the rehearsal == the contract's layout with H cleared" zcmp bide-ok.txt q20z-dump.bin cleared
t 0 HANDOFF-DRY-OK "SHIM Q20Z block at park\+0x400 magic=0x5a303251 version=1 counter=0x000001a4 buf=0x81ed0000 period_ms=480000 left_ms=$LEFT pid=1957923 sum=0x[0-9a-f]{8} nsum=0x[0-9a-f]{8} h=cleared valid=0\$" - $C -- --dry $P $(bs ok)
t 0 HANDOFF-DRY-OK 'SHIM bide counter read 2 at 0x0806af74 -> 0x000001a4$' 'SHIM bide counter read 3' $C -- --dry $P $(bs ok)
t 0 HANDOFF-DRY-OK 'after the round trip: q20z block differing_bytes=0 \(H is cleared: a rehearsal leaves no block a kernel would take\); no TrustZone call was made$' - $C -- --dry $P $(bs ok)
t 0 HANDOFF-DRY-OK "$QZ=0x5a303251 h_nonzero_words=0\$" - $R $C -- --dry $P $(bs ok)
t 0 HANDOFF-DRY-OK 'cpu1 stub looks=[0-9]+ in mode=poll' 'MODEL FAULT' $C -- --dry $P $(bs ok) --park poll
t 0 HANDOFF-DRY-OK 'next stock pet in 29[0-9]{4} ms \(needs 0 s\) .*: OK$' - $C -- --dry $P $(bs left300) --min-left-s 0
t 0 HANDOFF-DRY-OK 'next stock pet in 40[0-9]{4} ms \(needs 380 s\) .*: OK$' - $C BB2DROID_FAKE_MONO_LATE=40 -- --dry $P $(bs ok) --min-left-s 380
t 0 HANDOFF-DRY-OK 'place using buf [1-9][0-9]*: table pa=0x90c00000 .*slot=0x90c' 'MODEL FAULT' $C BB2DROID_FAKE_PHYS=device -- --dry $P $(bs ok)
# the real run: the block stays, with H, valid
j "LAST LINE blob_pa=0x90909000 checksum=0x[0-9a-f]{8} id=0x12030801 segments=2 entry=0x92000000 ttbr0=0x9090402b ttbcr=0 cpu1_park=0xbff7b000 cpu1_release_word=0xbff7b208 park_mode=wfe q20z=0xbff7b400 tz_counter=0x000001a4 tzbuf_pa=0x81ed0000 tz_left_ms=$LEFT: nothing comes back after this line\.\$" "BACK handoff|$K|MODEL FAULT" $C $Z -- $P $(bs ok)
x "the last look is the line before ENTER (real run, kernel bundle)" last_look_then_enter
x "the block of the real run == the contract's layout" zcmp bide-ok.txt q20z-dump.bin
j "tz last look: .* q20z block pa=0xbff7b400 written, read back differing_bytes=0: OK\$" 'H cleared' $C -- $P $(bs ok)
j "SHIM Q20Z block at park\+0x400 magic=0x5a303251 version=1 counter=0x000001a4 buf=0x81ed0000 period_ms=480000 left_ms=$LEFT pid=1957923 sum=0x[0-9a-f]{8} nsum=0x[0-9a-f]{8} h=present valid=1\$" 'MODEL FAULT' $C -- $P $(bs ok)
j 'SHIM JUMP segments=2 entry=0x92000000 r1=4960 r2=0x90000100 kernel_page_nonzero_words=0 src0=0x9090c000->0x92000000\+0x401 src1=0x9090d000->0x90000100\+0x[0-9a-f]+$' 'MODEL FAULT' $C -- $P $(bs ok)
j 'SHIM JUMP blob id=0x12030801 rt_magic=0x4c443242 rt_words=484c0009,' 'MODEL FAULT' $C -- $P $(bs ok) --min-left-s 60
j 'SHIM Q20Z block at park\+0x400 .* h=present valid=1$' 'MODEL FAULT' $C BB2DROID_FAKE_PHYS=device -- $P $(bs ok) --park poll
x "30 tokens in the file: the block is the same (it takes none)" bash -c "env $C $Z '$bin' -l flow-handoff.log $P $(bs 30) > /dev/null 2>&1; python3 -I '$here/mkfake.py' zcmp bide-30.txt q20z-dump.bin"
rm -f q20z-dump.bin
# without a state: allowed as before, no block, bide is not looked at
t 0 HANDOFF-CHECK-OK 'NOTE no --tzwdt-state: no Q20Z block \(park page \+0x400 stays 0\)\. The kernel cannot pet TrustZone' 'bide state|bide counter|tz buffer|tz last look' -- --check $P
t 0 HANDOFF-DRY-OK 'SHIM Q20Z block: none \(park\+0x400\.\.\+0x47f is zero\)$' 'bide state|bide counter|tz last look|MODEL FAULT' -- --dry $P
j 'SHIM Q20Z block: none \(park\+0x400\.\.\+0x47f is zero\)$' 'bide state|bide counter|tz last look|MODEL FAULT' -- $P
j 'LAST LINE .* park_mode=wfe: nothing comes back after this line\. Read the trace after the reset' 'q20z=' -- $P
t 0 HANDOFF-CHECK-OK 'NOTE the ATAG command line has no q20_park= word: the kernel is not told where the park page is \(--park-base=0xbff7b000\)$' - -- --check $(sb ok)
# a token-table blob is unchanged, also with a state file that has no usable h
t 0 HANDOFF-CHECK-OK 'tz token table pa=0x9090b2d0 ' 'Q20Z|q20z' $C -- --check $PET1 $(bs noh)
t 0 HANDOFF-DRY-OK 'tz last look: .* table checksum=0x[0-9a-f]{8} differing_bytes=0: OK$' 'Q20Z block at|q20z block' $C -- --dry $PET1 $(bs badh)
# refusals of the state for a kernel bundle
t 3 REFUSED-TZ-STATE 'h=MISSING \(for the Q20Z block' "prepare|$E|$J|bide counter|$K" $C -- --check $P $(bs noh)
t 3 REFUSED-TZ-STATE 'the export has no usable "h" line or period: the Q20Z block cannot be made' "prepare|$E|$J" $C -- $P $(bs noh)
t 3 REFUSED-TZ-STATE 'h=MALFORMED \(not 64 hex digits\)' "prepare|$E|$J|bide counter|$K|first 8 of 32" $C -- --dry $P $(bs badh)
t 3 REFUSED-TZ-STATE 'h=MALFORMED' "prepare|$E|$J|$K" $C -- --check $P $(bs shorth)
t 3 REFUSED-TZ-STATE "$W" - $R $C -- $P $(bs noh)
for c in cut:EXPORT-INCOMPLETE mismatch:EXPORT-TZBUF-CHECK unavailable:EXPORT-TZBUF-CHECK notimer:EXPORT-TIMER \
    nova:EXPORT-FIELD gap:EXPORT-TOKENS; do
    t 3 REFUSED-TZ-STATE "bide state file=.* parse: ${c#*:}\$" "prepare|$E|$J|bide counter|$K" $C -- --check $P $(bs ${c%%:*})
done
t 2 TZ-STATE-READ-FAILED 'cannot open the bide state' "prepare|$E" $C -- --check $P --tzwdt-state no-such-state.txt
t 3 REFUSED-TZ-MIN-LEFT 'a real run takes at least 60 \(a stock pet during the hand-off would make the block.s counter one short\)$' "prepare|$E|$J|bide state" $C -- $P $(bs ok) --min-left-s 59
t 3 REFUSED-TZ-STATE-WITHOUT-TZ-BLOB 'the blob has no F_TZ_PET and no segments: nothing would use it$' "prepare|$E|bide state" $C -- --check $O $(bs ok)
# the counter
t 3 REFUSED-TZ-COUNTER 'bide counter \(first look\): cannot open /proc/1957923/as at 0x0806af74' "prepare|$E|$J" $C BB2DROID_FAKE_BIDE=gone -- --check $P $(bs ok)
t 3 REFUSED-TZ-COUNTER 'reads 0x000001a5, the export says 0x000001a4: DIFFERENT' "prepare|$E|$J|LAST LINE" $C BB2DROID_FAKE_BIDE_COUNTER=1a5 -- $P $(bs ok)
t 3 REFUSED-TZ-COUNTER 'tz last look: /proc/1957923/as counter 0x000001a5 \(export 0x000001a4\) .* q20z block pa=0xbff7b400 not written differing_bytes=0: REFUSED, the counter is not the export.s \(a stock pet came in between: export again\)$' "$E|$J|LAST LINE|BACK" $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- $P $(bs ok)
t 3 REFUSED-TZ-COUNTER "$QZ=0x00000000 h_nonzero_words=0\$" - $R $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- $P $(bs ok)
t 3 REFUSED-TZ-COUNTER 'tz last look: .*REFUSED, the counter is not the export' "$E|$J|BACK" $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- --dry $P $(bs ok)
t 3 REFUSED-TZ-COUNTER 'SHIM EXIT word page .* kpss \+0x38=0$' - $R $C BB2DROID_FAKE_BIDE_COUNTER2=1a5 -- $P $(bs ok)
# the time to the next stock pet: refused after the segments were shown, nothing masked
t 3 REFUSED-TZ-LEFT 'next stock pet \(when the Q20Z block is prepared\): in 29[0-9]{4} ms, needs at least 420 s: REFUSED: wait for the next stock pet' "$E|$J|LAST LINE|map-rw" $C -- $P $(bs left300)
t 3 REFUSED-TZ-LEFT 'segment 1 destination=0x90000100' "$E|$J" $C -- --dry $P $(bs left300)
t 3 REFUSED-TZ-LEFT "$W" - $R $C -- $P $(bs left300)
t 3 REFUSED-TZ-LEFT 'in 0 ms \(due or overdue\), needs at least 0 s: REFUSED' "$E|$J" $C -- --dry $P $(bs overdue) --min-left-s 0
t 3 REFUSED-TZ-LEFT 'in 0 ms \(more than one period\), needs at least 420 s: REFUSED, the export does not belong to this boot.s clock$' "$E|$J" $C -- --check $P $(bs far)
t 3 REFUSED-TZ-LEFT 'tz last look: .* next stock pet in 40[0-9]{4} ms \(needs 420 s\) .* q20z block pa=0xbff7b400 not written differing_bytes=0: REFUSED, too close to the next stock pet' "$E|$J|LAST LINE|BACK" $C BB2DROID_FAKE_MONO_LATE=40 -- $P $(bs ok)
t 3 REFUSED-TZ-LEFT "$QZ=0x00000000 h_nonzero_words=0\$" - $R $C BB2DROID_FAKE_MONO_LATE=40 -- --dry $P $(bs ok)
# the buffer page: one of the three sysram ranges, off every destination, and the stock answer in it
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x81ed0800 against the three QNX sysram ranges, .*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- --check $P $(bs bufodd)
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x81cc4000 against .*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- --dry $P $(bs buflow)
t 3 REFUSED-TZ-BUFFER 'tz buffer page pa=0x92000000 against .*: TZ-BUFFER-WINDOW$' "$E|$J|SHIM tz buffer" $C -- $P $(bs bufdst)
t 3 REFUSED-TZ-BUFFER 'reads \+0=0xc \+4=0xc \+8=0x0 .*: NOT the answer of a stock pet$' "$E|$J" $C BB2DROID_FAKE_TZBUF=other -- $P $(bs ok)
t 3 REFUSED-TZ-BUFFER "$W" - $R $C BB2DROID_FAKE_TZBUF=other -- $P $(bs ok)
t 2 TZ-BUFFER-MAP-FAILED 'map-ro pa=0x81ed0000 len=0x1000 prot=READ\|NOCACHE' "$E|$J" $C BB2DROID_FAKE_TZBUF=nomap -- --check $P $(bs ok)
t 2 TZ-BUFFER-MAP-FAILED 'map-ro pa=0x8ec00000' "$E|$J" $C -- --check $P $(bs bufout)   # sysram, not bide's page
# a real run that backs out after the block was written leaves no H in the park page
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB 'the real run backed out: H of the Q20Z block cleared, differing_bytes=0$' "$J" $C BB2DROID_FAKE_T1_NOSTUB=1 -- $P $(bs ok)
t 3 HANDOFF-ABORTED-CPU1-NOT-IN-STUB "$QZ=0x5a303251 h_nonzero_words=0\$" - $R $C BB2DROID_FAKE_T1_NOSTUB=1 -- $P $(bs ok)
# q20_park= of the command line against --park-base
for c in parkbad:0xbff7c000 parkmal:0x00000000 parklast:0xbff7c000 parktail:0x00000000; do
    t 3 REFUSED-KERNEL-ADDRESSES "atags q20_park=${c#*:} --park-base=0xbff7b000: ATAG-PARK-ADDRESS\$" "$E|$J|map-rw|LAST LINE" -- --check $(sb ${c%%:*})
done
t 3 REFUSED-KERNEL-ADDRESSES 'atags q20_park=0xbff7c000 --park-base=0xbff7b000: ATAG-PARK-ADDRESS$' "$E|$J|map-rw|LAST LINE|tz last look" $C -- $(sb parkbad) $(bs ok)
t 3 REFUSED-KERNEL-ADDRESSES "$W" - $R -- --dry $(sb parkbad)
# (B) the initrd: a third segment of 1,372,264 bytes and ATAG_INITRD2 naming it
I=$(sb initrd)
t 0 HANDOFF-CHECK-OK 'length=0x151068 blob part=0x1b80 header check: OK$' "$E|$J" -- --check $I
t 0 HANDOFF-CHECK-OK 'segments=3 entry=0x92000000 r0=0x0 r1=4960 r2=0x90000100 segment table check: OK$' - -- --check $I
t 0 HANDOFF-CHECK-OK 'segment 2 destination=0x93000000\.\.0x9314f067 len=0x14f068 source pa=0x9091e000 va=0x[0-9a-f]+ \(runtime \+0x18c\) read back checksum=0x([0-9a-f]{8}) \(header 0x\1\)$' - -- --check $I
t 0 HANDOFF-CHECK-OK 'own memory 0x90914000\.\.0x90a6dfff \(table, trampoline page, blob, 3 segment sources\) against the destinations and the traces: OK$' - -- --check $I
t 0 HANDOFF-CHECK-OK 'atags initrd: ATAG_INITRD2 start=0x93000000 size=0x14f068 segment=2 \(a segment of its own with that destination and length\): OK$' - -- --check $I
t 0 HANDOFF-CHECK-OK 'would jump to 0x90919000 .*; the payload then copies 3 segments and enters 0x92000000$' - -- --check $I
t 0 HANDOFF-DRY-OK 'after the round trip: segment sources with a changed checksum=0 of 3; no destination was written' "$J|MODEL FAULT" -- --dry $I
j 'SHIM JUMP segments=3 entry=0x92000000 r1=4960 r2=0x90000100 kernel_page_nonzero_words=0 src0=0x9091c000->0x92000000\+0x401 src1=0x9091d000->0x90000100\+0x7c src2=0x9091e000->0x93000000\+0x14f068$' 'BACK handoff|MODEL FAULT' -- $I
j 'SHIM JUMP segments=3 .* src2=0x90c0a000->0x93000000\+0x14f068$' 'MODEL FAULT' BB2DROID_FAKE_PHYS=device -- $I
j 'LAST LINE .* segments=3 entry=0x92000000 .* q20z=0xbff7b400 tz_counter=0x000001a4 ' "MODEL FAULT|$K" $C $Z -- $I $(bs ok)
x "the block of the real run with an initrd == the contract's layout" zcmp bide-ok.txt q20z-dump.bin
rm -f q20z-dump.bin
t 0 HANDOFF-CHECK-OK 'atags initrd: no ATAG_INITRD2 \(3 segments: the kernel uses none of them as an initrd\)$' - -- --check $(sb initrdnotag)
t 3 REFUSED-KERNEL-ADDRESSES 'atags initrd: ATAG_INITRD2 start=0x93000000 size=0x14f064 segment=-1 .*: ATAG-INITRD-SEGMENT$' "$E|$J|map-rw|LAST LINE" -- $(sb initrdsize)
t 3 REFUSED-KERNEL-ADDRESSES 'atags initrd: ATAG_INITRD2 start=0x93001000 size=0x14f068 segment=-1 .*: ATAG-INITRD-SEGMENT$' "$E|$J|map-rw" -- --check $(sb initrdaddr)
t 3 REFUSED-KERNEL-ADDRESSES 'atags initrd: ATAG_INITRD2 start=0x93000000 size=0x14f068 segment=-1 .*: ATAG-INITRD-SEGMENT$' "$E|$J|map-rw" -- --dry $(sb initrdnoseg)
t 3 REFUSED-KERNEL-ADDRESSES 'atags initrd: ATAG_INITRD2 start=0x92000000 size=0x401 segment=-1 .*: ATAG-INITRD-SEGMENT$' "$E|$J|map-rw" -- --check $(sb initrdkernel)
t 3 REFUSED-KERNEL-ADDRESSES "$W" - $R -- $(sb initrdsize)
# the limit: a bundle of exactly 12 MiB is taken (check, rehearsal, real run), four bytes more are not
G=$(sb initrdbig)
t 0 HANDOFF-CHECK-OK 'length=0xc00000 blob part=0x1b80 header check: OK$' "$E|$J" -- --check $G
t 0 HANDOFF-CHECK-OK 'segment 2 destination=0x93000000\.\.0x93bf[0-9a-f]{4} len=0xbf[0-9a-f]{4} .* read back checksum=0x([0-9a-f]{8}) \(header 0x\1\)$' - -- --check $G
t 0 HANDOFF-CHECK-OK 'atags initrd: ATAG_INITRD2 start=0x93000000 size=0xbf[0-9a-f]{4} segment=2 .*: OK$' - -- --check $G
t 0 HANDOFF-DRY-OK 'after the round trip: segment sources with a changed checksum=0 of 3' "$J|MODEL FAULT" -- --dry $G
j 'SHIM JUMP segments=3 .* src2=0x[0-9a-f]{8}->0x93000000\+0xbf[0-9a-f]{4}$' 'BACK handoff|MODEL FAULT' -- $G
j 'SHIM JUMP segments=3 .* src2=0x[0-9a-f]{8}->0x93000000\+0xbf[0-9a-f]{4}$' 'MODEL FAULT' BB2DROID_FAKE_PHYS=device -- $G
j 'SHIM Q20Z block at park\+0x400 .* h=present valid=1$' 'MODEL FAULT' $C -- $G $(bs ok)
t 2 BLOB-READ-FAILED 'ow-seg-initrdover.bundle is longer than 0xc00000 bytes$' "prepare|$E|$J" -- --check $(sb initrdover)
t 1 USAGE 'a kernel bundle \(segments\)' - -- handoff
rm -f "$work/flow-x.txt" "$work/tabletest-flow" "$work/ow-seg-initrdbig.bundle" "$work/ow-seg-initrdover.bundle"

echo "flow: $pass passed, $fail failed"
[[ $fail == 0 ]]
