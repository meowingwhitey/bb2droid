#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Hand over from BB10 to Linux/Android, driven from the host over SSH instead of from the
# on-phone boot chooser. BB10 must be up with SSH; the screen must be ON at the handoff for
# the panel to show (display register 0x00801614; 0x3 means on). The wait for the watchdog can
# take 8 minutes, longer than BB10's screen timeout: when the screen is off at the end, the
# script asks for a key press, waits 20 s and then stops before anything is started.
#
# usage: handoff.sh <Npmem> <Nbide> <Nphys> <atags.json> <work dir> <run id> <log> [initrd]
#   N*        suffix numbers for this boot's trusted copies (pmem-object.rN …). BB10 forgets its
#             path-trust list on every boot and refuses a file that was once tried untrusted,
#             so each boot needs fresh names; use numbers not used in this boot.
#   atags     boot parameters, e.g. devices/classic/boot/development.json (the watcher needs the
#             USB root shell, which default.json does not open)
#   work      a scratch folder for the boot bundle (recreated)
#   run id    a number written into the bundle (shows in the logs): decimal, or hex with 0x
#   log       where the filtered serial log is written when the watcher ends; the raw capture
#             stays in the state folder until then (see common.sh)
#   initrd    ramdisk (needed for Android; made by android/ramdisk/mk-q20-ramdisk.py)
# env:
#   BB2DROID_SSH  root SSH helper (required, see common.sh)
#   BB2DROID_LOADER_CKSUM      cksum of the uploaded loader as <value>:<size>. Default: computed from
#                   bb10/loader/out/handoff-loader. The phone-side prep step refuses to make a runnable
#                   copy unless the uploaded file matches it.
#   KOUT      kernel out folder (default $K/out/q20_android_test_defconfig). The JSON's
#             zimage_file is NOT used by the bundle maker: pass the kernel you mean here.
#   ANDROID=1 SD boot: read the card while handing over, and start the watcher when the port shows.
#   WATCH_T   watcher lifetime in seconds (default 420).
#   BB2DROID_PANEL_OFF=go  hand over with the screen off (no picture: tests that need no panel).
#
# Steps: fresh trusted copies → loader self-tests (prep, info, MMU-off round trips) →
# preserved-memory reservations → boot bundle → upload → wait until the stock TrustZone
# watchdog has just been serviced (left_s >= 455) → export its state → bundle check
# → dry run of the handoff (up to 3 tries) → panel check (stop if the screen stays off) →
# PMIC watchdog off → handoff.
. "$(dirname "$0")/common.sh"

NP=$1; NB=$2; NH=$3; JSON=$4; WORK=$5; EXP=$6; LOG=$7; INITRD=$8
[ -n "$LOG" ] || { sed -n '5,37p' "$SELF"; exit 2; }
case $EXP in 0x[0-9a-fA-F]*|[0-9]*) ;; *) echo "run id must be a number (decimal, or hex with 0x): $EXP"; exit 2 ;; esac
need_ssh
if [ -z "$BB2DROID_LOADER_CKSUM" ]; then
	[ -f $D/out/handoff-loader ] || { echo "no $D/out/handoff-loader: build the loader or set BB2DROID_LOADER_CKSUM"; exit 1; }
	BB2DROID_LOADER_CKSUM=$(cksum < $D/out/handoff-loader | awk '{print $1 ":" $2}')
fi

wait_ssh 60 || { echo "no SSH"; exit 1; }
echo "ssh $(date +%T)"
nap 18
"$RSSH" 'cd /var/rootdata/bb2droid; rm -f handoff-loader.r* pmem-object.r* tzwdt-state.r* physmem-read.r* tzwdt-state.txt' </dev/null
for s in "prep $BB2DROID_LOADER_CKSUM" info mmucycle1 dry-mmucycle "mmucycle5 force"; do
	"$RSSH" "sh -s $s" < $D/loader-stage.sh 2>&1 | grep -E "VERDICT" | grep -v PASS | cut -c1-60
done
"$RSSH" "cd /var/rootdata/bb2droid; for f in pmem-object:r$NP tzwdt-state:r$NB physmem-read:r$NH; do b=\${f%%:*}; n=\$b.\${f##*:}; s=\$b.up; [ -f \$s ] || s=\$b; cp \$s \$n; chmod 755 \$n; /proc/boot/pathtrust \"!/var/rootdata/bb2droid/\$n\"; done; P=\"./pmem-object.r$NP -l /var/rootdata/bb2droid/pmem-object.log\"; \$P reserve bb2droid_trace 80000; \$P reserve bb2droid_park 1000" </dev/null 2>&1 | grep -c "RESERVED"

rm -rf "$WORK"
[ -n "$INITRD" ] && export BB2DROID_BUNDLE_RAMDISK=$INITRD
O=$(BB2DROID_BUNDLE_KERNEL=${KOUT:-$K/out/q20_android_test_defconfig} BB2DROID_BUNDLE_CONFIG=$JSON BB2DROID_BUNDLE_PARK=0xbff7b000 BB2DROID_BUNDLE_WORK=$WORK \
	sh $D/make-boot-bundle.sh 0xbfefb000 "$EXP" 2>&1 | grep -E " OK ")
SUM=$(echo "$O" | sed -E 's/.*cksum=([0-9:]+).*/\1/')
echo "SUM=$SUM"
# Stop here, before anything is changed on the phone, when no bundle was made.
case $SUM in *:*) ;; *) echo "no boot bundle (make-boot-bundle.sh printed no OK line); nothing was started"; exit 1 ;; esac
sh $D/push-blob.sh "$WORK/boot.bundle" 2>&1 | grep -c "push-blob OK"

rm -f "$HOST/cmd.txt"; : > "$HOST/watch.out"
i=0
while [ $i -lt 130 ]; do
	L=$("$RSSH" "cd /var/rootdata/bb2droid; ./tzwdt-state.r$NB -l /var/rootdata/bb2droid/tzwdt-state.log status 2>&1 | grep left_s" </dev/null | sed -E 's/.*left_s=([0-9]+).*/\1/')
	[ "${L:-0}" -ge 455 ] && break
	nap 4; i=$((i + 1))
done
echo "left_s=$L"
"$RSSH" "cd /var/rootdata/bb2droid; ./tzwdt-state.r$NB -l /var/rootdata/bb2droid/tzwdt-state.log export /var/rootdata/bb2droid/tzwdt-state.txt 16 2>&1 | grep -E RESULT" </dev/null
# The loader stage requires a passed handoff-check of this bundle before the dry run.
R=$("$RSSH" "sh -s handoff-check $SUM bfefb000 bff7b000 wfe bide:tzwdt-state.txt" < $D/loader-stage.sh 2>&1 | grep -E "VERDICT" | cut -c1-60)
echo "$R"
echo "$R" | grep -q PASS || { echo "handoff-check did not pass; nothing was started"; exit 1; }
DRY=
for t in 1 2 3; do
	R=$("$RSSH" "sh -s handoff-dry $SUM bfefb000 bff7b000 wfe bide:tzwdt-state.txt left:0" < $D/loader-stage.sh 2>&1 | grep -E "VERDICT" | cut -c1-50)
	echo "$R"; echo "$R" | grep -q PASS && { DRY=ok; break; }
done
# Without a passed dry run the PMIC watchdog stays on and nothing is started.
[ "$DRY" = ok ] || { echo "the dry run did not pass; nothing was started"; exit 1; }
# The kernel takes the panel over as BB10 left it: with the screen off (BB10's screen timeout
# during the wait) the panel stays dark after the handoff (issue #7). The handoff has to follow
# the export while most of the watchdog period is left, so the wait for a key press is short.
# Nothing has been changed on the phone yet at this point.
panel() {
	"$RSSH" "cd /var/rootdata/bb2droid; ./physmem-read.r$NH peek 00801614 1 | grep rd" </dev/null | sed -E 's/.*= *//'
}
P=$(panel)
echo "panel 0x00801614 = $P"
if [ "$P" != 0x00000003 ] && [ "$BB2DROID_PANEL_OFF" != go ]; then
	echo "the screen is off: press a key on the phone (waiting 20 s)"
	i=0
	while [ $i -lt 10 ] && [ "$P" != 0x00000003 ]; do nap 2; P=$(panel); i=$((i + 1)); done
	echo "panel 0x00801614 = $P"
	[ "$P" = 0x00000003 ] || { echo "the screen stayed off; nothing was started (BB2DROID_PANEL_OFF=go hands over anyway)"; exit 1; }
fi
"$RSSH" "cd /var/rootdata/bb2droid; (/proc/boot/watchdog -d 4 &); sleep 1; ./physmem-read.r$NH ssbi 2b1 1 2>&1 | grep 'reg ='" </dev/null

if [ -n "$ANDROID" ]; then
	( "$RSSH" 'cat /dev/emmc/sd0 > /dev/null' </dev/null >/dev/null 2>&1 & )
	sh "$HERE/watch.sh" "$LOG" "${WATCH_T:-420}"
else
	RAW=$(raw_for "$LOG")
	nohup sh -c "python3 '$REPO/$S' -o '$RAW' -c '$HOST/cmd.txt' -t '${WATCH_T:-420}' -p 120; $(finish_capture "$RAW" "$LOG")" > "$HOST/watch.out" 2>&1 &
fi
nap 2
R=$("$RSSH" "sh -s handoff $SUM bfefb000 bff7b000 wfe bide:tzwdt-state.txt" < $D/loader-stage.sh 2>&1 | grep -E "VERDICT|REFUSED|ABORT" | cut -c1-60)
echo "$R"
date
# If the loader did not launch the handoff, BB10 is still running with the PMIC watchdog off: switch
# it back on the way the boot chooser does (-e never returns, so the process is killed after 3 s).
# Decided by the loader's verdict only: right after LAUNCHED, BB10 can still answer for a few
# seconds, and switching the watchdog on then would bite the kernel that is starting.
if ! echo "$R" | grep -q LAUNCHED; then
	"$RSSH" "cd /var/rootdata/bb2droid; rm -f .wdpid; ( /proc/boot/watchdog -e 4 > /dev/null 2>&1 < /dev/null & print -r - \$! > .wdpid ); sleep 3; [ -s .wdpid ] && kill \$(cat .wdpid) 2>/dev/null; rm -f .wdpid; ./physmem-read.r$NH ssbi 2b1 1 2>&1 | grep 'reg ='" </dev/null
	echo "the loader did not launch the handoff; PMIC watchdog switched back on (expect 0xc6 above)"
	exit 1
fi
