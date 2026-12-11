#!/system/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Mobile data on the Android root shell (test kernel), as a developer aid: starts qmi-query's data
# command in the background, waits for the call's settings, and shows or removes a netd network
# for rmnet0 so that a ping can leave through the modem before the Android side exists. Runs on the
# phone as root (mksh and toybox).
#
#   sh modem-data.sh install SHA256 [FILE]            copies FILE (default /data/local/tmp/qmi-query)
#                                                     into a folder only root can open, if its
#                                                     SHA-256 is SHA256 (tools/modem-sim/out/
#                                                     qmi-query.sha256); start runs only that copy
#   sh modem-data.sh start [--stop-rild] OPTIONS      qmi-query data's options, required: -a APN (the
#                                                     carrier's) or -p N, usually with -i rmnet0
#   sh modem-data.sh status                           the settings file and rmnet0, no addresses
#   sh modem-data.sh netd-up                          a netd network with rmnet0 as the default
#   sh modem-data.sh netd-down                        removes that network
#   sh modem-data.sh ping                             3 pings to 8.8.8.8 and 1.1.1.1 through rmnet0
#   sh modem-data.sh stop                             asks the daemon to end (it stops a call it
#                                                     started; a call it bound to stays up)
#
# The kernel's QMUX device: when $DEV exists, the program always uses it (-d; qmi-query itself refuses
# /dev/mem then). Only one program may hold it: start refuses while it cannot be opened (rild holds it
# on a telephony build), unless --stop-rild is given, which stops rild (setprop ctl.stop
# vendor.ril-daemon) and waits for the device.
#
# Files: B=/data/local/modem-bin (root 0700): the program, its SHA-256, the program's output (log).
# E=/data/local/modem/qmi-data.env: the settings, written by the program (0640, real addresses, stays
# on the phone); its folder is root's, 2750, group = the Android-side app's (Q20ModemData), which
# watches it. netd-up is a stop-gap: no DNS (the resolver is configured only by Android's connectivity
# service), and Android does not know the network, so apps see no connection.

B=${QMI_BIN_DIR:-/data/local/modem-bin}
Q=$B/qmi-query
E=${QMI_DATA_ENV:-/data/local/modem/qmi-data.env}
L=$B/qmi-data.log
DEV=${QMI_DEVICE:-/dev/smdcntl0}
APP=org.q20.modemdata
NETID=${QMI_DATA_NETID:-1099}

say() { echo "MODEMDATA $*"; }
fail() { say "error $*"; exit 1; }

envval() { # <key>
	sed -n "s/^$1=//p" "$E" 2>/dev/null
}

hash_of() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }

# The device can be opened now (nobody else holds it).
probe() { (exec 3<>"$DEV") 2>/dev/null; }

case ${1:-} in
install)
	want=${2:-}
	src=${3:-/data/local/tmp/qmi-query}
	echo "$want" | grep -qE '^[0-9a-f]{64}$' || fail "usage: install SHA256 [FILE]"
	umask 077
	mkdir -p "$B" && chmod 700 "$B" || fail "cannot make $B"
	chown 0:0 "$B" 2>/dev/null
	rm -f "$Q.new"
	cp "$src" "$Q.new" 2>/dev/null || fail "cannot copy $src"
	# The copy is what is checked: the source folder may be writable by others.
	[ "$(hash_of "$Q.new")" = "$want" ] || { rm -f "$Q.new"; fail "sha256 differs from the one given"; }
	chmod 700 "$Q.new" && mv -f "$Q.new" "$Q" || fail "cannot install"
	echo "$want" > "$Q.sha256"
	say "installed $Q"
	;;
start)
	shift
	stop_rild=0
	if [ "${1:-}" = --stop-rild ]; then
		stop_rild=1
		shift
	fi
	[ -x "$Q" ] && [ -f "$Q.sha256" ] || fail "not installed: sh modem-data.sh install SHA256 [FILE]"
	[ "$(hash_of "$Q")" = "$(cat "$Q.sha256")" ] || fail "sha256 of $Q differs from the installed one"
	if [ -f "$E.pid" ] && kill -0 "$(cat "$E.pid")" 2>/dev/null; then
		fail "already running pid=$(cat "$E.pid")"
	fi
	[ $# -gt 0 ] || fail "usage: start [--stop-rild] -a APN|-p N [-i rmnet0] (qmi-query data's options; the APN is the carrier's)"
	if [ -e "$DEV" ]; then
		if ! probe; then
			[ $stop_rild = 1 ] || fail "$DEV is busy (rild holds it on a telephony build): stop telephony first, or start --stop-rild"
			setprop ctl.stop vendor.ril-daemon
			i=0
			while ! probe && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
			probe || fail "$DEV still busy after stopping rild"
			say "rild stopped (start it again with: setprop ctl.start vendor.ril-daemon)"
		fi
		set -- -d "$DEV" "$@"
	fi
	# The settings folder: root's, readable by the app's group only; new files take the folder's group.
	D=$(dirname "$E")
	gid=$(stat -c %g "/data/user_de/0/$APP" 2>/dev/null || stat -c %g "/data/data/$APP" 2>/dev/null)
	[ -n "$gid" ] || { gid=0; say "warning $APP not installed: the settings are readable by root only"; }
	mkdir -p "$D" && chown "0:$gid" "$D" && chmod 2750 "$D" || fail "cannot prepare $D"
	rm -f "$E.stop"
	umask 027
	nohup "$Q" data -o "$E" "$@" > "$L" 2>&1 &
	echo $! > "$E.pid"
	say "started pid=$! log=$L"
	# The Android-side app (Q20ModemData) watches the folder; tell it to look again in case the folder
	# did not exist when it started.
	am broadcast -a org.q20.modemdata.CHECK -n org.q20.modemdata/.CheckReceiver > /dev/null 2>&1
	i=0
	while [ $i -lt 30 ]; do
		s=$(envval STATE)
		[ "$s" = up ] && break
		grep -q '^QMIQ RESULT' "$L" && break
		sleep 1
		i=$((i + 1))
	done
	say "state=${s:-none} after ${i}s"
	grep -E '^QMIQ (data|runtime|dataformat|iface|RESULT)' "$L" | tail -n 20
	;;
status)
	say "state=$(envval STATE) mode=$(envval MODE) iface=$(envval IFACE) apn=$(envval APN) family=$(envval FAMILY) mtu=$(envval MTU)"
	say "ipv4=$([ -n "$(envval IPV4)" ] && echo set || echo none) prefix4=$(envval PREFIX4) ipv6=$([ -n "$(envval IPV6)" ] && echo set || echo none)"
	if [ -f "$E.pid" ] && kill -0 "$(cat "$E.pid")" 2>/dev/null; then say "daemon running"; else say "daemon not running"; fi
	# No address of any kind: the link line ends before "link/", the IPv4 line keeps the prefix only.
	ip -o link show rmnet0 2>&1 | sed 's/ *link\/.*//' | while read -r l; do say "link $l"; done
	p=$(ip -o -4 addr show rmnet0 2>/dev/null | sed -n 's/.* inet [0-9.]*\/\([0-9]*\).*/\1/p' | sed -n 1p)
	say "addr ipv4 $([ -n "$p" ] && echo "set /$p" || echo none)"
	cat /proc/net/dev 2>/dev/null | grep rmnet0 | while read -r l; do say "counters $l"; done
	grep -c '^QMIQ skip' "$L" 2>/dev/null | while read -r n; do say "log skipped_lines=$n"; done
	tail -n 5 "$L" 2>/dev/null | while read -r l; do say "log $l"; done
	;;
netd-up)
	[ "$(envval STATE)" = up ] || { say "error state is not up"; exit 1; }
	ifc=$(envval IFACE)
	ndc network create "$NETID" 2>&1 | while read -r l; do say "ndc create: $l"; done
	ndc network interface add "$NETID" "$ifc" 2>&1 | while read -r l; do say "ndc interface: $l"; done
	ndc network route add "$NETID" "$ifc" 0.0.0.0/0 2>&1 | while read -r l; do say "ndc default via rmnet: $l"; done
	ndc network default set "$NETID" 2>&1 | while read -r l; do say "ndc default: $l"; done
	;;
netd-down)
	ndc network default clear 2>&1 | while read -r l; do say "ndc default clear: $l"; done
	ndc network destroy "$NETID" 2>&1 | while read -r l; do say "ndc destroy: $l"; done
	;;
ping)
	for h in 8.8.8.8 1.1.1.1; do
		ping -c 3 -W 3 -I rmnet0 "$h" 2>&1 | tail -n 2 | while read -r l; do say "ping $h: $l"; done
	done
	;;
stop)
	touch "$E.stop"
	i=0
	while [ $i -lt 15 ] && [ -f "$E.pid" ] && kill -0 "$(cat "$E.pid")" 2>/dev/null; do sleep 1; i=$((i + 1)); done
	say "state=$(envval STATE)"
	grep -E '^QMIQ (data stop|release|RESULT)' "$L" | while read -r l; do say "$l"; done
	rm -f "$E.stop" "$E.pid"
	;;
*)
	say "usage: install SHA256 [FILE] | start [--stop-rild] [options] | status | netd-up | netd-down | ping | stop"
	exit 2
	;;
esac
