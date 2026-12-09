#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# boot-chooser.sh - the boot chooser: the BB10-side service that decides, once BB10 has booted, whether the phone stays on
# BB10 or is handed over to Android. Runs in a BB10 (QNX) root shell.
#
# Location: /var/addons/bb2droid/data/boot-chooser.sh. It is listed in data/trusted, so AutoRoot's btool registers it as
#   trusted at every boot.
#   At boot /var/addons/bb2droid/init/start.sh starts `boot` and `serve` detached (btool context, uid 0).
# By hand (root shell, after installation): sh /var/addons/bb2droid/data/boot-chooser.sh <command>
#   status              settings, state, tools, bundle, card, battery, lock, app channel (changes nothing)
#   probe               read only: buttons, brightness, lock (both paths), battery, card, TrustZone timer, panel reset
#                       line, reset cause codes
#   dialog-test [s]     show only the chooser and print the answer (no handoff; settings and the failure count stay)
#   wait-test [s]       test only the progress window (time-left updates, hide, cancel)
#   toast-test          one toast
#   wake-test           wake the screen, reading brightness and the panel reset line (0x00801614) before and after
#   set <key> <value>   change one setting (validated). Examples: set default bbos, set armed 1
#   disable | enable    turn off (state/disable, drop the privileged and physical-memory tools from the trust list,
#                       stop serve) / turn on
#   cancel              cancel a wait in progress (this boot stays on BB10)
#   reset               failure count 0, clear the attempt record and the autostart hook's start count
#   ok                  record the last Android boot as a success (failure count 0)
#   log [lines]         tail of boot.log (60 lines by default)
#   go                  take the Android path now, without the chooser (a rehearsal when armed=0).
#                       Over SSH, start it detached:
#                       trap "" HUP; ( sh .../boot-chooser.sh go >> /var/addons/bb2droid/state/boot.log 2>&1 < /dev/null & )
#   serve-restart       restart the app channel (serve): right after installation, after enable
#   boot | serve        (start.sh only) the boot flow / the resident loop that waits for app requests
#   hook-confirm        (start.sh only) the autostart hook's failsafe: after HOOK_OK_S seconds of BB10 running, the hook's
#                       start count is deleted (bb10/autostart-hook/README.md)
#
# Boot flow (boot): security check (root-only folders) -> settle_s pause -> verdict on the previous attempt (card markers
#   count only with the secret token) -> lock state (navigator/state isDeviceLocked: wait while locked; never proceed
#   automatically when unknown) -> preflight (sha256 of tools and bundle, trust, card signature, battery) -> chooser as a
#   BB10 system dialog -> done if BB10.
#   If Android: raise the failure count first and sync -> handoff-loader info (+ self-tests, once per executable cksum) -> reserve
#   preserved memory bb2droid_trace and bb2droid_park -> (recheck bundle and handoff-loader sha256) handoff --check -> wait for the first stock
#   TrustZone watchdog pet (progress window) -> tzwdt-state export (MATCH, left_s >= min_left_export, result copied to a
#   root-only place) -> (recheck) handoff --dry -> wake the screen, panel 0x3 -> watchdog -d 4, SSBI 0x2b1 = 0x46 ->
#   start reading the card -> (recheck) (only when armed=1) handoff-loader handoff.
#   With armed=0 it stops just before that and undoes everything (rehearsal).
# App (serve): the boot chooser app (uid 100, its own gid) writes requests to /pps/services/bb2droid/request
#   (root:<app gid> 0620). Requests of the full-screen app: hello refresh seen go cancel set reset choose. Each is checked
#   here for format, allow-list and value range; for go, the detached "go app" process takes the Android path only after
#   it has checked the lock (notLocked only), battery, tools, bundle sha256 and card again.
#   Progress (step, times, seconds left, recent log, result) is written to status (root:<app gid> 0640) by st_put. While the app is in front (state/app.fg) no
#   progress window or final notice dialog is shown: the app screen carries the same content.
#
# Writes to: /var/addons/bb2droid (installed files data/, start-up init/, state state/ - all 0700 root),
#   /pps/services/bb2droid (app channel), /var/rootdata/bb2droid/chooser-tzwdt.txt (tzwdt-state accepts only that folder; the file
#   is copied to state/ and deleted at once), the markers on card partition 1 (writes B2DTRY.TXT; deletes B2DOK.TXT,
#   B2DNEXT.TXT, B2DTRY.TXT); deletes the autostart hook's start count /var/rootdata/bb2droid-autostart-hook.count.
#   Nothing trusted is kept under the mode-777 /var/rootdata.
#   Never writes to the boot areas, OS slots, qcnv or the eMMC. What handoff-loader, pmem-object and physmem-read do is described in
#   their own READMEs.
# QNX shell limits: no printf, head, tr, od, xargs, find, grep -o, sed -E, $((0x..)). sleep is /usr/bin/sleep.
# Output: every line starts with "<time> ". start.sh appends the output of boot and serve to state/boot.log.

main() {
PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:/base/bin
umask 077

A=/var/addons/bb2droid
S=$A/state
RUNDIR=/var/rootdata/bb2droid
DLG=/pps/services/dialog/system-control
NAVC=/pps/system/navigator/control
NAVST=/pps/services/navigator/state
BTN=/pps/system/buttons/status
BATT=/pps/services/BattMgr/status
DISP=/pps/services/backlight/display0/state
AUTOC=/pps/services/automation/navigator/control
AUTOO=/pps/services/automation/navigator/output
CH=/pps/services/bb2droid
PPSW='?wait,delta'
PPSNP='?nopersist'
APPS=/apps
APPOWNER=89
APPID=org.bb2droid.bootchooser
SDDEV=/dev/emmc/sd0
SDMNT=/accounts/1000/removable/sdcard
PT=/proc/boot/pathtrust
WDOG=/proc/boot/watchdog
SLEEP=/usr/bin/sleep
RESETINFO=/tmp/reset_info.txt
URND=/dev/urandom
# the autostart hook's start count (written by the hook as the stock app's user, only ever deleted here) and the time
# BB10 has to keep running after the boot chain reached this add-on for its start to count as healthy
HOOKC=/var/rootdata/bb2droid-autostart-hook.count
HOOK_OK_S=600
TEST=0
DLGMOCK=
# Hooks for the host test (host-test.sh) only. The installed copy (called from under /var/addons/) ignores these variables.
case $0 in
/var/addons/*) ;;
*)
	if [ "${BB2DROID_CHOOSER_TEST:-0}" = 1 ]; then
		TEST=1
		PATH=${BB2DROID_CHOOSER_PATH:-$PATH}
		A=${BB2DROID_CHOOSER_A:-$A}; S=${BB2DROID_CHOOSER_S:-$A/state}; RUNDIR=${BB2DROID_CHOOSER_RUNDIR:-$RUNDIR}
		DLG=${BB2DROID_CHOOSER_DLG:-$DLG}; NAVC=${BB2DROID_CHOOSER_NAVC:-$NAVC}; NAVST=${BB2DROID_CHOOSER_NAVST:-$NAVST}; BTN=${BB2DROID_CHOOSER_BTN:-$BTN}
		BATT=${BB2DROID_CHOOSER_BATT:-$BATT}; DISP=${BB2DROID_CHOOSER_DISP:-$DISP}
		AUTOC=${BB2DROID_CHOOSER_AUTOC:-$AUTOC}; AUTOO=${BB2DROID_CHOOSER_AUTOO:-$AUTOO}
		CH=${BB2DROID_CHOOSER_CH:-$CH}; PPSW=; PPSNP=; APPS=${BB2DROID_CHOOSER_APPS:-$APPS}; APPOWNER=${BB2DROID_CHOOSER_APPOWNER:-$APPOWNER}
		SDDEV=${BB2DROID_CHOOSER_SDDEV:-$SDDEV}; SDMNT=${BB2DROID_CHOOSER_SDMNT:-$SDMNT}
		PT=${BB2DROID_CHOOSER_PT:-$PT}; WDOG=${BB2DROID_CHOOSER_WDOG:-$WDOG}; SLEEP=${BB2DROID_CHOOSER_SLEEP:-$SLEEP}
		RESETINFO=${BB2DROID_CHOOSER_RESETINFO:-$RESETINFO}; URND=${BB2DROID_CHOOSER_URND:-$URND}; HOOKC=${BB2DROID_CHOOSER_HOOKC:-$HOOKC}
		# dialog mock: sent messages are appended to $DLGMOCK/req; replies are read from $DLGMOCK/resp, which is then deleted
		DLGMOCK=${BB2DROID_CHOOSER_DLGMOCK:-}
	fi
	;;
esac
export PATH

DATA=$A/data
# own path, for calling itself as a child process (serve -> go app, serve-restart). On the phone only the installed copy
SELF=$DATA/boot-chooser.sh
[ "$TEST" = 1 ] && SELF=$0
CPU=$DATA/handoff-loader
PMEM=$DATA/pmem-object
BIDE=$DATA/tzwdt-state
PHYS=$DATA/physmem-read
SUM=$DATA/sha256-file
SUMS=$DATA/sums
CFG=$S/settings
STEPS=$S/steps.log
CPULOG=$S/handoff.log
BUNDLE=$S/boot.bundle
BIDES=$S/tzwdt.txt
MKEY=$S/marker.key
APPF=$S/app
BIDEF=$RUNDIR/chooser-tzwdt.txt
NL='
'

say() { print -r - "$(now) $*"; }
now() { date '+%Y-%m-%d %H:%M:%S'; }
epoch() { date -t 2>/dev/null; }
sum_of() { cksum < "$1" 2>/dev/null | awk '{print $1 ":" $2}'; }
boot_of() { pidin info 2>/dev/null | awk '{ for (i = 1; i <= NF; i++) if ($i ~ /^BootTime:/) { s = $(i + 1); for (j = i + 2; j <= NF; j++) s = s "_" $j; print s; exit } }'; }
# no leading zeros except "0" itself (pdksh arithmetic reads 08 and 09 as octal and stops)
is_uint() { case $1 in "" | *[!0-9]*) return 1 ;; 0) return 0 ;; 0*) return 1 ;; esac; [ ${#1} -le 7 ]; }
in_rng() { is_uint "$1" && [ "$1" -ge "$2" ] && [ "$1" -le "$3" ]; }
is_hex8() { case $1 in [0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]) return 0 ;; esac; return 1; }
is_epoch() { case $1 in "" | *[!0-9]* | 0*) return 1 ;; esac; [ ${#1} -le 12 ]; }
is_hex64() { case $1 in "" | *[!0-9a-f]*) return 1 ;; esac; [ ${#1} = 64 ]; }
# pid file = "<pid> <BootTime>". A file from a previous boot (the pid may be reused after a reboot) counts as not alive
pid_of() { awk 'NR == 1 { print $1 }' "$1" 2>/dev/null; }
alive() {
	[ -s "$1" ] || return 1
	al_p=$(awk 'NR == 1 { print $1 " " $2 }' "$1" 2>/dev/null)
	[ "${al_p#* }" = "$BOOT" ] || return 1
	kill -0 "${al_p%% *}" 2>/dev/null
}

# value of one attribute of a PPS object. $1 file, $2 attribute name
pps_get() {
	[ -r "$1" ] || return 0
	cat "$1" 2>/dev/null | pps_attr "$2"
}
# one attribute from PPS text on standard input (the value of "[n]name:type:value")
pps_attr() {
	awk -v k="$1" '{
		l = $0
		if (substr(l, 1, 1) == "[") { b = index(l, "]"); if (b > 0) l = substr(l, b + 1) }
		i = index(l, ":"); if (i == 0) next
		if (substr(l, 1, i - 1) != k) next
		r = substr(l, i + 1); j = index(r, ":"); print substr(r, j + 1); exit
	}'
}

# last line starting with the prefix
last_line() { awk -v p="$2" 'index($0, p) == 1 { v = $0 } END { print v }' "$1" 2>/dev/null; }
# value of "key=value" within one line (up to the next blank)
field() { print -r - "$1" | awk -v k="$2" '{ for (i = 1; i <= NF; i++) if (index($i, k) == 1) { print substr($i, length(k) + 1); exit } }'; }
# value from a key=value file
kv() { [ -r "$1" ] || return 0; awk -v k="$2" '{ i = index($0, "="); if (i > 1 && substr($0, 1, i - 1) == k) v = substr($0, i + 1) } END { print v }' "$1"; }

# ---------------------------------------------------------------- permissions (root of trust)
# Everything trusted lives under /var/addons/bb2droid (0700 root). Owner and mode are checked with ls -ldn before use,
#   because /var/rootdata is mode 777 and anything kept there could be replaced by any process.
perm_of() { ls -ldn "$1" 2>/dev/null | awk 'NR == 1 { print $1 " " $3 " " $4 }'; }
# root-only directory: owned by root, drwx------, no ACL (a '+' after the mode does not match)
sec_dir() {
	sd_p=$(perm_of "$1")
	case $sd_p in "drwx------ 0 "*) return 0 ;; esac
	SEC_WHY="permissions of $1 are ${sd_p:-missing} (must be drwx------ root)"; return 1
}
# directory owned by root, not group/other writable, no ACL (/var/rootdata/bb2droid = 0755 root)
sec_dir_nw() {
	sd_p=$(perm_of "$1")
	case $sd_p in d????[!w]??[!w]?" 0 "*) return 0 ;; esac
	SEC_WHY="permissions of $1 are ${sd_p:-missing} (must be root-owned, not group/other writable)"; return 1
}
# regular file owned by root, not group/other writable, no ACL
sec_file() {
	sf_p=$(perm_of "$1")
	case $sf_p in -????[!w]??[!w]?" 0 "*) return 0 ;; esac
	SEC_WHY="permissions of $1 are ${sf_p:-missing} (must be a root-owned file, not group/other writable)"; return 1
}
# The run folder /var/rootdata/bb2droid (the only folder tzwdt-state writes to): owned by root and write-protected, and its parent (/var/rootdata) must be in
# a state where nobody else can rename the run folder away (not group/other writable, or sticky). On a stock phone /var/rootdata is
# drwxrwxrwx without the sticky bit: left like that, someone could swap the folder before tzwdt-state writes and plant a
# symlink, making root truncate an arbitrary file.
rundir_safe() {
	sec_dir_nw "$RUNDIR" || return 1
	ts_par=${RUNDIR%/*}
	ts_p=$(perm_of "$ts_par")
	case $ts_p in
	d????????[tT]" 0 "*) return 0 ;;
	d????[!w]??[!w]?" 0 "*) return 0 ;;
	esac
	SEC_WHY="$ts_par is ${ts_p:-missing}: world-writable without the sticky bit, so the run folder could be swapped (as root: chmod +t $ts_par)"
	return 1
}
base_ok() {
	for bd in "$A" "$DATA" "$A/init" "$S"; do sec_dir "$bd" || return 1; done
	return 0
}

# ---------------------------------------------------------------- integrity (sha256 = data/sha256-file)
# data/sums (written only by the installer, 0600): name=<sha256>:<size>. sha256-file itself is sha256-file=<cksum>:<size> (+ trust).
# sha256-file runs only once its trust registration is confirmed (trying to execute an untrusted file blocks that file for the rest of the boot)
sum_ready() { [ -x "$SUM" ] && "$PT" -t "$SUM" > /dev/null 2>&1; }
sha_of() { sum_ready || return 0; "$SUM" "$1" 2>/dev/null < /dev/null | awk '$1 == "SHA256FILE" && index($2, "sha256=") == 1 && index($3, "size=") == 1 { print substr($2, 8) ":" substr($3, 6) }'; }
sum_ok() {
	SUM_WHY=
	[ -f "$SUM" ] || { SUM_WHY="tool sha256-file is missing"; return 1; }
	sec_file "$SUM" || { SUM_WHY=$SEC_WHY; return 1; }
	sec_file "$SUMS" || { SUM_WHY=$SEC_WHY; return 1; }
	sk_w=$(kv "$SUMS" sha256-file)
	[ -n "$sk_w" ] && [ "$(sum_of "$SUM")" = "$sk_w" ] || { SUM_WHY="tool sha256-file cksum $(sum_of "$SUM") != installed ${sk_w:-none}"; return 1; }
	"$PT" -t "$SUM" > /dev/null 2>&1 || { SUM_WHY="tool sha256-file is not trusted (pathtrust)"; return 1; }
	return 0
}
# name path: is it a root file whose sha256:size equals the value in sums
vf() {
	VF_WHY=
	sec_file "$2" || { VF_WHY=$SEC_WHY; return 1; }
	vf_w=$(kv "$SUMS" "$1")
	is_hex64 "${vf_w%%:*}" || { VF_WHY="$1 has no sha256 in sums"; return 1; }
	vf_h=$(sha_of "$2")
	[ -n "$vf_h" ] && [ "$vf_h" = "$vf_w" ] || { VF_WHY="$1 sha256 ${vf_h:-unreadable} != installed $vf_w"; return 1; }
	return 0
}

# ---------------------------------------------------------------- settings
# If a key appears more than once, the last line wins.
cfg_raw() {
	[ -r "$CFG" ] || return 0
	awk -v k="$1" '
		/^[ \t]*#/ { next }
		{
			i = index($0, "="); if (i < 2) next
			kk = substr($0, 1, i - 1); gsub(/[ \t]/, "", kk)
			if (kk != k) next
			vv = substr($0, i + 1); j = index(vv, "#"); if (j > 0) vv = substr(vv, 1, j - 1)
			gsub(/[ \t\r]/, "", vv); last = vv; seen = 1
		}
		END { if (seen) print last }' "$CFG" 2>/dev/null
}
cfg_num() { # variable key min max default
	v=$(cfg_raw "$2")
	if [ -n "$v" ] && ! in_rng "$v" "$3" "$4"; then CFG_BAD="$CFG_BAD $2=$v"; v=; fi
	[ -n "$v" ] || v=$5
	eval "$1=\$v"
}
cfg_word() { # variable key default allowed-values...
	cw_var=$1; cw_key=$2; cw_def=$3; shift 3
	v=$(cfg_raw "$cw_key"); cw_ok=0
	for a in "$@"; do [ "$v" = "$a" ] && cw_ok=1; done
	if [ $cw_ok = 0 ]; then [ -n "$v" ] && CFG_BAD="$CFG_BAD $cw_key=$v"; v=$cw_def; fi
	eval "$cw_var=\$v"
}
load_cfg() {
	CFG_BAD=
	cfg_word DEFAULT default android android bbos ask
	cfg_word CAUTO auto 1 1 0
	cfg_word BOOT_DIALOG boot_dialog 1 1 0
	cfg_num COUNTDOWN countdown 3 120 10
	cfg_word SKIPKEY skip_key bid_minus bid_minus bid_plus none
	cfg_word ARMED armed 0 0 1
	v=$(cfg_raw pmem); is_hex8 "$v" || { [ -n "$v" ] && CFG_BAD="$CFG_BAD pmem=$v"; v=bfefb000; }; PMEM_PA=$v
	v=$(cfg_raw park); is_hex8 "$v" || { [ -n "$v" ] && CFG_BAD="$CFG_BAD park=$v"; v=bff7b000; }; PARK_PA=$v
	cfg_num MAX_FAILS max_fails 1 9 2
	cfg_num QUICK_FAIL_S quick_fail_s 0 86400 1500
	cfg_word SELFTEST selftest once once boot
	cfg_num MIN_LEFT_EXPORT min_left_export 420 480 455
	cfg_num LAUNCH_MIN_LEFT launch_min_left 60 480 420
	cfg_num TZ_CYCLES tz_cycles 1 3 2
	cfg_num SETTLE_S settle_s 0 300 25
	cfg_num ASK_TIMEOUT ask_timeout 10 3600 600
	cfg_num MIN_BATTERY min_battery 0 100 15
	cfg_num SD_PREFETCH_S sd_prefetch_s 1 10 2
	cfg_num DRY_TRIES dry_tries 1 5 3
	cfg_word COUNTDOWN_UPDATE countdown_update 1 1 0
	cfg_num UNLOCK_WAIT_S unlock_wait_s 10 3600 900
	cfg_num CONFIRM_TIMEOUT confirm_timeout 10 300 60
	cfg_word DIALOG_ICON dialog_icon 0 0 1
	# confirmation after the app's Start Android: app = only the confirmation on the app screen, system = once more with a system dialog (which an app cannot imitate)
	cfg_word GO_CONFIRM go_confirm app app system
	# at the boot choice, launch the app so the choice is made on its screen (1). If the app is not in front within 6 s, the dialog is used
	cfg_word BOOT_APP boot_app 0 0 1
	# the legacy value default=ask means "automatic start off"
	AUTO_CFG=$CAUTO; [ "$DEFAULT" = ask ] && { AUTO_CFG=0; DEFAULT=bbos; }
	[ -n "$CFG_BAD" ] && say "config: rejected values (defaults used):$CFG_BAD"
	return 0
}
# change one key atomically (drop every old line of that key, append the new line)
cfg_set() {
	sec_dir "$S" || return 1
	{
		[ -r "$CFG" ] && awk -v k="$1" '{ i = index($0, "="); kk = (i > 1) ? substr($0, 1, i - 1) : ""; gsub(/[ \t]/, "", kk); if (kk != k) print }' "$CFG"
		print -r - "$1=$2"
	} > "$CFG.new" && chmod 600 "$CFG.new" && mv -f "$CFG.new" "$CFG" && sync
}

# ---------------------------------------------------------------- state
get_fails() { gf=0; [ -r "$S/fails" ] && gf=$(cat "$S/fails" 2>/dev/null); is_uint "$gf" || gf=0; print -r - "$gf"; }
put_fails() { print -r - "$1" > "$S/fails.new" && mv -f "$S/fails.new" "$S/fails"; sync; }
result() { print -r - "t=$(now) boot=$BOOT $*" > "$S/last.new" && mv -f "$S/last.new" "$S/last"; print -r - "t=$(now) boot=$BOOT $*" >> "$S/history"; sync; }

ATT_ON=0
ATT_NONCE=
att_write() {
	{
		print -r - "stage=$1"
		print -r - "epoch=$ATT_EPOCH"
		print -r - "launch_epoch=$ATT_LAUNCH"
		print -r - "fails_before=$ATT_FB"
		print -r - "nonce=$ATT_NONCE"
		print -r - "boot=$BOOT"
		print -r - "t=$(now)"
	} > "$S/attempt.new" && mv -f "$S/attempt.new" "$S/attempt"
	sync
}
# a new nonce per attempt (the card marker tokens are bound to it): sha256 of 32 bytes of urandom, via sha256-file
new_nonce() {
	sum_ready || return 1
	for nn_src in "$URND" /dev/random; do
		nn=$("$SUM" -n 32 "$nn_src" 2>/dev/null < /dev/null | awk '$1 == "SHA256FILE" && index($2, "sha256=") == 1 { print substr($2, 8) }')
		is_hex64 "$nn" && { print -r - "$nn"; return 0; }
	done
	return 1
}
# The moment Android is chosen, before any risky step: failure count +1 and the attempt record go to disk.
att_begin() {
	ATT_FB=$(get_fails); ATT_EPOCH=$(epoch); ATT_LAUNCH=
	ATT_NONCE=$(new_nonce) || { ATT_NONCE=; say "could not make a nonce (a success marker on the card cannot be accepted)"; }
	put_fails $((ATT_FB + 1)); ATT_ON=1; att_write safe:start
}
att_stage() { [ "$ATT_ON" = 1 ] && att_write "$1"; return 0; }
# Only after a safe retreat within this boot (the phone is alive): restore the count and delete the record.
att_undo() { [ "$ATT_ON" = 1 ] || return 0; put_fails "$ATT_FB"; rm -f "$S/attempt"; sync; ATT_ON=0; }

# ---------------------------------------------------------------- running tools (with a time limit)
# run_tool <seconds> <name> <command...>: output goes to $S/out.<name> (OUTF), exit code to RC (137 on timeout).
run_tool() {
	rt_tmo=$1; OUTF=$S/out.$2; shift 2
	rm -f "$S/.rc" "$S/.pid" "$OUTF"
	(
		"$@" > "$OUTF" 2>&1 < /dev/null &
		rt_cp=$!
		print -r - "$rt_cp" > "$S/.pid"
		wait $rt_cp
		print -r - "$?" > "$S/.rc"
	) 5<&- 6<&- < /dev/null > /dev/null 2>&1 &
	rt_sp=$!
	rt_w=0
	while [ ! -s "$S/.rc" ] && [ $rt_w -lt $rt_tmo ]; do
		$SLEEP 1
		rt_w=$((rt_w + 1))
	done
	if [ -s "$S/.rc" ]; then
		RC=$(cat "$S/.rc")
		wait $rt_sp 2>/dev/null
	else
		# a process stopped with interrupts masked does not even get SIGKILL. Do not wait for it.
		[ -s "$S/.pid" ] && kill -9 "$(cat "$S/.pid")" 2>/dev/null
		RC=137
	fi
	rm -f "$S/.rc" "$S/.pid"
}
show_out() { [ -f "$OUTF" ] && awk '{ print "    " $0 }' "$OUTF"; }

# One handoff-loader step. A table change in progress (REFUSED-TABLE-UNSTABLE, rc 3) means it backed out before entering the critical section, so it is retried up to 3 times.
# Steps without masking (info, mmucycle1, check) retry rc 3 and 4 up to 3 times (the first mmucycle1 run sometimes reports verify_bad_words).
cpu_step() { # name timeout handoff-loader-arguments...
	cs_name=$1; cs_tmo=$2; shift 2
	cs_try=1
	while :; do
		say "step $cs_name begin try=$cs_try: handoff-loader -l $CPULOG $*"
		run_tool "$cs_tmo" "$cs_name" "$CPU" -l "$CPULOG" "$@"
		show_out
		RES=$(last_line "$OUTF" "LOADER RESULT")
		say "step $cs_name end rc=$RC ${RES:-(no RESULT line)}"
		[ "$RC" = 0 ] && break
		[ $cs_try -ge 3 ] && break
		case $cs_name:$RC in
		info:3 | info:4 | mmucycle1:3 | mmucycle1:4 | check:3 | check:4) ;;
		*:3) case $RES in *REFUSED-TABLE-UNSTABLE*) ;; *) break ;; esac ;;
		*) break ;;
		esac
		cs_try=$((cs_try + 1))
	done
	[ "$RC" = 0 ] && print -r - "pass $cs_name bin=$CPUSUM boot=$BOOT t=$(now)" >> "$STEPS"
	[ "$RC" = 0 ]
}
# Record that a step passed with this executable (cksum): this script's steps.log, or the handoff-steps.log that the loader's loader-stage.sh writes when the steps are run by hand (same cksum = same code).
# handoff-steps.log is under the mode-777 /var/rootdata, so it is trusted only when the run folder and that file are root-owned and write-protected.
st_passed() {
	awk -v n="$1" -v b="bin=$CPUSUM" '$1 == "pass" && $2 == n && $3 == b { f = 1 } END { exit f ? 0 : 1 }' "$STEPS" 2>/dev/null && return 0
	rundir_safe && sec_file "$RUNDIR/handoff-steps.log" || return 1
	awk -v n="name=$1" -v b="bin=$CPUSUM" '$1 == "LOADER" && $2 == "step" && $3 == "end" && $4 == n && $5 == "rc=0" && $6 == b { f = 1 } END { exit f ? 0 : 1 }' "$RUNDIR/handoff-steps.log" 2>/dev/null
}

# ---------------------------------------------------------------- dialogs (BB10 system dialog PPS)
# Protocol of /pps/services/dialog/system-control, the object the stock shell scripts and libbps
#   (dialog_show/update/cancel) talk to: write a message, then read the reply from the same descriptor (polled once a
#   second with `cat <&5`). Buttons carry a "context" and the reply names the pressed one in
#   resp_obj.responseBtnContext. Toasts use the class ToastBase.
#   show   = msg::show / id::<id> / dat:json:{"className":..,"desc_obj":{..}}   (err if the same id is still alive -> a new id for every show)
#   update = msg::update / dat:json:{"id":"<id>","desc_obj":{..}}                (no reply on success, err::dialog not found for an unknown id)
#   cancel = msg::cancel / dat:json:{"id":"<id>"}                                  (no reply)
#   button reply = dat:json:{"resp_obj":{..,"responseBtnContext":"..",..}} / id::<id> / res::show (the server then closes it itself)
#   When the navigator closes it: err::dialog cancelled by navigator. The back key, a timeout and cancel give no reply.
# An app cannot write to this object (stock pps.conf: services/dialog/system-control 89:0 0660 plus ACLs for a few system uids).
# One descriptor (5) stays open: messages go out on it and replies are read from it. Closing it may make the server drop that connection's dialogs (assumed).
DLG_ON=0
DLG_SHAPE=full
DLG_SEQ=0
dlg_open() {
	[ "$DLG_ON" = 1 ] && return 0
	[ -n "$DLGMOCK" ] && { DLG_ON=1; return 0; }
	[ -e "$DLG" ] || { say "dialog: $DLG is missing"; return 1; }
	exec 5<> "$DLG" || { say "dialog: could not open $DLG"; return 1; }
	DLG_ON=1
}
dlg_close() { [ "$DLG_ON" = 1 ] && [ -z "$DLGMOCK" ] && exec 5<&-; DLG_ON=0; }
# finishing: keep the descriptor open for $1 seconds (or until the reply for id $2) so a notice or toast stays visible, then close it, delete run.pid and exit
finish() { dlg_hold "${1:-0}" "$2"; [ "$(pid_of "$S/run.pid")" = "$$" ] && rm -f "$S/run.pid"; exit 0; }
dlg_write() { # message (lines joined with NL) - one print = one write
	dlg_open || return 1
	if [ -n "$DLGMOCK" ]; then [ -f "$DLGMOCK/noshow" ] && return 1; print -r - "$1${NL}----" >> "$DLGMOCK/req"; return 0; fi
	print -r - "$1" >&5 2>/dev/null || { say "dialog: write failed: $1"; return 1; }
	return 0
}
# a new dialog id. $1 = prefix. Result in DLG_ID
dlg_newid() { DLG_SEQ=$((DLG_SEQ + 1)); DLG_ID="$1_$$_$DLG_SEQ"; }
# show: $1 = id, $2 = className, $3 = desc_obj JSON
dlg_show() { dlg_write "msg::show${NL}id::$1${NL}dat:json:{\"className\":\"$2\",\"desc_obj\":$3}"; }
# update: part of the desc_obj of an open dialog. Not sent when countdown_update=0
dlg_update() { [ "$COUNTDOWN_UPDATE" = 1 ] || return 0; dlg_write "msg::update${NL}dat:json:{\"id\":\"$1\",\"desc_obj\":$2}"; }
dlg_cancel() { [ -n "$1" ] && dlg_write "msg::cancel${NL}dat:json:{\"id\":\"$1\"}"; }
# If there is a reply: it goes to DLG_REPLY and the result is 0. DR_CTX button context, DR_CHK 1=checked, DR_ID, DR_RES, DR_ERR error text,
#   DR_GONE 1=that dialog no longer exists (update answered not found, or the navigator closed it)
dlg_poll() {
	DLG_REPLY=; DR_CTX=; DR_CHK=0; DR_ERR=; DR_GONE=0; DR_ID=; DR_RES=
	[ "$DLG_ON" = 1 ] || return 1
	if [ -n "$DLGMOCK" ]; then
		[ -s "$DLGMOCK/resp" ] && { DLG_REPLY=$(cat "$DLGMOCK/resp"); rm -f "$DLGMOCK/resp"; }
	else
		DLG_REPLY=$(cat <&5 2>/dev/null)
	fi
	[ -n "$DLG_REPLY" ] || return 1
	print -r - "$DLG_REPLY" | awk '{ print "    dialog< " $0 }'
	DR_CTX=$(print -r - "$DLG_REPLY" | awk '{ i = index($0, "\"responseBtnContext\":\""); if (i) { r = substr($0, i + 22); j = index(r, "\""); print substr(r, 1, j - 1); exit } }')
	DR_ID=$(print -r - "$DLG_REPLY" | awk 'index($0, "id::") == 1 { v = substr($0, 5) } END { print v }')
	DR_RES=$(print -r - "$DLG_REPLY" | awk 'index($0, "res::") == 1 { v = substr($0, 6) } END { print v }')
	print -r - "$DLG_REPLY" | awk 'index($0, "\"checkboxChecked\":true") { f = 1 } END { exit f ? 0 : 1 }' && DR_CHK=1
	DR_ERR=$(print -r - "$DLG_REPLY" | awk 'index($0, "err::") == 1 { print substr($0, 6); exit }')
	case $DR_ERR in
	*"not found"* | *"cancelled by navigator"*) DR_GONE=1 ;;
	esac
	return 0
}
# keep the descriptor open while a notice or toast is visible: for $1 seconds, or until the button reply for $2 (id) arrives
dlg_hold() {
	dh_n=$1
	while [ "$dh_n" -gt 0 ]; do
		if dlg_poll && [ -n "$2" ] && [ "$DR_ID" = "$2" ] && { [ -n "$DR_CTX" ] || [ "$DR_GONE" = 1 ]; }; then break; fi
		$SLEEP 1
		dh_n=$((dh_n - 1))
	done
	dlg_close
}
# text from outside going into a JSON string (log and result text): quotes, backslashes and control characters are removed
j_esc() { print -r - "$1" | awk '{ gsub(/[\\"]/, "_"); gsub(/[\001-\037]/, " "); printf "%s", $0 }'; }
# button JSON. $1.. = "context=label" pairs. Keys as in libbps dialog_add_button (label, enabled, context, visible)
j_buttons() {
	jb=
	for p in "$@"; do
		jb="$jb${jb:+,}{\"label\":\"${p#*=}\",\"enabled\":true,\"context\":\"${p%%=*}\",\"visible\":true}"
	done
	print -r - "[$jb]"
}
# desc_obj of an AlertDialog. title text button-JSON default-button-index(may be empty) checkbox-label(may be empty) checked(true|false)
# buttonLimit = buttons per row (BPS dialog_set_button_limit: "number of buttons allowed per row", default 2).
#   Always the number of buttons (one row).
# icon: the icon property of AlertDialog (an image URL). The app icon file is added only when dialog_icon=1.
# With DLG_SHAPE=plain only the keys the stock scripts use are sent (titleText, messageText, buttons, buttonLimit, groupId)
j_alert() {
	ja_x=
	ja_n=$(print -r - "$3" | awk '{ print gsub(/"context":/, "") }')
	if [ "$DLG_SHAPE" = full ]; then
		[ -n "$4" ] && ja_x="$ja_x,\"defaultButtonIndex\":$4"
		[ -n "$5" ] && ja_x="$ja_x,\"checkboxLabel\":\"$5\",\"checkboxEnabled\":true,\"checkboxChecked\":${6:-false}"
		[ -n "$JA_ICON" ] && ja_x="$ja_x,\"icon\":\"$JA_ICON\""
	fi
	print -r - "{\"buttonLimit\":${ja_n:-2},\"titleText\":\"$1\",\"messageText\":\"$2\",\"buttons\":$3$ja_x,\"groupId\":null}"
}
JA_ICON=
# app icon URL (only with the setting dialog_icon=1). Whether the dialog service can read /apps/<dname>/native is not confirmed on a phone
app_icon_url() {
	JA_ICON=
	[ "$DIALOG_ICON" = 1 ] || return 0
	ai_dn=$(kv "$APPF" dname)
	case $ai_dn in "$APPID".testDev_*) ;; *) return 0 ;; esac
	case $ai_dn in *[!A-Za-z0-9._]*) return 0 ;; esac
	JA_ICON="file://$APPS/$ai_dn/native/icon.png"
}
j_toast() { print -r - "{\"messageText\":\"$1\",\"groupId\":null,\"priority\":true,\"position\":\"middleCenter\"}"; }

# toast (shows briefly, then disappears). The descriptor stays open (the caller closes it, or dlg_hold)
toast() { say "toast: $1"; dlg_newid chooser_toast; dlg_show "$DLG_ID" ToastBase "$(j_toast "$1")"; }
# notice with a single OK button. $1 text, $2 title (default "Boot Chooser"). The id goes to INFO_ID. To wait until it is closed: dlg_hold <seconds> "$INFO_ID"
dlg_info() {
	say "info: ${2:-Boot Chooser}: $1"
	dlg_newid chooser_info; INFO_ID=$DLG_ID
	dlg_show "$INFO_ID" AlertDialog "$(j_alert "${2:-Boot Chooser}" "$1" "$(j_buttons "ok=OK")" 0 "")"
}
# failure reason (English, as in the log) -> two lines for the user: UF_CAUSE (the cause), UF_DO (what to do). The full reason is in boot.log and Details
ui_fail() {
	case $1 in
	*ancel*) UF_CAUSE="The switch was cancelled."; UF_DO="BB10 stays on." ;;
	*"handoff folder"* | *"sticky bit"*) UF_CAUSE="A system folder (/var/rootdata) is not protected."; UF_DO="As root, run: chmod +t /var/rootdata" ;;
	*"SD card"*) UF_CAUSE="The Android SD card was not found."; UF_DO="Insert the Android card and try again." ;;
	*"is locked"*) UF_CAUSE="The phone is locked."; UF_DO="Unlock it and try again." ;;
	*attery*) UF_CAUSE="The battery is too low ($(j_esc "$1"))."; UF_DO="Charge the phone and try again." ;;
	*"kernel bundle"*) UF_CAUSE="The Android kernel bundle failed its check."; UF_DO="Reinstall it from the computer (bb10/boot-chooser/install.sh)." ;;
	*"tool "* | *ermissions*) UF_CAUSE="The switch tools failed their check."; UF_DO="Reinstall Boot Chooser from the computer (bb10/boot-chooser/install.sh)." ;;
	*screen*) UF_CAUSE="The screen turned off before the switch."; UF_DO="Keep the screen on and try again." ;;
	*TrustZone*) UF_CAUSE="TrustZone timing did not line up."; UF_DO="Try again in a few minutes." ;;
	*"memory reservation"*) UF_CAUSE="The memory reservation did not match."; UF_DO="Restart BB10 and try again." ;;
	*watchdog*) UF_CAUSE="The hardware watchdog could not be paused."; UF_DO="Restart BB10 and try again." ;;
	*"self-test"* | *CPU1*) UF_CAUSE="A handoff self-test failed."; UF_DO="BB10 stays on. Details are in boot.log." ;;
	*"loader refused"*) UF_CAUSE="The loader refused to start Android."; UF_DO="Try again. Details are in boot.log." ;;
	*"already running"*) UF_CAUSE="A switch is already in progress."; UF_DO="Wait for it, or cancel it in the app." ;;
	*) UF_CAUSE="Android did not start."; UF_DO="BB10 stays on. Details are in boot.log." ;;
	esac
}
# dialog that waits until a person picks a button. prefix title text button-JSON default-index [checkbox-label checked(true|false)]
#   Waits ASK_TMO seconds. Result: ASK_CTX (button context), ASK_CHK (1/0), ASK_HOW (button|closed|timeout|error),
#   ASK_CB=1 when the checkbox was really shown (0 after falling back to the plain shape -> the checkbox value is not used).
#   Closing with the back key gives no reply, so every 3 s an update with the same text is sent and "not found" reveals it.
dlg_ask() {
	da_pre=$1; da_title=$2; da_text=$3; da_btn=$4; da_def=$5; da_cl=$6; da_cc=${7:-false}
	ASK_CTX=; ASK_CHK=0; ASK_HOW=timeout; ASK_CB=0
	da_left=${ASK_TMO:-120}
	dlg_newid "$da_pre"; da_id=$DLG_ID
	dlg_show "$da_id" AlertDialog "$(j_alert "$da_title" "$da_text" "$da_btn" "$da_def" "$da_cl" "$da_cc")" || { ASK_HOW=error; return 1; }
	[ -n "$da_cl" ] && [ "$DLG_SHAPE" = full ] && ASK_CB=1
	da_fb=0; da_tick=0
	while [ "$da_left" -gt 0 ]; do
		if dlg_poll && { [ -z "$DR_ID" ] || [ "$DR_ID" = "$da_id" ]; }; then
			if [ -n "$DR_CTX" ]; then
				ASK_CTX=$DR_CTX; ASK_CHK=$DR_CHK; ASK_HOW=button
				say "dialog $da_pre: $ASK_CTX (checkbox $ASK_CHK)"
				return 0
			elif [ "$DR_GONE" = 1 ]; then
				ASK_HOW=closed; say "dialog $da_pre: closed without a button"; return 1
			elif [ -n "$DR_ERR" ] && [ "$DR_RES" = show ] && [ $da_fb = 0 ] && [ "$DLG_SHAPE" = full ]; then
				say "dialog error reply -> showing again in the plain shape: $DR_ERR"
				DLG_SHAPE=plain; da_fb=1; ASK_CB=0
				dlg_newid "$da_pre"; da_id=$DLG_ID
				dlg_show "$da_id" AlertDialog "$(j_alert "$da_title" "$da_text" "$da_btn" "$da_def" "$da_cl" "$da_cc")"
			fi
		fi
		$SLEEP 1
		da_left=$((da_left - 1)); da_tick=$((da_tick + 1))
		[ $((da_tick % 3)) = 0 ] && [ "$da_left" -gt 0 ] && dlg_update "$da_id" "{\"messageText\":\"$da_text\"}"
	done
	dlg_cancel "$da_id"
	say "dialog $da_pre: timed out"
	return 1
}

# ---------------------------------------------------------------- input, screen, card, lock
KEY_PREV=0
key_down() {
	[ "$SKIPKEY" = none ] && return 1
	[ -r "$BTN" ] || return 1
	awk -v k="$SKIPKEY::b_down" '$0 == k { f = 1 } END { exit f ? 0 : 1 }' "$BTN" 2>/dev/null
}
# 0 when held down on two consecutive checks (about 1 s or longer)
key_held() {
	if key_down; then
		[ "$KEY_PREV" = 1 ] && return 0
		KEY_PREV=1
	else
		KEY_PREV=0
	fi
	return 1
}
wake() { print -r - "msg::wakeupDevice${NL}id::bb2droid" >> "$NAVC" 2>/dev/null; }
bright() { pps_get "$DISP" CurrentBrightness; }
# panel reset line, TLMM GPIO 97 (GPIO_IN_OUT97 = 0x00801614). 0x00000003 means the panel is on
panel_val() {
	"$PHYS" peek 00801614 1 > "$S/out.peek" 2>&1 < /dev/null
	PV=$(awk '$1 == "PHYSMEM" && $2 == "rd" && $3 == "0x00801614" { v = $6 } END { print v }' "$S/out.peek")
}
panel_ok() { panel_val; [ "$PV" = 0x00000003 ]; }
ssbi_2b1() {
	"$PHYS" ssbi 2b1 > "$S/out.ssbi" 2>&1 < /dev/null
	SV=$(awk '$1 == "PHYSMEM" && $2 == "ssbi" && $3 == "0x2b1" { v = $6 } END { print v }' "$S/out.ssbi")
}
WD_OFF=0
wd_off() {
	WD_OFF=1
	"$WDOG" -d 4 > "$S/out.wd" 2>&1 < /dev/null 5<&- 6<&-
	wd_rc=$?
	ssbi_2b1
	say "watchdog -d 4 rc=$wd_rc, SSBI 0x2b1=$SV (expected 0x46)"
	[ "$SV" = 0x46 ]
}
# undo: -e never returns, so it is started detached and the leftover process is killed after 3 s
wd_on() {
	[ "$WD_OFF" = 1 ] || return 0
	rm -f "$S/.wdpid"
	( "$WDOG" -e 4 > /dev/null 2>&1 < /dev/null & print -r - $! > "$S/.wdpid" ) 5<&- 6<&-
	$SLEEP 3
	[ -s "$S/.wdpid" ] && kill "$(cat "$S/.wdpid")" 2>/dev/null
	rm -f "$S/.wdpid"
	ssbi_2b1
	say "watchdog -e 4, SSBI 0x2b1=$SV (expected 0xc6)"
	WD_OFF=0
}
# the card reader's pid lives only in a variable of this process (so a .sdpid from a previous boot cannot make it kill someone else's pid)
SD_PID=
sd_start() { rm -f "$S/.sdpid"; ( cat "$SDDEV" > /dev/null 2>&1 < /dev/null & print -r - $! > "$S/.sdpid" ) 5<&- 6<&-; SD_PID=$(cat "$S/.sdpid" 2>/dev/null); rm -f "$S/.sdpid"; }
sd_stop() { [ -n "$SD_PID" ] && kill "$SD_PID" 2>/dev/null; SD_PID=; }
sd_alive() { [ -n "$SD_PID" ] && kill -0 "$SD_PID" 2>/dev/null; }
# card: the device exists and the MBR disk signature (offset 440) is the fixed value 0x51323041 ("A02Q") that the SD card tool (installer/sdcard) writes
card_ok() {
	CARD_WHY=
	if [ ! -b "$SDDEV" ] && [ ! -c "$SDDEV" ]; then
		if [ "$TEST" != 1 ] || [ ! -f "$SDDEV" ]; then CARD_WHY="SD card not found"; return 1; fi
	fi
	# a separate file per process (the status refresh of serve and the check of a flow can overlap)
	rm -f "$S/.mbr.$$"
	dd if="$SDDEV" of="$S/.mbr.$$" bs=512 count=1 > /dev/null 2>&1
	co_sig=$(dd if="$S/.mbr.$$" bs=1 skip=440 count=4 2>/dev/null)
	rm -f "$S/.mbr.$$"
	[ "$co_sig" = A02Q ] || { CARD_WHY="not the Android SD card (disk signature is not A02Q)"; return 1; }
	return 0
}
# battery level in percent: the number after "StateOfCharge": in the JSON value of BatteryInfo in /pps/services/BattMgr/status
#   (seen on a phone: BatteryInfo:json:{"BatteryState":"READY","BatteryStatus":{...,"StateOfCharge":100,"StateOfHealth":91}};
#   there is no /pps/services/power/battery). Prints nothing when the object or the number cannot be read; the callers then
#   skip the battery check and say so.
batt_pct() {
	[ -r "$BATT" ] || return 0
	bp=$(awk '{ k = "\"StateOfCharge\":"; i = index($0, k); if (i) { v = substr($0, i + length(k)); n = ""; while (substr(v, 1, 1) ~ /[0-9]/) { n = n substr(v, 1, 1); v = substr(v, 2) } print n; exit } }' "$BATT" 2>/dev/null)
	in_rng "$bp" 0 100 && print -r - "$bp"
}
# lock state: isDeviceLocked in /pps/services/navigator/state (the object libbps navigator_get_device_lock_state reads,
#   with the values notLocked/screenLocked/passwordLocked; stock pps.conf makes it 0:0 0644).
#   LOCK = notLocked | screenLocked | passwordLocked | unknown (attribute missing or another value), LOCK_RAW = the value read
lock_now() {
	LOCK_RAW=$(pps_get "$NAVST" isDeviceLocked)
	case $LOCK_RAW in
	notLocked | screenLocked | passwordLocked) LOCK=$LOCK_RAW ;;
	*) LOCK=unknown ;;
	esac
}
# legacy query (diagnostics, probe only): automation control isDeviceLockScreenUp. On the phone it answers response::error=1
lock_auto_raw() {
	[ -e "$AUTOC" ] || return 0
	print -r - "msg::isDeviceLockScreenUp${NL}id::bb2droidlk" >> "$AUTOC" 2>/dev/null || return 0
	$SLEEP 1
	cat "$AUTOO" 2>/dev/null | awk '{ printf "%s|", $0 }'
}
# only the reset cause codes (the file also holds the device serial number, so no other line is copied)
reset_codes() { [ -r "$RESETINFO" ] && awk '/Reset Cause/ { for (i = 1; i <= NF; i++) if ($i ~ /^0x/) { printf "%s ", $i; break }; n++; if (n >= 4) exit }' "$RESETINFO"; }

# ---------------------------------------------------------------- card markers (against forgery)
# Card partition 1 (the FAT that BB10 mounts) is also writable by any BB10 app with access_shared. Therefore:
#   B2DTRY.TXT  written by BB10 just before the handoff: "b2dtry v1 n=<nonce>" (a new nonce per attempt, also in state/attempt)
#   B2DOK.TXT   written by Android after it has booted: "b2dok v1 n=<nonce> t=<sha256("<K>:ok:<nonce>")>"
#               -> counts as success only when the previous attempt has stage=launch and nonce and token match
#   B2DNEXT.TXT "bbos" is accepted as it is (it only leans towards BB10). "android n=<nonce> t=<sha256("<K>:next-android:<nonce>")>"
#               is accepted only when nonce and token match the previous attempt, and only once
#   K = state/marker.key (64 hex, 0600; the installer uploads the one made on the host). The Android side keeps the same K, root-only.
#   Without the key or sha256-file, token markers are not accepted.
card_marker() { # name -> prints the path if it exists
	for cm in "$SDMNT/$1" "$SDMNT/$(print -r - "$1" | awk '{ print tolower($0) }')"; do
		[ -f "$cm" ] && { print -r - "$cm"; return 0; }
	done
	return 1
}
mk_key() {
	MK=
	[ -f "$MKEY" ] && sec_file "$MKEY" || return 1
	MK=$(awk 'NR == 1 { print $1; exit }' "$MKEY" 2>/dev/null)
	is_hex64 "$MK" || { MK=; return 1; }
}
# token = sha256("<K>:<purpose>:<nonce>"). K is passed into the pipe by print (a builtin), so it never appears in any process's arguments
mk_token() {
	sum_ready || return 1
	mk_key || return 1
	mt_t=$(print -rn - "$MK:$1:$2" | "$SUM" - 2>/dev/null | awk '$1 == "SHA256FILE" && index($2, "sha256=") == 1 { print substr($2, 8) }')
	MK=
	is_hex64 "$mt_t" || return 1
	print -r - "$mt_t"
}
# check B2DOK.TXT: file nonce -> 0 means a valid success marker. Otherwise OKM_WHY
ok_marker_valid() {
	OKM_WHY=
	is_hex64 "$2" || { OKM_WHY="no nonce for this attempt"; return 1; }
	om_l=$(awk 'NR == 1 { print; exit }' "$1" 2>/dev/null)
	case $om_l in "b2dok v1 "*) ;; *) OKM_WHY="wrong format (not b2dok v1 n=.. t=..)"; return 1 ;; esac
	om_n=$(field "$om_l" n=); om_t=$(field "$om_l" t=)
	[ "$om_n" = "$2" ] || { OKM_WHY="nonce differs from this attempt"; return 1; }
	om_w=$(mk_token ok "$2") || { OKM_WHY="no marker.key or sha256-file to compute the token"; return 1; }
	[ "$om_t" = "$om_w" ] || { OKM_WHY="token does not match"; return 1; }
	return 0
}
try_marker() {
	[ "$ARMED" = 1 ] && is_hex64 "$ATT_NONCE" || return 0
	# write only when card partition 1 is really mounted (otherwise that path is just a QNX folder). Symlinks are not followed
	if [ "$TEST" != 1 ] && ! mount 2>/dev/null | awk -v m="$SDMNT" '$2 == "on" && $3 == m { f = 1 } END { exit f ? 0 : 1 }'; then
		say "card partition 1 is not mounted at $SDMNT: B2DTRY.TXT not written (a success marker cannot be accepted)"; return 0
	fi
	[ -h "$SDMNT/B2DTRY.TXT" ] && { say "B2DTRY.TXT is a symlink: not written"; return 0; }
	rm -f "$SDMNT/B2DTRY.TXT"
	print -r - "b2dtry v1 n=$ATT_NONCE" > "$SDMNT/B2DTRY.TXT" 2>/dev/null && sync && say "card: wrote B2DTRY.TXT (nonce ${ATT_NONCE%${ATT_NONCE#????????}}...)"
}

# ---------------------------------------------------------------- preflight
tools_ok() {
	TOOLS_WHY=
	base_ok || { TOOLS_WHY=$SEC_WHY; return 1; }
	sum_ok || { TOOLS_WHY=$SUM_WHY; return 1; }
	for t in handoff-loader pmem-object tzwdt-state physmem-read; do
		f=$DATA/$t
		[ -f "$f" ] || { TOOLS_WHY="tool $t is missing"; return 1; }
		vf "$t" "$f" || { TOOLS_WHY="tool check failed: $VF_WHY"; return 1; }
		"$PT" -t "$f" > /dev/null 2>&1
		tq=$?
		[ "$tq" = 0 ] || { TOOLS_WHY="tool $t is not trusted (pathtrust $tq: btool did not register it at boot)"; return 1; }
	done
	CPUSUM=$(sum_of "$CPU")
	return 0
}
bundle_ok() {
	BUNDLE_WHY=
	[ -f "$BUNDLE" ] || { BUNDLE_WHY="kernel bundle ${BUNDLE##*/} is missing"; return 1; }
	vf bundle "$BUNDLE" || { BUNDLE_WHY="kernel bundle check failed: $VF_WHY"; return 1; }
	return 0
}
# right before check, dry run and launch: compare bundle and handoff-loader against their sha256 again (they could have been replaced after the preflight)
recheck() {
	RECHECK_WHY=
	base_ok || { RECHECK_WHY=$SEC_WHY; return 1; }
	vf bundle "$BUNDLE" || { RECHECK_WHY="kernel bundle changed: $VF_WHY"; return 1; }
	vf handoff-loader "$CPU" || { RECHECK_WHY="tool handoff-loader changed: $VF_WHY"; return 1; }
	say "recheck OK($1): bundle and handoff-loader sha256"
	return 0
}

# ---------------------------------------------------------------- verdict on the previous attempt
# If the attempt file (written when Android is chosen, deleted after a safe retreat) is still there, the previous boot ended on its way to Android.
#   card B2DOK.TXT (only when the token matches this attempt's nonce) -> success: failure count 0.
#   stage=safe:*  -> switched off during a wait without risk (by the user, for example): the raised count is restored.
#   stage=risk:*  -> reset during a masked step on the QNX side: quick failure (QUICK=1).
#   stage=launch  -> the handoff happened. Less than quick_fail_s from launch until now: quick failure; otherwise "unconfirmed" (count kept).
eval_prev() {
	QUICK=0; PREV_NOTE=none
	ep_ok=0
	ep_okm=$(card_marker B2DOK.TXT) || ep_okm=
	if [ -f "$S/attempt" ]; then
		ep_st=$(kv "$S/attempt" stage)
		ep_le=$(kv "$S/attempt" launch_epoch)
		ep_fb=$(kv "$S/attempt" fails_before)
		ep_n=$(kv "$S/attempt" nonce)
		if [ -n "$ep_okm" ]; then
			if [ "$ep_st" = launch ] && ok_marker_valid "$ep_okm" "$ep_n"; then
				ep_ok=1
			else
				[ "$ep_st" = launch ] || OKM_WHY="the last attempt did not reach launch (stage=$ep_st)"
				say "card B2DOK.TXT rejected: $OKM_WHY"
			fi
		fi
		mv -f "$S/attempt" "$S/attempt.prev"
		if [ $ep_ok = 1 ]; then
			put_fails 0; PREV_NOTE="android-ok (card marker, token verified)"
		else
			case $ep_st in
			safe:*)
				is_uint "$ep_fb" && put_fails "$ep_fb"
				PREV_NOTE="interrupted($ep_st)"
				;;
			launch)
				ep_now=$(epoch)
				ep_gap=-1
				if is_epoch "$ep_le" && is_epoch "$ep_now"; then ep_gap=$((ep_now - ep_le)); fi
				if [ "$ep_gap" -lt 0 ]; then
					# launch time unknown or the clock went backwards: treat as a quick failure (never lean towards automatic start)
					QUICK=1; PREV_NOTE="quick-fail (launch time unknown le=$ep_le now=$ep_now)"
				elif [ "$ep_gap" -lt "$QUICK_FAIL_S" ]; then
					QUICK=1; PREV_NOTE="quick-fail (back on BB10 ${ep_gap} s after launch)"
				else
					PREV_NOTE="unconfirmed (${ep_gap} s after launch, no success marker)"
				fi
				;;
			*)
				QUICK=1; PREV_NOTE="died-at-$ep_st"
				;;
			esac
		fi
		say "previous attempt: $PREV_NOTE stage=$ep_st, reset cause codes: $(reset_codes)"
	elif [ -n "$ep_okm" ]; then
		say "card B2DOK.TXT rejected: no attempt record"
	fi
	[ -n "$ep_okm" ] && rm -f "$ep_okm"
	ep_tm=$(card_marker B2DTRY.TXT) && rm -f "$ep_tm"
	sync
	FAILS=$(get_fails)
}
# card B2DNEXT.TXT (the "next time" left by Android). Read and deleted (once only). NEXT=bbos|android|empty
read_next() {
	NEXT=
	read_next_file
	# the previous attempt's nonce is used only for this boot's marker verdict (so a copied marker cannot be replayed later)
	if [ -f "$S/attempt.prev" ]; then
		awk 'index($0, "nonce=") != 1' "$S/attempt.prev" > "$S/attempt.prev.new" && mv -f "$S/attempt.prev.new" "$S/attempt.prev"
	fi
	say "card marker B2DNEXT.TXT: ${NEXT:-(none or rejected)}"
}
read_next_file() {
	nm=$(card_marker B2DNEXT.TXT) || return 0
	nx_l=$(awk 'NR == 1 { print; exit }' "$nm" 2>/dev/null)
	rm -f "$nm"; sync
	case $(print -r - "$nx_l" | awk '{ print $1 }') in
	bbos) NEXT=bbos ;;
	android)
		nx_n=$(field "$nx_l" n=); nx_t=$(field "$nx_l" t=); nx_p=$(kv "$S/attempt.prev" nonce)
		if is_hex64 "$nx_p" && [ "$nx_n" = "$nx_p" ] && nx_w=$(mk_token next-android "$nx_p") && [ "$nx_t" = "$nx_w" ]; then
			NEXT=android
		else
			say "card B2DNEXT.TXT=android rejected (nonce or token of the previous attempt does not match)"
		fi
		;;
	*) say "card B2DNEXT.TXT ignored: unknown format" ;;
	esac
}

# ---------------------------------------------------------------- chooser
# CHOICE=android|bbos, SAVE=1 (checkbox), HOW=reason. $1 = automatic start or not (1/0), $2 = the reason when not automatic
choose() {
	ch_auto=$1; ch_why=$2
	CHOICE=; SAVE=0; HOW=
	if [ "$ch_auto" = 1 ]; then
		ch_def=$DEFAULT; ch_left=$COUNTDOWN
	else
		ch_def=bbos; ch_left=$ASK_TIMEOUT
	fi
	# "Stay on BB10" is always the highlighted (Enter) button: the irreversible side (Android) is never the default button. When time runs out the default choice is taken
	ch_idx=0
	ch_btn=$(j_buttons "bbos=Stay on BB10" "android=Start Android")
	ch_key=; [ "$SKIPKEY" = bid_minus ] && ch_key="\nHold Volume Down to stay on BB10."
	[ "$SKIPKEY" = bid_plus ] && ch_key="\nHold Volume Up to stay on BB10."
	if [ "$ch_auto" != 1 ]; then ch_title="Start Android?"; elif [ "$ch_def" = android ]; then ch_title="Starting Android"; else ch_title="Staying on BB10"; fi
	ch_text() {
		if [ "$ch_auto" != 1 ]; then
			print -r - "Android won't start on its own: ${ch_why}.\nIf you don't choose, BB10 stays on."
		elif [ "$ch_def" = android ]; then
			print -r - "Starting Android (LineageOS) in ${ch_left} s...$ch_key"
		else
			print -r - "Staying on BB10 in ${ch_left} s.\nTap Start Android to switch."
		fi
	}
	app_icon_url
	ch_desc() { j_alert "$ch_title" "$(ch_text)" "$ch_btn" "$ch_idx" "Always use this choice"; }
	say "chooser: auto=$ch_auto default=$ch_def countdown=$ch_left${ch_why:+ why=$ch_why} shape=$DLG_SHAPE"
	# the same choice is offered on the app screen (if the app is open, the choice can be made there). Only a choice carrying the number in choose.on is accepted
	ch_seq="$$.$(epoch)"
	rm -f "$S/choice"; print -r - "$ch_seq" > "$S/choose.on"
	st_put choose 1 chseq "$ch_seq" chleft "$ch_left" chdef "$ch_def" chauto "$ch_auto" chwhy "$(s_clean "$ch_why")"
	ch_app=0
	if [ "$BOOT_APP" = 1 ] && app_gid; then
		say "boot_app=1: launching the app ($APPDN)"
		print -r - "msg::launchApp${NL}id::bb2droid${NL}dat::$APPDN" >> "$NAVC" 2>/dev/null
		cw=0; while [ $cw -lt 6 ]; do app_fg && { ch_app=1; break; }; $SLEEP 1; cw=$((cw + 1)); done
		say "the app $( [ $ch_app = 1 ] && print 'came to the front' || print 'did not come to the front -> dialog' )"
	fi
	ch_shown=0
	dlg_newid chooser_choice; CH_ID=$DLG_ID
	if [ $ch_app = 0 ] && dlg_show "$CH_ID" AlertDialog "$(ch_desc)"; then ch_shown=1; fi
	JA_ICON=
	# if the chooser could not be shown (and the app is not in front either), never go to Android automatically with nobody watching
	if [ $ch_shown = 0 ] && [ $ch_app = 0 ]; then CHOICE=bbos; HOW=no-dialog; ch_close; say "could not show the chooser -> BB10"; say "choice: $CHOICE (how=$HOW save=$SAVE)"; return 0; fi
	ch_fb=0
	while [ "$ch_left" -gt 0 ]; do
		if [ -f "$S/choice" ]; then
			read -r cc_v cc_s < "$S/choice"; rm -f "$S/choice"
			case $cc_v in android | bbos) [ "$cc_s" = "$ch_seq" ] && { CHOICE=$cc_v; HOW=app; break; } ;; esac
		fi
		# the choice was shown only in the app and the app went to the background: switch to the dialog
		if [ $ch_app = 1 ] && ! app_fg; then
			ch_app=0; say "the app went to the background -> chooser dialog"
			dlg_show "$CH_ID" AlertDialog "$(ch_desc)" && ch_shown=1
			[ $ch_shown = 1 ] || { CHOICE=bbos; HOW=no-dialog; break; }
		fi
		if [ $ch_shown = 1 ] && dlg_poll && { [ -z "$DR_ID" ] || [ "$DR_ID" = "$CH_ID" ]; }; then
			if [ -n "$DR_CTX" ]; then
				case $DR_CTX in android | bbos) CHOICE=$DR_CTX; SAVE=$DR_CHK; HOW=button; ch_shown=0; break ;; esac
			elif [ "$DR_GONE" = 1 ]; then
				# closed without a button, by the back key for example (update answers not found), or closed by the navigator: this boot stays on BB10
				CHOICE=bbos; HOW=closed; ch_shown=0; break
			elif [ -n "$DR_ERR" ] && [ "$DR_RES" = show ] && [ $ch_fb = 0 ] && [ "$DLG_SHAPE" = full ]; then
				# if the server did not accept the extended keys (default button, checkbox), show again with only the keys the stock scripts use
				say "chooser error reply -> showing again in the plain shape: $DR_ERR"
				DLG_SHAPE=plain; ch_fb=1
				dlg_newid chooser_choice; CH_ID=$DLG_ID
				dlg_show "$CH_ID" AlertDialog "$(ch_desc)"
			fi
		fi
		if key_down; then CHOICE=bbos; HOW=key; break; fi
		if [ -f "$S/cancel" ]; then rm -f "$S/cancel"; CHOICE=bbos; HOW=cancel-file; break; fi
		# if the phone gets locked during an automatic countdown (the user walked away), do not go automatically: this boot stays on BB10
		if [ "$ch_auto" = 1 ]; then
			lock_now
			[ "$LOCK" = notLocked ] || { CHOICE=bbos; HOW="locked($LOCK)"; break; }
		fi
		$SLEEP 1
		ch_left=$((ch_left - 1))
		st_put chleft "$ch_left"
		if [ $ch_shown = 1 ] && [ "$ch_auto" = 1 ] && [ "$ch_left" -gt 0 ]; then
			# only messageText is sent: the server merges desc_obj key by key, and the checkbox state must not be reset
			dlg_update "$CH_ID" "{\"messageText\":\"$(ch_text)\"}"
		fi
	done
	if [ -z "$CHOICE" ]; then
		CHOICE=$ch_def; HOW=timeout
	fi
	[ $ch_shown = 1 ] && dlg_cancel "$CH_ID"
	ch_close
	say "choice: $CHOICE (how=$HOW save=$SAVE)"
}
ch_close() { rm -f "$S/choose.on" "$S/choice"; st_put choose 0 chleft ""; }

# ---------------------------------------------------------------- state for the app screen (status object)
# The full-screen app reads it with ?wait,delta. One print = one write that overwrites several attributes (PPS changes only
#   the attributes written; opening with >> avoids O_TRUNC). Nothing is written when the object is missing (created here it
#   would be root-only and unreadable for the app; only ch_setup of serve creates it). Values are one line of ASCII.
#   flow: flow(switch|rehearsal|done) fseq step left log result(ok|cancel|fail) why todo
#         steps = "id:pend|run|done|fail|stop:start-epoch:seconds-taken:start-HHMMSS,..." (check reserve verify wait export dry wake handover)
#   boot choice: choose(1|0) chseq chleft chdef chauto chwhy.  notice: notice nseq.  serve: state ack t cfg info readywhy last
st_put() { # attribute value [attribute value ...]
	[ -f "$CH/status" ] || return 0
	sp=
	while [ $# -ge 2 ]; do sp="$sp${sp:+$NL}$1::$2"; shift 2; done
	print -r - "$sp" >> "$CH/status" 2>/dev/null
	return 0
}
s_clean() { print -r - "$1" | awk 'NR == 1 { gsub(/[^ -~]/, " "); printf "%s", substr($0, 1, 160) }'; }
ST_NSEQ=0
st_notice() { ST_NSEQ=$((ST_NSEQ + 1)); say "app notice: $1"; st_put notice "$1" nseq "$$.$ST_NSEQ.$(epoch)"; }
# is the app in front right now: serve writes the time to state/app.fg at every hello and "seen fg" of the app (in front if within 40 s)
app_fg() {
	[ -f "$S/app.fg" ] || return 1
	af_t=$(cat "$S/app.fg" 2>/dev/null); is_epoch "$af_t" || return 1
	af_n=$(epoch); is_epoch "$af_n" || return 1
	[ $((af_n - af_t)) -le 40 ] && [ $((af_t - af_n)) -le 5 ]
}
# final notice: no system dialog while the app is in front (the app screen shows the same two lines). Sets FIN_S (seconds for finish) and INFO_ID
end_info() { # text title
	if app_fg; then say "final notice goes to the app screen (no dialog): $2"; INFO_ID=; FIN_S=0; return 0; fi
	dlg_info "$1" "$2"; FIN_S=300
}
FL_IDS="check reserve verify wait export dry wake handover"
FL_ON=0
fl_steps() {
	fs=
	for fx in $FL_IDS; do eval "fs=\"\$fs\${fs:+,}$fx:\$FS_$fx:\$FT_$fx:\$FD_$fx:\$FC_$fx\""; done
	print -r - "$fs"
}
fl_begin() { # origin (ssh|app|boot)
	FL_ON=1; FL_SEQ=$(epoch)
	for fx in $FL_IDS; do eval "FS_$fx=pend; FT_$fx=0; FD_$fx=0; FC_$fx=0"; done
	if [ "$ARMED" = 1 ]; then FL_KIND=switch; fb_m=armed; else FL_KIND=rehearsal; fb_m="rehearsal, stops before the handover"; fi
	FL_L1=; FL_L2=; FL_L3=; FL_L4=; FL_L5=
	print -r - "$$ $FL_KIND $FL_SEQ" > "$S/flow.cur"
	st_put flow "$FL_KIND" fseq "$$.$FL_SEQ" step "" left "" result "" why "" todo "" log "" steps "$(fl_steps)"
	fl_log "Started from $1 ($fb_m)"
}
# start of a step: the running step ends, later steps go back to pending (when the same step runs again for the next pet)
fl_step() {
	[ "$FL_ON" = 1 ] || return 0
	fn=$(epoch); is_epoch "$fn" || fn=0
	fcl=$(date +%H%M%S 2>/dev/null); case $fcl in "" | *[!0-9]*) fcl=0 ;; esac
	fa=0
	for fx in $FL_IDS; do
		if [ "$fx" = "$1" ]; then eval "FS_$fx=run; FT_$fx=$fn; FD_$fx=0; FC_$fx=$fcl"; fa=1
		elif [ $fa = 1 ]; then eval "FS_$fx=pend; FT_$fx=0; FD_$fx=0; FC_$fx=0"
		else eval "if [ \"\$FS_$fx\" = run ]; then FS_$fx=done; FD_$fx=\$((fn - FT_$fx)); fi"
		fi
	done
	st_put step "$1" left "" steps "$(fl_steps)"
}
fl_left() { [ "$FL_ON" = 1 ] && st_put left "$1"; return 0; }
# recent log for the app screen (English, 5 lines, joined with " | ")
fl_log() {
	[ "$FL_ON" = 1 ] || return 0
	FL_L1=$FL_L2; FL_L2=$FL_L3; FL_L3=$FL_L4; FL_L4=$FL_L5
	FL_L5="$(date +%H:%M:%S 2>/dev/null) $(s_clean "$1")"
	fl_j=
	for fl_x in "$FL_L1" "$FL_L2" "$FL_L3" "$FL_L4" "$FL_L5"; do [ -n "$fl_x" ] && fl_j="$fl_j${fl_j:+ | }$fl_x"; done
	st_put log "$fl_j"
}
fl_end() { # ok|cancel|fail cause what-to-do
	[ "$FL_ON" = 1 ] || return 0
	fn=$(epoch); is_epoch "$fn" || fn=0
	case $1 in ok) fe_s=done ;; cancel) fe_s=stop ;; *) fe_s=fail ;; esac
	for fx in $FL_IDS; do eval "if [ \"\$FS_$fx\" = run ]; then FS_$fx=$fe_s; FD_$fx=\$((fn - FT_$fx)); fi"; done
	FL_ON=0
	rm -f "$S/flow.cur"
	st_put flow done result "$1" why "$(s_clean "$2")" todo "$(s_clean "$3")" left "" steps "$(fl_steps)"
}

# ---------------------------------------------------------------- progress window
WAIT_HIDDEN=1
W_ID=
W_WARNED=0
w_text() { # seconds left
	if [ "$1" -le 30 ]; then
		print -r - "Switching to Android in about ${1} s.\nSave your work now."
	elif [ "$1" -lt 90 ]; then
		print -r - "Preparing Android... about 1 min left.\nHide to keep using BB10 meanwhile."
	else
		print -r - "Preparing Android... about $(( ($1 + 30) / 60 )) min left.\nHide to keep using BB10 meanwhile."
	fi
}
# progress window: [Cancel] [Hide], the highlighted button is Hide (keeps waiting). Cancel stops this switch and stays on BB10
wait_show() {
	if app_fg; then say "progress shown in the app instead of a dialog (the app is in front)"; return 0; fi
	[ "$WAIT_HIDDEN" = 1 ] || dlg_cancel "$W_ID"
	dlg_newid chooser_wait; W_ID=$DLG_ID
	WAIT_HIDDEN=0
	dlg_show "$W_ID" AlertDialog "$(j_alert "Preparing Android" "$(w_text "$1")" "$(j_buttons "cancel=Cancel" "hide=Hide")" 1 "")"
}
wait_update() { [ "$WAIT_HIDDEN" = 1 ] && return 0; dlg_update "$W_ID" "{\"messageText\":\"$(w_text "$1")\"}"; }
wait_close() { [ "$WAIT_HIDDEN" = 1 ] || dlg_cancel "$W_ID"; WAIT_HIDDEN=1; }
# every second while waiting: 1 if cancelled. The reason goes to CANCEL_HOW
ui_tick() {
	CANCEL_HOW=
	if dlg_poll && { [ -z "$DR_ID" ] || [ "$DR_ID" = "$W_ID" ]; }; then
		case $DR_CTX in
		cancel) WAIT_HIDDEN=1; CANCEL_HOW=button; return 1 ;;
		hide) WAIT_HIDDEN=1; say "progress window hidden (button)" ;;
		"") [ "$DR_GONE" = 1 ] && [ "$WAIT_HIDDEN" = 0 ] && { WAIT_HIDDEN=1; say "progress window closed without a button (treated as hidden): $DR_ERR"; } ;;
		esac
	fi
	if key_held; then CANCEL_HOW=key; return 1; fi
	if [ -f "$S/cancel" ]; then rm -f "$S/cancel"; CANCEL_HOW=cancel-file; return 1; fi
	return 0
}
# Wait $1 seconds, updating the progress window. $2 = seconds still needed after that until the launch (display only). 1 if cancelled.
# The end is set by the clock (date -t), not by a loop count (each round adds tool calls and takes longer than 1 s).
wait_secs() {
	ws_extra=${2:-15}
	ws_now=$(epoch)
	case $ws_now in "" | *[!0-9]*) ws_now=0 ;; esac
	ws_end=$((ws_now + $1))
	ws_last=-1
	while :; do
		ws_now=$(epoch)
		case $ws_now in "" | *[!0-9]*) say "could not read date -t"; return 0 ;; esac
		ws_n=$((ws_end - ws_now))
		[ "$ws_n" -gt 0 ] || break
		ui_tick || return 1
		ws_rem=$((ws_n + ws_extra))
		if [ "$ws_rem" -le 30 ] && [ "$WAIT_HIDDEN" = 1 ] && [ "$W_WARNED" != 1 ]; then
			W_WARNED=1; wait_show "$ws_rem"
		elif [ $((ws_n / 5)) != "$ws_last" ]; then
			ws_last=$((ws_n / 5))
			wait_update "$ws_rem"
			fl_left "$ws_n"
		fi
		$SLEEP 1
	done
	return 0
}

# ---------------------------------------------------------------- Android path
abort_android() { # reason [keep]
	sd_stop
	wd_on
	rm -f "$BIDEF" "$BIDES"
	wait_close
	say "ANDROID-ABORT: $1"
	if [ "$2" = keep ]; then
		att_stage "risk:$3"
	else
		att_undo
	fi
	result "aborted: $1"
	ui_fail "$1"
	fl_log "Stopped: $1"
	case $1 in *ancel*) fl_end cancel "$UF_CAUSE" "$UF_DO" ;; *) fl_end fail "$UF_CAUSE" "$UF_DO" ;; esac
	end_info "$UF_CAUSE\n$UF_DO" "Stayed on BB10"
	finish $FIN_S "$INFO_ID"
}

reserve() { # name size expected-address
	run_tool 30 "reserve-$1" "$PMEM" -l "$S/pmem-object.log" reserve "$1" "$2"
	show_out
	rv_pa=$(awk -v n="name=$1" '$1 == "PMEM" && $2 == "reserve" && $3 == n && index($4, "pa=0x") == 1 { v = substr($4, 6) } END { print v }' "$OUTF")
	say "reserve $1 rc=$RC pa=0x$rv_pa (expected 0x$3)"
	[ "$RC" = 0 ] && [ "$rv_pa" = "$3" ]
}

bide_status() {
	run_tool 30 bide-status "$BIDE" status
	awk '$2 == "timer" || $2 == "RESULT" || $2 == "check" { print "    " $0 }' "$OUTF"
	BLEFT=$(awk '$1 == "TZWDT" && $2 == "timer" { for (i = 3; i <= NF; i++) if (index($i, "left_s=") == 1) v = substr($i, 8) } END { print v }' "$OUTF")
	BLEFT=${BLEFT%%.*}
	is_uint "$BLEFT" || BLEFT=
	BRES=$(last_line "$OUTF" "TZWDT RESULT")
	case $BRES in
	*token=MISMATCH*) BTOK=MISMATCH ;;
	*H-UNSTABLE*) BTOK=UNSTABLE ;;
	*token=MATCH*) BTOK=MATCH ;;
	*) BTOK=UNVERIFIED ;;
	esac
}
# export writes into the only folder tzwdt-state accepts (/var/rootdata/bb2droid, whose parent is mode 777). That folder is checked to be root-owned and write-protected,
# and the file is copied at once to the root-only state/tzwdt.txt, which is what handoff-loader gets (handoff-loader does not restrict the --tzwdt-state path).
bide_export() {
	rm -f "$BIDEF" "$BIDES"
	if ! rundir_safe; then XRES="handoff folder: $SEC_WHY"; say "export stopped: $XRES"; return 1; fi
	run_tool 30 bide-export "$BIDE" export "$BIDEF" 16
	awk '$2 == "export" || $2 == "RESULT" || $2 == "WARN" || $2 == "warn" { print "    " $0 }' "$OUTF"
	be_line=$(awk '$1 == "TZWDT" && $2 == "export" { v = $0 } END { print v }' "$OUTF")
	XLEFT=$(field "$be_line" left_s=); XLEFT=${XLEFT%%.*}
	is_uint "$XLEFT" || XLEFT=0
	XRES=$(last_line "$OUTF" "TZWDT RESULT")
	say "export rc=$RC left_s=$XLEFT $XRES"
	case $XRES in *"rc=0 EXPORTED token=MATCH") ;; *) rm -f "$BIDEF"; return 1 ;; esac
	[ -s "$BIDEF" ] && [ "$XLEFT" -ge "$MIN_LEFT_EXPORT" ] || { rm -f "$BIDEF"; return 1; }
	if ! rundir_safe || ! sec_file "$BIDEF"; then say "bad permissions after export: $SEC_WHY"; rm -f "$BIDEF"; return 1; fi
	be_h=$(sha_of "$BIDEF")
	cp "$BIDEF" "$BIDES.new" && chmod 600 "$BIDES.new" && mv -f "$BIDES.new" "$BIDES" || { rm -f "$BIDEF" "$BIDES.new"; return 1; }
	rm -f "$BIDEF"
	[ -n "$be_h" ] && [ "$(sha_of "$BIDES")" = "$be_h" ] || { say "the copy of the bide state differs"; rm -f "$BIDES"; return 1; }
	return 0
}

# Wait for the first (or next) stock pet, then export. 0 = BIDES is ready, 1 = stopped (reason in TZ_WHY), 2 = cancelled
# $1 = next: do not use the current window even if time is left, wait for the next pet (when the launch was deferred because the screen was off)
PETS=0
# exports tried at each pet (each takes at least a second: run_tool polls every second)
PET_TRIES=6
tz_ready() {
	TZ_WHY=
	tz_skip=0; [ "$1" = next ] && tz_skip=1
	while :; do
		bide_status
		say "bide status left_s=${BLEFT:-?} token=$BTOK pets_waited=$PETS"
		case $BTOK in
		MISMATCH) TZ_WHY="TrustZone token check MISMATCH (tzwdt-state)"; return 1 ;;
		UNSTABLE) TZ_WHY="TrustZone H unstable (tzwdt-state)"; return 1 ;;
		esac
		[ -n "$BLEFT" ] || { TZ_WHY="TrustZone status failed (tzwdt-state rc=$RC)"; return 1; }
		if [ $tz_skip = 0 ] && [ "$BTOK" = MATCH ] && [ "$BLEFT" -ge "$MIN_LEFT_EXPORT" ]; then
			fl_step export
			bide_export && { fl_log "Watchdog state exported (${XLEFT} s left in the window)"; return 0; }
			case $XRES in "handoff folder:"*) TZ_WHY=$XRES; return 1 ;; esac
			say "export conditions not met (token, left_s) -> waiting for the next pet"
			fl_step wait
			fl_log "Export conditions not met: waiting for the next pet"
			rm -f "$BIDEF" "$BIDES"
			bide_status
			[ -n "$BLEFT" ] || { TZ_WHY="TrustZone status failed (tzwdt-state rc=$RC)"; return 1; }
		fi
		if [ "$PETS" -ge "$TZ_CYCLES" ]; then
			TZ_WHY="TrustZone window not met after ${PETS} watchdog pets"; return 1
		fi
		PETS=$((PETS + 1))
		tz_skip=0
		W_WARNED=0
		att_stage safe:wait-pet
		say "waiting ${BLEFT} s for the next stock watchdog pet, then exporting at once"
		fl_log "Waiting for the TrustZone watchdog pet (about ${BLEFT} s)"
		fl_left "$BLEFT"
		wait_secs "$BLEFT" 15 || return 2
		# At the pet: export at once, and again every second for a few seconds. The pet's token is checked against the buffer
		# the daemon shares with TrustZone, and the next TrustZone command of anyone reuses that buffer; a status call first was
		# too late once on a phone (token UNVERIFIED 3 s after the pet), and a whole period of 480 s was lost waiting for the
		# next one. An export before the pet fails its left_s check, one during it finds the counter moving; both are tried
		# again. What a failed export left is deleted by bide_export; the status below is the way the loop went before.
		pw_n=0
		while [ $pw_n -lt "$PET_TRIES" ]; do
			fl_step export
			bide_export && { fl_log "Watchdog state exported at the pet (${XLEFT} s left in the window)"; return 0; }
			case $XRES in "handoff folder:"*) TZ_WHY=$XRES; return 1 ;; esac
			pw_n=$((pw_n + 1))
		done
		say "no export at the pet after $PET_TRIES tries (last: ${XRES:-none}) -> status"
		fl_step wait
	done
}

# dry run (wfe, bide, left 0). 0 passed, 1 stopped (DRY_WHY), 2 export again, 3 CPU1 lost, 4 cancelled
dry_run() {
	dr_try=1
	while :; do
		recheck dry || { DRY_WHY="$RECHECK_WHY"; return 1; }
		att_stage risk:dry
		cpu_step dry 60 --dry handoff --blob "$BUNDLE" --pmem-base "$PMEM_PA" --park-base "$PARK_PA" --park wfe --tzwdt-state "$BIDES" --min-left-s 0
		dr_rc=$RC
		att_stage safe:dry-done
		[ "$dr_rc" = 0 ] && return 0
		case $RES in
		*HANDOFF-CPU1-LOST*) att_stage risk:cpu1-lost; DRY_WHY="self-test: CPU1 did not come back (HANDOFF-CPU1-LOST)"; return 3 ;;
		*REFUSED-TZ-COUNTER* | *REFUSED-TZ-BUFFER* | *EXPORT-TZBUF*) DRY_WHY="$RES"; return 2 ;;
		*HANDOFF-ABORTED-CPU1-NOT-IN-STUB* | *ABORTED-CPU1-NOT-PARKED* | *REFUSED-TABLE-UNSTABLE* | *HANDOFF-CPU1-LATE*) ;;
		*) DRY_WHY="self-test failed rc=$dr_rc ${RES:-}"; return 1 ;;
		esac
		[ "$dr_rc" = 137 ] && { DRY_WHY="self-test timed out"; return 1; }
		[ $dr_try -ge "$DRY_TRIES" ] && { DRY_WHY="self-test failed ${dr_try} times: $RES"; return 1; }
		dr_try=$((dr_try + 1))
		ui_tick || { DRY_WHY="cancelled ($CANCEL_HOW)"; return 4; }
	done
}

# just before the launch: wake the screen -> panel 0x3 -> watchdog -d 4 -> 0x46 -> start reading the card. 0 ready, 1 stopped, 2 deferred (next pet)
prelaunch() {
	PRE_WHY=
	wait_close
	toast "Switching to Android..."
	pl_i=1
	while [ $pl_i -le 3 ]; do
		wake
		$SLEEP 1
		panel_val
		say "wake $pl_i: brightness=$(bright) panel reset line=$PV"
		[ "$PV" = 0x00000003 ] && break
		pl_i=$((pl_i + 1))
	done
	[ "$PV" = 0x00000003 ] || { PRE_WHY="the screen did not turn on (panel 0x00801614=$PV)"; return 2; }
	if key_down || [ -f "$S/cancel" ]; then rm -f "$S/cancel"; PRE_WHY="cancelled (just before the switch)"; return 1; fi
	att_stage risk:watchdog-off
	wd_off || { PRE_WHY="watchdog did not pause (SSBI 0x2b1=$SV, expected 0x46)"; return 1; }
	card_ok || { PRE_WHY="$CARD_WHY"; return 1; }
	sd_start
	$SLEEP "$SD_PREFETCH_S"
	sd_alive || { PRE_WHY="SD card read stopped at once (card removed?)"; return 1; }
	panel_val
	[ "$PV" = 0x00000003 ] || { PRE_WHY="the screen turned off just before the switch (panel $PV)"; return 2; }
	return 0
}

# The real launch. If it returns, the loader refused or failed (QNX is still alive); on success it never returns.
launch() {
	hook_ok "the boot chooser hands over to Android"
	ATT_LAUNCH=$(epoch)
	att_stage launch
	result "launch bundle=$(kv "$SUMS" bundle) pmem=$PMEM_PA park=$PARK_PA"
	say "LAUNCH handoff-loader handoff --blob $BUNDLE --pmem-base $PMEM_PA --park-base $PARK_PA --park wfe --tzwdt-state $BIDES --min-left-s $LAUNCH_MIN_LEFT"
	sync
	sync
	"$CPU" -l "$CPULOG" handoff --blob "$BUNDLE" --pmem-base "$PMEM_PA" --park-base "$PARK_PA" --park wfe --tzwdt-state "$BIDES" --min-left-s "$LAUNCH_MIN_LEFT" > "$S/handoff.out" 2>&1 < /dev/null 5<&- 6<&-
	LRC=$?
	ATT_LAUNCH=
	att_stage safe:launch-returned
	awk '{ print "    " $0 }' "$S/handoff.out"
	LRES=$(last_line "$S/handoff.out" "LOADER RESULT")
	say "handoff returned rc=$LRC ${LRES:-(no RESULT line)}"
}

android_path() {
	rm -f "$S/.sdpid" "$S/.wdpid"
	att_begin
	say "Android path begin: fails $ATT_FB -> $((ATT_FB + 1)), armed=$ARMED"
	[ "$FL_ON" = 1 ] || { fl_begin boot; fl_step check; fl_log "Tools and kernel bundle verified (sha256)"; }
	wait_show 300
	cpu_step info 30 info || abort_android "self-test: handoff-loader info failed ($RES)"
	fl_log "handoff-loader info OK"
	ui_tick || abort_android "cancelled ($CANCEL_HOW)"
	if [ "$SELFTEST" = once ] && st_passed mmucycle5 && st_passed mmucycle1; then
		say "self-tests: this handoff-loader ($CPUSUM) has passed mmucycle1 and mmucycle5 before, skipping (selftest=once)"
		fl_log "Self-tests skipped (passed before with this handoff-loader)"
	else
		fl_log "Running the self-tests (mmucycle 1-5)"
		cpu_step mmucycle1 30 mmucycle --stage 1 || abort_android "self-test: mmucycle1 failed ($RES)"
		for s in 2 3 4 5 5s; do
			if [ "$s" = 5s ]; then
				cpu_step dry-mmucycle.$s 30 --dry mmucycle --stage 5 --solo || abort_android "self-test: dry-mmucycle 5 solo failed ($RES)"
			else
				cpu_step dry-mmucycle.$s 30 --dry mmucycle --stage "$s" || abort_android "self-test: dry-mmucycle $s failed ($RES)"
			fi
		done
		att_stage risk:mmucycle5
		cpu_step mmucycle5 30 mmucycle --stage 5 || abort_android "self-test: mmucycle5 failed ($RES)" keep mmucycle5-failed
		att_stage safe:selftest-done
		fl_log "Self-tests passed"
	fi
	ui_tick || abort_android "cancelled ($CANCEL_HOW)"
	fl_step reserve
	reserve bb2droid_trace 80000 "$PMEM_PA" || abort_android "memory reservation bb2droid_trace is 0x$rv_pa, expected 0x$PMEM_PA"
	reserve bb2droid_park 1000 "$PARK_PA" || abort_android "memory reservation bb2droid_park is 0x$rv_pa, expected 0x$PARK_PA"
	fl_log "Memory reserved: bb2droid_trace at 0x$PMEM_PA, bb2droid_park at 0x$PARK_PA"
	fl_step verify
	recheck check || abort_android "$RECHECK_WHY"
	cpu_step check 90 --check handoff --blob "$BUNDLE" --pmem-base "$PMEM_PA" --park-base "$PARK_PA" --park wfe || abort_android "self-test: handoff check failed ($RES)"
	fl_log "Bundle re-verified (sha256), loader check passed"
	PETS=0
	TZ_NEXT=
	while :; do
		fl_step wait
		tz_ready $TZ_NEXT
		tz_rc=$?
		TZ_NEXT=
		case $tz_rc in
		0) ;;
		2) abort_android "cancelled ($CANCEL_HOW)" ;;
		*) abort_android "$TZ_WHY" ;;
		esac
		fl_step dry
		dry_run
		case $? in
		0) fl_log "Dry run passed" ;;
		2) say "the dry run did not accept the TrustZone state ($DRY_WHY) -> next pet"; fl_log "Dry run: TrustZone state not accepted, next pet"; rm -f "$BIDEF" "$BIDES"; continue ;;
		3) wait_close; result "cpu1-lost"; say "ANDROID-ABORT: $DRY_WHY"; fl_log "$DRY_WHY"; fl_end fail "CPU1 did not come back to BB10." "Hold the power key for 15 s to restart."; dlg_info "CPU1 did not come back to BB10.\nHold the power key for 15 s to restart." "Restart needed"; finish 1800 "$INFO_ID" ;;
		4) abort_android "$DRY_WHY" ;;
		*) abort_android "$DRY_WHY" ;;
		esac
		ui_tick || abort_android "cancelled ($CANCEL_HOW)"
		try_marker
		fl_step wake
		prelaunch
		case $? in
		0) fl_log "Screen on, watchdog paused, SD card reading" ;;
		2)
			sd_stop; wd_on; rm -f "$BIDEF" "$BIDES"
			if [ "$PETS" -ge "$TZ_CYCLES" ]; then abort_android "$PRE_WHY"; fi
			say "launch deferred: $PRE_WHY -> next pet"
			fl_log "Deferred: $PRE_WHY. Waiting for the next window"
			toast "The screen is off, so the switch waits about 8 min. Keep the screen on."
			wait_show 480
			TZ_NEXT=next
			continue
			;;
		*) abort_android "$PRE_WHY" ;;
		esac
		if [ "$ARMED" != 1 ]; then
			recheck rehearsal-launch || abort_android "$RECHECK_WHY"
			say "armed=0: rehearsal finished. handoff-loader handoff would have been called here (the loader checks the time left)"
			sd_stop; wd_on; rm -f "$BIDEF" "$BIDES"
			att_undo
			result "rehearsal-ok bundle=$(kv "$SUMS" bundle)"
			fl_step handover
			fl_log "Rehearsal: stopped before the handover"
			fl_end ok "Rehearsal finished: every step passed." "Nothing was handed over. BB10 stays on."
			end_info "Every step up to the switch passed (not armed).\nBB10 stays on." "Rehearsal finished"
			finish $FIN_S "$INFO_ID"
		fi
		recheck launch || abort_android "$RECHECK_WHY"
		fl_step handover
		fl_log "Handing over to Linux"
		launch
		fl_log "The loader returned: $(s_clean "${LRES:-rc=$LRC}")"
		sd_stop; wd_on
		case $LRES in
		*REFUSED-TZ-LEFT* | *REFUSED-TZ-COUNTER*)
			rm -f "$BIDEF" "$BIDES"
			[ "$PETS" -ge "$TZ_CYCLES" ] && abort_android "loader refused: $LRES"
			say "launch refused (TrustZone time or counter) -> next pet"
			wait_show 480
			continue
			;;
		*) abort_android "loader refused or failed: rc=$LRC ${LRES:-}" ;;
		esac
	done
}

# ---------------------------------------------------------------- autostart hook failsafe
# The autostart hook (bb10/autostart-hook) raises HOOKC before each start of the root boot chain and starts nothing once
# it holds 3. A start was healthy when BB10 was still running HOOK_OK_S after the chain reached this add-on
# (hook-confirm, started by start.sh, also when the chooser is turned off), or when the chooser hands over to Android
# (launch): then the count is deleted. The file is in the mode-777 /var/rootdata and belongs to the stock app's user:
# here it is only deleted (rm removes a link, not what it points to) and never opened on the way, since another app could
# put something there whose reading blocks (the launch runs with the PMIC watchdog paused). Only `status`, run by hand,
# reads the value to show it.
hook_count() {
	hc_v=
	[ -f "$HOOKC" ] && [ ! -L "$HOOKC" ] && hc_v=$(awk 'NR == 1 { print; exit }' "$HOOKC" 2>/dev/null)
	is_uint "$hc_v" || hc_v=
	print -r - "$hc_v"
}
hook_ok() { # reason
	if [ -e "$HOOKC" ] || [ -L "$HOOKC" ] || [ -e "$HOOKC.new" ] || [ -L "$HOOKC.new" ]; then
		rm -f "$HOOKC" "$HOOKC.new"
		sync
		say "autostart hook: start count deleted: $1"
	fi
	return 0
}
do_hook_confirm() {
	base_ok || { say "hook-confirm: security check failed: $SEC_WHY - the autostart hook's start count stays"; exit 1; }
	$SLEEP "$HOOK_OK_S"
	hook_ok "BB10 has run ${HOOK_OK_S} s since the boot chain started"
}

# ---------------------------------------------------------------- off signal and run lock
disabled() { [ -f "$S/disable" ]; }
# the Android flow (Android from boot, go, the app's "Start Android") runs one at a time: state/run.pid
flow_lock() {
	if alive "$S/run.pid"; then FLOW_WHY="already running (pid $(pid_of "$S/run.pid"))"; return 1; fi
	print -r - "$$ $BOOT" > "$S/run.pid"
}

# ---------------------------------------------------------------- boot flow
do_boot() {
	base_ok || { say "security check failed: $SEC_WHY - doing nothing (reinstall)"; exit 1; }
	if disabled; then say "disable file present: doing nothing"; exit 0; fi
	flow_lock || { say "$FLOW_WHY"; exit 0; }
	say "==== boot-chooser boot begin pid=$$ boot=$BOOT"
	rm -f "$BIDEF" "$BIDES" "$S/cancel"
	for lg in "$CPULOG" "$S/pmem-object.log"; do
		[ -f "$lg" ] && [ "$(sum_of "$lg" | awk -F: '{print $2}')" -gt 1048576 ] && mv -f "$lg" "$lg.1"
	done
	load_cfg
	say "config: default=$DEFAULT auto=$AUTO_CFG boot_dialog=$BOOT_DIALOG countdown=$COUNTDOWN skip_key=$SKIPKEY armed=$ARMED pmem=$PMEM_PA park=$PARK_PA max_fails=$MAX_FAILS selftest=$SELFTEST"
	if [ "$SETTLE_S" -gt 0 ]; then
		say "settle ${SETTLE_S} s (meanwhile 'sh .../boot-chooser.sh disable' turns it off)"
		$SLEEP "$SETTLE_S"
	fi
	if disabled; then say "disable file appeared: stopping"; finish 0; fi
	# the verdict comes after the settle pause, so a card FAT that mounts late does not make it miss the markers
	eval_prev
	say "fails=$FAILS quick=$QUICK prev=$PREV_NOTE"
	read_next
	if [ "$BOOT_DIALOG" = 0 ]; then
		result "bbos: no chooser at boot (boot_dialog=0)"
		say "boot_dialog=0: BB10 without the chooser (Android can still be started from the app)"
		finish 0
	fi
	# lock: while locked, wait for the unlock (unlock_wait_s). If it stays locked, this boot is BB10. When unknown, never proceed automatically
	lock_now
	if [ "$LOCK" = screenLocked ] || [ "$LOCK" = passwordLocked ]; then
		say "locked ($LOCK): waiting up to ${UNLOCK_WAIT_S} s for the unlock"
		uw=0
		while [ $uw -lt "$UNLOCK_WAIT_S" ]; do
			disabled && { say "disable file appeared: stopping"; finish 0; }
			$SLEEP 3; uw=$((uw + 3))
			lock_now
			[ "$LOCK" = screenLocked ] || [ "$LOCK" = passwordLocked ] || break
		done
		say "waited ${uw} s for the unlock -> $LOCK"
		if [ "$LOCK" = screenLocked ] || [ "$LOCK" = passwordLocked ]; then
			result "bbos: still locked after ${UNLOCK_WAIT_S} s ($LOCK)"
			finish 0
		fi
	fi
	say "lock state: $LOCK${LOCK_RAW:+ (isDeviceLocked=$LOCK_RAW)}"
	# preflight
	PRE_OK=1; PRE_WHY=; PRE_SOFT=0
	if ! tools_ok; then PRE_OK=0; PRE_WHY=$TOOLS_WHY
	elif ! bundle_ok; then PRE_OK=0; PRE_WHY=$BUNDLE_WHY
	elif ! card_ok; then PRE_OK=0; PRE_WHY=$CARD_WHY; PRE_SOFT=1
	fi
	say "preflight: ok=$PRE_OK ${PRE_WHY}"
	if [ $PRE_OK = 0 ]; then
		result "bbos: not ready: $PRE_WHY"
		ui_fail "$PRE_WHY"
		if [ $PRE_SOFT = 1 ]; then toast "$UF_CAUSE Staying on BB10."; finish 6; fi
		dlg_info "$UF_CAUSE\n$UF_DO" "Android is not available"
		finish 300 "$INFO_ID"
	fi
	AUTO=$AUTO_CFG; WHY=
	[ "$AUTO" = 0 ] && WHY="auto start is off in Settings"
	[ "$NEXT" = android ] && { DEFAULT=android; AUTO=1; WHY=; }
	if [ "$FAILS" -ge "$MAX_FAILS" ]; then AUTO=0; WHY="the last ${FAILS} Android attempts were not confirmed"; fi
	[ "$QUICK" = 1 ] && { AUTO=0; WHY="the last Android attempt came back to BB10 early"; }
	bpct=$(batt_pct)
	[ -n "$bpct" ] || say "battery level unreadable ($BATT): the battery check is skipped"
	if [ -n "$bpct" ] && [ "$bpct" -lt "$MIN_BATTERY" ]; then AUTO=0; WHY="battery is at ${bpct}%"; fi
	[ "$LOCK" = unknown ] && { AUTO=0; WHY="the lock state is unknown"; }
	if [ "$NEXT" = bbos ]; then
		result "bbos: chosen in Android (B2DNEXT.TXT=bbos)"
		toast "Staying on BB10, as chosen in Android."
		finish 6
	fi
	if key_down; then
		say "the skip key is held down -> BB10"
		result "bbos: skip key"
		toast "Skipped with the volume key. Staying on BB10."
		finish 6
	fi
	choose "$AUTO" "$WHY"
	if [ "$SAVE" = 1 ]; then
		cfg_set default "$CHOICE" && say "saved $CHOICE as the default"
	fi
	if [ "$CHOICE" != android ]; then
		result "bbos: chosen ($HOW)"
		if [ "$HOW" = key ]; then toast "Skipped with the volume key. Staying on BB10."; finish 6; fi
		finish 0
	fi
	android_path
}

# ---------------------------------------------------------------- commands used by hand
# go: take the Android path now, without the chooser (a rehearsal when armed=0). Used to test right after installing, within the same boot.
do_go() { # $1 = app: after Start Android on the app screen (a process detached from serve). Lock and battery are checked again, and a stop is reported to the app
	go_from=${1:-ssh}
	case $go_from in ssh | app) ;; *) go_from=ssh ;; esac
	base_ok || { say "go stopped: $SEC_WHY"; exit 1; }
	flow_lock || { say "$FLOW_WHY"; [ "$go_from" = app ] && st_notice "A switch is already in progress."; exit 1; }
	say "==== boot-chooser go($go_from) pid=$$ boot=$BOOT"
	rm -f "$BIDEF" "$BIDES" "$S/cancel"
	load_cfg
	fl_begin "$go_from"
	fl_step check
	say "config: armed=$ARMED pmem=$PMEM_PA park=$PARK_PA selftest=$SELFTEST go_confirm=$GO_CONFIRM"
	eval_prev
	say "fails=$FAILS prev=$PREV_NOTE (go ignores the conditions for automatic start)"
	if [ "$go_from" = app ]; then
		lock_now
		# a request from the app is honoured only when the phone is definitely unlocked (unknown is refused too)
		[ "$LOCK" = notLocked ] || go_fail "the phone is locked or its lock state is unknown ($LOCK)"
		bpct=$(batt_pct)
		[ -n "$bpct" ] || say "battery level unreadable ($BATT): the battery check is skipped"
		[ -n "$bpct" ] && [ "$bpct" -lt "$MIN_BATTERY" ] && go_fail "battery ${bpct}% is below ${MIN_BATTERY}%"
		fl_log "Phone unlocked, battery ${bpct:-?}%"
	fi
	tools_ok || go_fail "$TOOLS_WHY"
	fl_log "Switch tools verified (sha256, trusted)"
	bundle_ok || go_fail "$BUNDLE_WHY"
	fl_log "Kernel bundle verified (sha256)"
	card_ok || go_fail "$CARD_WHY"
	fl_log "Android SD card found"
	if [ "$go_from" = app ] && [ "$GO_CONFIRM" = system ]; then
		if [ "$ARMED" = 1 ]; then gc_t="Start Android now?"; gc_b="go=Start Android"; gc_m="Boot Chooser asked to start Android. BB10 will close and Android starts in about 5-8 min.\nYou can cancel in the app."
		else gc_t="Run a rehearsal?"; gc_b="go=Start rehearsal"; gc_m="Boot Chooser asked for a rehearsal: every step up to the switch, then BB10 stays on."; fi
		ASK_TMO=$CONFIRM_TIMEOUT
		if ! dlg_ask chooser_confirm "$gc_t" "$gc_m" "$(j_buttons "cancel=Cancel" "$gc_b")" 0 || [ "$ASK_CTX" != go ]; then
			say "go(app): not confirmed on the system dialog ($ASK_HOW $ASK_CTX)"
			result "bbos: not confirmed (system dialog)"
			fl_end cancel "The switch was not confirmed." "BB10 stays on."
			finish 2
		fi
		fl_log "Confirmed on the system dialog"
	fi
	android_path
}
go_fail() {
	say "go stopped: $1"
	ui_fail "$1"
	fl_log "Stopped: $1"
	fl_end fail "$UF_CAUSE" "$UF_DO"
	if [ "$go_from" = app ]; then
		result "aborted (app): $1"
		end_info "$UF_CAUSE\n$UF_DO" "Can't start Android"
		finish $FIN_S "$INFO_ID"
	fi
	rm -f "$S/run.pid"
	exit 1
}
do_status() {
	BOOT=$(boot_of)
	load_cfg
	say "boot-chooser status boot=$BOOT"
	if base_ok; then say "folder permissions: OK ($A, data, init, state = drwx------ root)"; else say "folder permissions: $SEC_WHY"; fi
	say "addon: $( [ -f "$A/init/start.sh" ] && print start.sh || print 'start.sh missing' ), disable: $( disabled && print yes || print no )"
	say "config: default=$DEFAULT auto=$AUTO_CFG boot_dialog=$BOOT_DIALOG countdown=$COUNTDOWN skip_key=$SKIPKEY armed=$ARMED pmem=$PMEM_PA park=$PARK_PA"
	say "config: max_fails=$MAX_FAILS quick_fail_s=$QUICK_FAIL_S selftest=$SELFTEST min_left_export=$MIN_LEFT_EXPORT launch_min_left=$LAUNCH_MIN_LEFT tz_cycles=$TZ_CYCLES settle_s=$SETTLE_S unlock_wait_s=$UNLOCK_WAIT_S countdown_update=$COUNTDOWN_UPDATE"
	say "fails=$(get_fails) last: $(cat "$S/last" 2>/dev/null)"
	ds_h=$(hook_count)
	say "autostart hook start count: ${ds_h:-none} (the hook starts nothing at 3; deleted after a healthy start)"
	[ -f "$S/attempt" ] && say "attempt (in progress or previous): $(awk 'index($0, "nonce=") != 1 { printf "%s ", $0 }' "$S/attempt")"
	[ -f "$S/attempt.prev" ] && say "attempt.prev: $(awk 'index($0, "nonce=") != 1 { printf "%s ", $0 }' "$S/attempt.prev")"
	if tools_ok; then say "tools: sha256 and trust OK (handoff-loader cksum $CPUSUM)"; else say "tools: $TOOLS_WHY"; fi
	if bundle_ok; then say "bundle: OK (sha256 $(kv "$SUMS" bundle))"; else say "bundle: $BUNDLE_WHY"; fi
	if card_ok; then say "card: OK (A02Q)"; else say "card: $CARD_WHY"; fi
	ds_b=$(batt_pct)
	if [ -n "$ds_b" ]; then say "battery: ${ds_b}% (min_battery=$MIN_BATTERY)"; else say "battery: unreadable ($BATT) - the battery check is skipped"; fi
	if mk_key; then say "card marker key: present (state/marker.key)"; else say "card marker key: missing (token markers are not accepted)"; fi
	if rundir_safe; then say "run folder (tzwdt state): OK"; else say "run folder (tzwdt state): $SEC_WHY - as it is, the Android path stops at the export"; fi
	MK=
	lock_now; say "lock: $LOCK (isDeviceLocked=${LOCK_RAW:-none})"
	if app_gid; then say "app: $APPDN gid=$APPGID"; else say "app: $APP_WHY"; fi
	say "app channel: $(perm_of "$CH") / request $(perm_of "$CH/request") / status $(perm_of "$CH/status"): $(cat "$CH/status" 2>/dev/null | awk 'NR > 1 { printf "%s ", $0 }')"
	alive "$S/serve.pid" && say "serve: pid $(pid_of "$S/serve.pid")" || say "serve: not running"
	alive "$S/run.pid" && say "running: pid $(pid_of "$S/run.pid")"
	return 0
}
do_probe() {
	BOOT=$(boot_of)
	load_cfg
	say "boot-chooser probe boot=$BOOT (read only, no dialog is shown)"
	say "buttons($BTN): $( [ -r "$BTN" ] && awk 'index($0, "bid_") == 1 { printf "%s ", $0 }' "$BTN" || print 'unreadable' )"
	say "brightness CurrentBrightness=$(bright)  pbrain DisplayIsActive=$(pps_get /pps/services/pbrain/state DisplayIsActive)"
	say "navigator/state backlightTimeoutSeconds=$(pps_get "$NAVST" backlightTimeoutSeconds)"
	lock_now
	say "lock isDeviceLocked: $LOCK (raw ${LOCK_RAW:-none}) - lock lines of navigator/state: $(cat "$NAVST" 2>/dev/null | awk 'index($0, "ock") { printf "%s | ", $0 }')"
	say "lock, legacy query isDeviceLockScreenUp raw: $(lock_auto_raw)"
	say "battery StateOfCharge=$(batt_pct)"
	if card_ok; then say "card: OK (A02Q)"; else say "card: $CARD_WHY"; fi
	say "card partition 1 mount: $(mount 2>/dev/null | awk '/emmc\/sd0/ { printf "%s ", $0 }')"
	say "card markers: B2DOK.TXT=$(card_marker B2DOK.TXT || print none) B2DNEXT.TXT=$(card_marker B2DNEXT.TXT || print none) B2DTRY.TXT=$(card_marker B2DTRY.TXT || print none)"
	say "run folder: $(perm_of "$RUNDIR")  /var/rootdata: $(perm_of /var/rootdata)  verdict: $(rundir_safe && print OK || print "$SEC_WHY")"
	if tools_ok; then
		say "tools OK (handoff-loader $CPUSUM). mmucycle1 passed=$(st_passed mmucycle1 && print yes || print no) mmucycle5 passed=$(st_passed mmucycle5 && print yes || print no)"
		bide_status
		say "TZ: left_s=${BLEFT:-?} token=$BTOK"
		panel_val
		say "panel reset line 0x00801614=$PV"
		ssbi_2b1
		say "SSBI 0x2b1=$SV (on 0xc6, off 0x46)"
	else
		say "tools: $TOOLS_WHY (TrustZone and panel reads skipped)"
	fi
	say "reset cause codes (latest first): $(reset_codes)"
	return 0
}
do_dialog_test() {
	load_cfg
	BOOT=$(boot_of)
	[ -n "$1" ] && in_rng "$1" 3 600 && COUNTDOWN=$1
	say "dialog-test: showing only the chooser (no handoff; settings and the failure count are not changed). countdown=$COUNTDOWN default=$DEFAULT"
	choose 1 ""
	say "dialog-test result: CHOICE=$CHOICE HOW=$HOW SAVE=$SAVE (not saved)"
	$SLEEP 1
	dlg_close
}
do_wait_test() {
	load_cfg
	wt=${1:-40}; in_rng "$wt" 5 600 || wt=40
	say "wait-test: progress window for ${wt} s (tests cancel, hide, the volume key, the cancel file). No handoff"
	W_WARNED=0
	wait_show $((wt + 15))
	if wait_secs "$wt" 15; then say "wait-test: waited to the end (no cancel)"; else say "wait-test: cancelled ($CANCEL_HOW)"; fi
	wait_close
	$SLEEP 1
	dlg_close
}
do_wake_test() {
	load_cfg
	panel_val; say "wake-test before: brightness=$(bright) panel=$PV"
	wake
	$SLEEP 1
	panel_val; say "wake-test after 1 s: brightness=$(bright) panel=$PV"
	$SLEEP 4
	panel_val; say "wake-test after 5 s: brightness=$(bright) panel=$PV"
}
SET_KEYS="default auto boot_dialog countdown skip_key armed pmem park max_fails quick_fail_s selftest min_left_export launch_min_left tz_cycles settle_s ask_timeout min_battery sd_prefetch_s dry_tries countdown_update unlock_wait_s confirm_timeout dialog_icon go_confirm boot_app"
do_set() {
	[ $# = 2 ] || { say "usage: set <key> <value>"; return 1; }
	ds_ok=0
	for k in $SET_KEYS; do [ "$1" = "$k" ] && ds_ok=1; done
	[ $ds_ok = 1 ] || { say "unknown key: $1 (accepted keys: $SET_KEYS)"; return 1; }
	case $2 in "" | *[!A-Za-z0-9._:-]*) say "the value has characters that are not allowed: $2"; return 1 ;; esac
	cfg_set "$1" "$2" || { say "could not write the setting"; return 1; }
	load_cfg
	say "set $1=$2 -> values in effect after validation: default=$DEFAULT auto=$AUTO_CFG boot_dialog=$BOOT_DIALOG countdown=$COUNTDOWN skip_key=$SKIPKEY armed=$ARMED max_fails=$MAX_FAILS"
}
# turning off: stops the boot flow and serve, and keeps btool from registering the privileged and physical-memory tools as trusted at the next boot
do_disable() {
	: > "$S/disable"; : > "$S/cancel"
	[ -f "$DATA/trusted.full" ] || cp "$DATA/trusted" "$DATA/trusted.full" 2>/dev/null
	print -r - "boot-chooser.sh" > "$DATA/trusted.new" && chmod 600 "$DATA/trusted.new" && mv -f "$DATA/trusted.new" "$DATA/trusted"
	[ -w "$CH/status" ] && print -r - "state::down${NL}t::$(epoch)" >> "$CH/status" 2>/dev/null
	alive "$S/serve.pid" && kill "$(pid_of "$S/serve.pid")" 2>/dev/null
	rm -f "$S/serve.pid"
	sync
	say "disable: neither the boot flow nor the app service runs from the next boot on (only the autostart hook's ten-minute check does). The trust list holds only boot-chooser.sh (the four tools and sha256-file are not registered at the next boot). A flow in progress is cancelled too"
}
do_enable() {
	rm -f "$S/disable"
	if [ -f "$DATA/trusted.full" ]; then
		cp "$DATA/trusted.full" "$DATA/trusted.new" && chmod 600 "$DATA/trusted.new" && mv -f "$DATA/trusted.new" "$DATA/trusted"
	fi
	sync
	say "enable: trust list $(awk '{ printf "%s ", $0 }' "$DATA/trusted"). If the tools were not trusted in this boot, they work after a reboot"
}

# ---------------------------------------------------------------- app channel (serve)
# gid of the app: the group of the folder /apps/<dname> for the dname the installer wrote to state/app (a development-mode
#   BAR gets 900..999; the folder owner is 89). On the phone /apps/<dname> is 89:<gid> drwxrwxr-x and exists before the
#   first launch.
app_gid() {
	APPGID=; APPDN=; APP_WHY=
	[ -f "$APPF" ] || { APP_WHY="app not installed (no state/app)"; return 1; }
	APPDN=$(kv "$APPF" dname)
	case $APPDN in "$APPID".testDev_*) ;; *) APP_WHY="unexpected app dname: $APPDN"; return 1 ;; esac
	case $APPDN in *[!A-Za-z0-9._]*) APP_WHY="bad characters in the app dname"; return 1 ;; esac
	ag=$(ls -ldn "$APPS/$APPDN" 2>/dev/null | awk 'NR == 1 { print $3 " " $4 }')
	[ -n "$ag" ] || { APP_WHY="$APPS/$APPDN is missing (app not installed)"; return 1; }
	[ "${ag%% *}" = "$APPOWNER" ] || { APP_WHY="$APPS/$APPDN owner is ${ag%% *} (expected $APPOWNER)"; return 1; }
	in_rng "${ag#* }" 900 999 || { APP_WHY="app gid ${ag#* } is outside the dev-mode range 900..999"; return 1; }
	[ "$(kv "$APPF" gid)" = "${ag#* }" ] || { APP_WHY="app gid ${ag#* } differs from the installed record $(kv "$APPF" gid) (another BAR with the same id?) - reinstall the app (bb10/boot-chooser-app/install.sh)"; return 1; }
	APPGID=${ag#* }
	return 0
}
CH_ON=0
# /pps/services/bb2droid (0711 root), request (root:<gid> 0620: only the app writes, nobody reads), status (root:<gid> 0640).
#   chown and chmod on PPS objects work the way the stock installer scripts use them on the installer job object (chown 0:88, chmod 660).
#   ?nopersist: gone after a reboot (serve creates them anew at every boot).
ch_setup() {
	CH_ON=0; CH_WHY=
	if [ "$TEST" = 1 ]; then
		[ -p "$CH/request" ] || { CH_WHY="test FIFO $CH/request is missing"; return 1; }
		[ -f "$CH/status" ] || : > "$CH/status"
		CH_ON=1; return 0
	fi
	[ -d "$CH" ] || mkdir "$CH" 2>/dev/null
	chown 0:0 "$CH" 2>/dev/null; chmod 711 "$CH" 2>/dev/null
	case $(perm_of "$CH") in "drwx--x--x 0 0") ;; *) CH_WHY="permissions of $CH are $(perm_of "$CH") (must be drwx--x--x 0 0)"; return 1 ;; esac
	for co in request:620:-rw--w---- status:640:-rw-r-----; do
		co_n=${co%%:*}; co_r=${co#*:}; co_m=${co_r%%:*}; co_p=${co_r#*:}
		rm -f "$CH/$co_n" 2>/dev/null
		: > "$CH/$co_n$PPSNP" 2>/dev/null || { CH_WHY="could not create $co_n"; return 1; }
		chown "0:$APPGID" "$CH/$co_n" 2>/dev/null && chmod "$co_m" "$CH/$co_n" 2>/dev/null || { CH_WHY="chown/chmod of $co_n failed"; rm -f "$CH/$co_n"; return 1; }
		[ "$(perm_of "$CH/$co_n")" = "$co_p 0 $APPGID" ] || { CH_WHY="permissions of $co_n are $(perm_of "$CH/$co_n") (must be $co_p 0 $APPGID)"; rm -f "$CH/$co_n"; return 1; }
	done
	CH_ON=1
}
st_set() { # state [ack]
	[ "$CH_ON" = 1 ] || return 0
	print -r - "state::$1${2:+${NL}ack::$2}${NL}t::$(epoch)" >> "$CH/status" 2>/dev/null
	[ "$TEST" = 1 ] && print -r - "state::$1${2:+ ack::$2}" >> "$CH/status.log"
	return 0
}
# Validate one request (PPS delta text). Accepted: req::<verb> n::<number>.<epoch> [arg::<a-z0-9_=, up to 32 characters>]
#   verbs: hello refresh seen go cancel set reset choose
#   A delta omits attributes whose value did not change (writing the same req and arg again sends only n): the last req and arg are remembered
SERVE_LAST_N=
SERVE_DONE=0
SERVE_REQ=
SERVE_ARG=
REQ_VERBS="hello refresh seen go cancel set reset choose"
req_handle() {
	rq=$(print -r - "$1" | pps_attr req)
	rn=$(print -r - "$1" | pps_attr n)
	[ -n "$rq$rn" ] || return 0
	if [ -n "$rq" ]; then SERVE_REQ=$rq; else rq=$SERVE_REQ; fi
	if print -r - "$1" | awk 'BEGIN { f = 1 } { l = $0; if (substr(l, 1, 1) == "[") { b = index(l, "]"); if (b) l = substr(l, b + 1) } if (index(l, "arg:") == 1) f = 0 } END { exit f }'; then
		SERVE_ARG=$(print -r - "$1" | pps_attr arg)
	fi
	ra=$SERVE_ARG
	case " $REQ_VERBS " in *" $rq "*) ;; *) say "serve: dropped an unknown request (req length ${#rq})"; return 0 ;; esac
	rn_p=${rn%%.*}; rn_t=${rn#*.}
	case $rn in *.*) ;; *) rn_p=x ;; esac
	case $rn_p$rn_t in "" | *[!0-9]*) say "serve: dropped a request with a malformed nonce"; return 0 ;; esac
	{ [ ${#rn_p} -le 10 ] && [ ${#rn_t} -le 12 ]; } || { say "serve: the nonce is too long"; return 0; }
	[ "$rn" = "$SERVE_LAST_N" ] && return 0
	SERVE_LAST_N=$rn
	rq_now=$(epoch)
	if [ "$rn_t" -lt "$SERVE_DONE" ] || [ $((rq_now - rn_t)) -gt 120 ]; then say "serve: dropped a stale request ($rn)"; return 0; fi
	case $ra in *[!a-z0-9_=]*) say "serve: dropped a request whose arg has characters outside a-z0-9_="; st_notice "Request refused."; st_set idle "$rn"; return 0 ;; esac
	[ ${#ra} -le 32 ] || { say "serve: dropped a request whose arg is too long"; st_set idle "$rn"; return 0; }
	case $rq in
	hello | refresh) [ "$rq" = hello ] && say "serve: app hello n=$rn"; app_seen fg; st_info "$rn" ;;
	seen) case $ra in fg) app_seen fg ;; bg) rm -f "$S/app.fg" ;; esac; st_set idle "$rn" ;;
	go) req_go; st_set idle "$rn" ;;
	cancel) req_cancel; st_set idle "$rn" ;;
	set) req_set "$ra"; st_info "$rn" ;;
	reset) req_reset; st_info "$rn" ;;
	choose) req_choose "$ra"; st_set idle "$rn" ;;
	esac
}
app_seen() { print -r - "$(epoch)" > "$S/app.fg"; }
# the last result in one line (app screen and Details): "MM-DD HH:MM result"
last_short() { awk 'NR == 1 { t = substr($1, 3) " " $2; $1 = ""; $2 = ""; $3 = ""; s = $0; sub(/^ +/, "", s); print substr(t, 6, 11) " " substr(s, 1, 70) }' "$S/last" 2>/dev/null; }
# writes settings, readiness and the last result in one go (after the app's hello, refresh, set and reset; at serve start). $1 = ack (may be empty)
st_info() {
	load_cfg
	si_t=present; for t in sha256-file handoff-loader pmem-object tzwdt-state physmem-read; do [ -f "$DATA/$t" ] || si_t="missing ($t)"; done
	if [ -f "$BUNDLE" ] && [ -n "$(kv "$SUMS" bundle)" ]; then si_u=present; else si_u=missing; fi
	if card_ok; then si_c=ok; else si_c=missing; fi
	if rundir_safe; then si_f=ok; else si_f=unsafe; fi
	lock_now; case $LOCK in notLocked) si_l=unlocked ;; unknown) si_l=unknown ;; *) si_l=locked ;; esac
	si_b=$(batt_pct)
	si_r=1; si_w=
	if [ "$si_t" != present ]; then si_r=0; si_w="A switch tool is $si_t. Reinstall Boot Chooser from the computer."
	elif [ $si_u != present ]; then si_r=0; si_w="No Android kernel bundle. Install it from the computer."
	elif [ $si_c != ok ]; then si_r=0; si_w="The Android SD card was not found. Insert it."
	elif [ $si_f != ok ]; then si_r=0; si_w="/var/rootdata is not protected. As root: chmod +t /var/rootdata"
	elif [ -n "$si_b" ] && [ "$si_b" -lt "$MIN_BATTERY" ]; then si_r=0; si_w="Battery is at ${si_b}%. Charge it to ${MIN_BATTERY}% or more."
	fi
	# a flow that ended without a mark (it died or was turned off): write its end to the app screen
	if [ -f "$S/flow.cur" ] && ! alive "$S/run.pid"; then
		rm -f "$S/flow.cur"
		st_put flow done result fail why "The switch stopped unexpectedly." todo "BB10 stays on. Details are in boot.log."
	fi
	st_put state idle ack "$1" t "$(epoch)" \
		cfg "default=$DEFAULT;auto=$AUTO_CFG;countdown=$COUNTDOWN;skip=$SKIPKEY;boot=$BOOT_DIALOG;armed=$ARMED;confirm=$GO_CONFIRM" \
		info "fails=$(get_fails);maxf=$MAX_FAILS;card=$si_c;bundle=$si_u;tools=$si_t;folder=$si_f;lock=$si_l;batt=$si_b;ready=$si_r" \
		readywhy "$si_w" last "$(s_clean "$(last_short)")"
	[ "$TEST" = 1 ] && print -r - "info${1:+ ack::$1}" >> "$CH/status.log"
	return 0
}
# go: here only "no flow is running" is checked, then "go app" is started detached. Lock, battery, sha256, card and (with go_confirm=system) the system confirmation dialog are handled there
req_go() {
	if alive "$S/run.pid"; then st_notice "A switch is already in progress."; return 0; fi
	say "serve: Start Android confirmed in the app -> starting detached go app"
	trap "" HUP
	( sh "$SELF" go app >> "$S/boot.log" 2>&1 < /dev/null 6<&- & )
}
req_cancel() {
	if alive "$S/run.pid"; then : > "$S/cancel"; sync; say "serve: the app asked to cancel"; st_notice "Cancelling. BB10 stays on."
	else st_notice "Nothing to cancel."; fi
}
# what the app screen may change: fixed values of five keys only (armed, pmem and the rest only from a root shell)
req_set() {
	rs_k=${1%%=*}; rs_v=${1#*=}
	case $1 in
	default=android | default=bbos | auto=0 | auto=1 | countdown=5 | countdown=10 | countdown=20 | \
	skip_key=bid_minus | skip_key=bid_plus | skip_key=none | boot_dialog=0 | boot_dialog=1) ;;
	*) say "serve: setting not accepted: $(s_clean "$1")"; st_notice "That setting can't be changed here."; return 0 ;;
	esac
	cfg_set "$rs_k" "$rs_v" || { st_notice "Not saved."; return 0; }
	say "setting (app screen): $rs_k=$rs_v"
}
req_reset() {
	if alive "$S/run.pid"; then st_notice "A switch is in progress. Try again later."; return 0; fi
	put_fails 0; rm -f "$S/attempt"; sync; result "fails-reset (app)"; say "setting (app screen): fails=0"; st_notice "Attempts reset."
}
# only while the boot chooser is up (choose puts the number of that choice into state/choose.on)
req_choose() {
	case $1 in android | bbos) ;; *) return 0 ;; esac
	[ -f "$S/choose.on" ] || { st_notice "There is no boot choice to make now."; return 0; }
	print -r - "$1 $(cat "$S/choose.on")" > "$S/choice"
	say "serve: boot choice from the app screen: $1"
}
do_serve() {
	base_ok || { say "serve: security check failed: $SEC_WHY"; exit 1; }
	disabled && { say "serve: disable file present, not starting"; exit 0; }
	alive "$S/serve.pid" && { say "serve: already running (pid $(pid_of "$S/serve.pid"))"; exit 0; }
	print -r - "$$ $BOOT" > "$S/serve.pid"
	app_gid || { say "serve: $APP_WHY -> the app channel is not opened"; rm -f "$S/serve.pid"; exit 0; }
	ch_setup || { say "serve: could not set up the app channel: $CH_WHY"; rm -f "$S/serve.pid"; exit 1; }
	exec 6<> "$CH/request$PPSW" || { say "serve: could not open $CH/request"; rm -f "$S/serve.pid"; exit 1; }
	SERVE_DONE=$(epoch)
	rm -f "$S/app.fg"
	st_info ""
	say "==== boot-chooser serve pid=$$ app=$APPDN gid=$APPGID ($CH)"
	sv_empty=0
	while :; do
		# ?wait,delta: a single read of dd blocks until something changes (no CPU use or wake-ups while idle). Up to 4 KiB at a time
		sv_chunk=$(dd bs=4096 count=1 <&6 2>/dev/null)
		if disabled; then st_set down; say "serve: disable -> exit"; rm -f "$S/serve.pid"; exit 0; fi
		if [ -z "$sv_chunk" ]; then
			sv_empty=$((sv_empty + 1))
			if [ $sv_empty -ge 3 ]; then
				say "serve: 3 empty reads -> reopening in 5 s"
				$SLEEP 5
				exec 6<&-
				exec 6<> "$CH/request$PPSW" || { say "serve: could not reopen -> exit"; st_set down; rm -f "$S/serve.pid"; exit 1; }
				sv_empty=0
			fi
			continue
		fi
		sv_empty=0
		req_handle "$sv_chunk"
	done
}

cmd=${1:-status}
[ $# -gt 0 ] && shift
[ "$TEST" = 1 ] || [ "$(ls -ldn /proc/$$/as 2>/dev/null | awk '{print $3}')" = 0 ] || { say "not a root shell"; exit 1; }
if [ ! -d "$S" ]; then mkdir -p "$S" && chmod 700 "$S"; fi
BOOT=$(boot_of); [ -n "$BOOT" ] || BOOT=unknown
case $cmd in
boot) do_boot ;;
serve) do_serve ;;
hook-confirm) do_hook_confirm ;;
go) do_go "$@" ;;
status) do_status ;;
probe) do_probe ;;
dialog-test) do_dialog_test "$@" ;;
wait-test) do_wait_test "$@" ;;
toast-test) load_cfg; toast "Boot Chooser test toast"; dlg_hold 6 ;;
wake-test) do_wake_test ;;
set) do_set "$@" ;;
disable) do_disable ;;
enable) do_enable ;;
serve-restart)
	alive "$S/serve.pid" && kill "$(pid_of "$S/serve.pid")" 2>/dev/null
	rm -f "$S/serve.pid"
	trap "" HUP
	( sh "$SELF" serve >> "$S/boot.log" 2>&1 < /dev/null 6<&- & )
	say "serve restarted (look for the '==== boot-chooser serve' line in boot.log)" ;;
cancel) : > "$S/cancel"; sync; say "cancel request left (a wait in progress sees it within 1 s)" ;;
reset) put_fails 0; rm -f "$S/attempt"; sync; hook_ok "reset by hand"; say "fails=0, attempt deleted" ;;
ok) put_fails 0; rm -f "$S/attempt"; result "android-ok (manual)"; say "fails=0" ;;
log) n=${1:-60}; is_uint "$n" || n=60; [ -f "$S/boot.log" ] && awk -v n="$n" '{ l[NR % n] = $0 } END { for (i = NR - n + 1; i <= NR; i++) if (i > 0) print l[i % n] }' "$S/boot.log" ;;
*) say "unknown command $cmd (status probe dialog-test wait-test toast-test wake-test set disable enable serve-restart cancel reset ok log go)"; exit 1 ;;
esac
exit 0
}

main "$@" < /dev/null
