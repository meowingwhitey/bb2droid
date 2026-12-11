#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Read-only view of what stock BB10's radio stack publishes about the SIM, the network and
# mobile data, on a BlackBerry Classic running BB10. It reads the radio stack's PPS status
# objects (the list below) and prints state words and small numbers only. Runs as root, fed on
# standard input:
#
#   ssh <phone> 'sh -s' < tools/modem-sim/bb10-sim-status.sh                 (stage read)
#   ssh <phone> 'sh -s watch 10 6' < tools/modem-sim/bb10-sim-status.sh
#
# stage
#   check               which objects exist and are readable (names only), awk self-test
#   read                every object of the list, masked (the default)
#   watch [n=5] [s=5]   read n times (1-60), s seconds apart (1-60)
#   list                names of the objects in the radio stack's PPS folders (names only)
#   object <path>       one more object, as read does; <path> is relative to /pps and starts
#                       with services/cellular/, services/cds/, services/radioctrl/,
#                       services/ims/ or system/modem/; no control object
#
# Objects (path under /pps; the publisher, from the radio file system's pps.conf and the
# daemons' strings):
#   services/cellular/radioctrl/status_public, status_private, status_cell_public,
#     status_cell_private                   cellular-control: power, technology, service,
#                                           serving network, signal bars, roaming, data
#   services/cellular/uicc/card0/status_public, status_private, status_ons
#                                           cellular-services: SIM card and application state
#   services/cellular/sms/status            cellular-services: SMS service state
#   services/cellular/engineering/status_common, status_eutra, status_utra, status_geran
#                                           cellular-services: engineering-screen values
#   services/cds/cnice/status               cellular-control: mobile data connections
#   services/radioctrl/modem0/status_private, services/radioctrl/modem0/ssr/ssr_status,
#   system/modem/controlStatus              modem and restart state
#   services/ims/status_public              IMS state
#   services/cellular-voice-service/status_private, services/cellular/audio/status
#                                           call state
#
# Masking. A PPS line is attribute:encoding:value. Printed: SIMSTAT <object> <attribute>=<value>,
# where value is
#   - the value, if it is a number of at most six digits (an optional sign and up to three
#     decimals), true or false, or a word: a letter, then letters, digits, space, '_', '.', '+',
#     '/', '-', at most 32 characters, without a run of seven digits and without a run of eight
#     hexadecimal characters;
#   - '#' otherwise, and always for attributes whose name says identifier, number, address,
#     location or secret: IMEI, IMSI, ICCID, MSISDN, MEID, ESN, serial, MDN, MIN, subscriber,
#     phone, number, user, password, key, PIN, PUK, cell, LAC/TAC, SID/NID, PCI/PSC, GID,
#     address, DNS, gateway, MAC, location, latitude, longitude, SIP, URI.
# A JSON value is taken apart into its "key":value pairs (strings, numbers, true, false), each
# printed as <attribute>.<key> under the same rules; arrays and other shapes print as '#'. The
# raw objects are never printed and nothing is written: not to PPS, not to a file.
#
# Rules: POSIX sh for BB10's ksh; echo, cat, ls, awk and sleep only (no head, printf, rmdir).
# BB2DROID_PPS_ROOT (default /pps) is for the host test.

PPS=${BB2DROID_PPS_ROOT:-/pps}
OBJECTS="services/cellular/radioctrl/status_public
services/cellular/radioctrl/status_private
services/cellular/radioctrl/status_cell_public
services/cellular/radioctrl/status_cell_private
services/cellular/uicc/card0/status_public
services/cellular/uicc/card0/status_private
services/cellular/uicc/card0/status_ons
services/cellular/sms/status
services/cds/cnice/status
services/radioctrl/modem0/status_private
services/radioctrl/modem0/ssr/ssr_status
system/modem/controlStatus
services/ims/status_public
services/cellular-voice-service/status_private
services/cellular/audio/status
services/cellular/engineering/status_common
services/cellular/engineering/status_eutra
services/cellular/engineering/status_utra
services/cellular/engineering/status_geran"
FOLDERS="services/cellular services/cellular/radioctrl services/cellular/uicc/card0
services/cellular/sms services/cellular/engineering services/cds/cnice services/radioctrl
services/radioctrl/modem0 services/radioctrl/PDN_status services/ims system/modem"

MASK='
function digits7(s) { return s ~ /[0-9][0-9][0-9][0-9][0-9][0-9][0-9]/ }
function hex8(s) { return s ~ /[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]/ }
function denied(k,   l) {
	l = tolower(k)
	if (l ~ /imei|imsi|iccid|msisdn|meid|esn|serial|mdn|subscriber|impi|impu|puid|msin|phone|number|passw|secret|token|user|cellid|cell_id|bssid|bsid|latitude|longitude|location|smsc|address|addr|dns|gateway|netmask|mac/) return 1
	if (l ~ /(^|[_.])(min|lac|tac|ci|eci|cid|sid|nid|pci|psc|gid|gid1|gid2|key|pin|puk|uri|sip|ip|ipv4|ipv6)($|[_.])/) return 1
	return 0
}
function number_ok(v,   w, n) {
	w = v
	sub(/^-/, "", w)
	if (w ~ /^[0-9]+$/) return length(w) <= 6
	if (w ~ /^[0-9]+\.[0-9]+$/) { n = index(w, "."); return n - 1 <= 6 && length(w) - n <= 3 }
	return 0
}
function safe(v) {
	if (v == "") return ""
	if (number_ok(v) || v == "true" || v == "false") return v
	if (length(v) <= 32 && v ~ /^[A-Za-z][A-Za-z0-9_ .+\/-]*$/ && !digits7(v) && !hex8(v)) return v
	return "#"
}
function clean(k) { gsub(/[^A-Za-z0-9_.-]/, "?", k); return substr(k, 1, 48) }
function emit(k, v) {
	k = clean(k)
	print "SIMSTAT " obj " " k "=" (denied(k) ? (v == "" ? "" : "#") : safe(v))
}
function json(k, v,   re, pair, c, key, val, n) {
	re = "\"[A-Za-z0-9_.-]+\"[ ]*:[ ]*(\"[^\"]*\"|-?[0-9][0-9.]*|true|false)"
	n = 0
	while (n < 60 && match(v, re)) {
		pair = substr(v, RSTART, RLENGTH)
		v = substr(v, RSTART + RLENGTH)
		c = index(pair, ":")
		key = substr(pair, 2, c - 3)
		sub(/[ ]+$/, "", key)
		sub(/"$/, "", key)
		val = substr(pair, c + 1)
		sub(/^[ ]+/, "", val)
		if (val ~ /^"/) { val = substr(val, 2, length(val) - 2) }
		emit(k "." key, val)
		n++
	}
	if (n == 0) emit(k, "#json")
}
/^@/ { next }
{
	a = index($0, ":")
	if (a < 2) next
	k = substr($0, 1, a - 1)
	rest = substr($0, a + 1)
	b = index(rest, ":")
	if (b < 1) next
	enc = substr(rest, 1, b - 1)
	v = substr(rest, b + 1)
	if (enc == "json") json(k, v)
	else emit(k, v)
	lines++
}
END { print "SIMSTAT " obj " attributes=" lines + 0 }
'

say() { echo "SIMSTAT $*"; }

read_object() { # <path relative to PPS>
	f=$PPS/$1
	if [ ! -e "$f" ]; then say "$1 absent"; return 0; fi
	if [ ! -r "$f" ]; then say "$1 unreadable"; return 0; fi
	cat "$f" 2>/dev/null | awk -v obj="$1" "$MASK"
}

read_all() {
	for o in $OBJECTS; do read_object "$o"; done
}

selftest() {
	t=$(echo "imsi::0123
rssi:n:-85
card_state::ready
count::12345678
name::ABC1234567
blob:json:{\"state\":\"ok\",\"id\":\"123456789\",\"bars\":3}" | awk -v obj=t "$MASK" | awk '{printf "%s ", $3}')
	if [ "$t" = "imsi=# rssi=-85 card_state=ready count=# name=# blob.state=ok blob.id=# blob.bars=3 attributes=6 " ]; then
		say "check awk self-test ok"
	else
		say "check awk self-test FAILED: $t"
		return 1
	fi
}

stage=${1:-read}
case $stage in
check)
	selftest || exit 1
	for o in $OBJECTS; do
		f=$PPS/$o
		if [ ! -e "$f" ]; then say "check $o absent"
		elif [ -r "$f" ]; then say "check $o readable"
		else say "check $o unreadable"; fi
	done
	say "END rc=0"
	;;
read)
	selftest > /dev/null || { say "END rc=1 awk self-test failed"; exit 1; }
	read_all
	say "END rc=0"
	;;
watch)
	n=${2:-5}
	s=${3:-5}
	case $n in ''|*[!0-9]*) say "END rc=2 usage"; exit 2;; esac
	case $s in ''|*[!0-9]*) say "END rc=2 usage"; exit 2;; esac
	if [ "$n" -lt 1 ] || [ "$n" -gt 60 ] || [ "$s" -lt 1 ] || [ "$s" -gt 60 ]; then say "END rc=2 usage"; exit 2; fi
	selftest > /dev/null || { say "END rc=1 awk self-test failed"; exit 1; }
	i=1
	while [ "$i" -le "$n" ]; do
		say "round $i/$n"
		read_all
		[ "$i" -lt "$n" ] && sleep "$s"
		i=$((i + 1))
	done
	say "END rc=0"
	;;
list)
	for d in $FOLDERS; do
		if [ -d "$PPS/$d" ]; then
			ls "$PPS/$d" 2>/dev/null | awk -v d="$d" '{n = $0; if (n ~ /[0-9][0-9][0-9][0-9][0-9][0-9][0-9]/ || n ~ /@/) n = "#"; gsub(/[^A-Za-z0-9_.-]/, "?", n); print "SIMSTAT list " d "/" n}'
		else
			say "list $d absent"
		fi
	done
	say "END rc=0"
	;;
object)
	p=${2:-}
	case $p in
	services/cellular/*|services/cds/*|services/radioctrl/*|services/ims/*|system/modem/*) ;;
	*) say "END rc=2 usage: path not under an allowed folder"; exit 2;;
	esac
	case $p in
	*..*|*control*|*/) say "END rc=2 usage: not a status object"; exit 2;;
	esac
	selftest > /dev/null || { say "END rc=1 awk self-test failed"; exit 1; }
	read_object "$p"
	say "END rc=0"
	;;
*)
	say "END rc=2 usage: check | read | watch [n] [s] | list | object <path>"
	exit 2
	;;
esac
