#!/usr/bin/env bash
# D5-2a's live test on the test server (hot-patch-ops.md 4.2 and 15, D5-2a "Live"), run by the integrator on the host
# once world, zones, UCS, login and hs-control run a build with the servertalk hello. It starts extra dynamic zone
# processes beside the running server and reads world's log; it changes no file, setting or database.
#
#   live-d5-2a.sh check                 every running peer linked up through the hello: world's log has an
#                                       "accepted" line per zone, UCS and hs-control link, and no refusal
#   live-d5-2a.sh old-zone <bin-dir>    starts one zone from an older release (a build before D5-2a, for example
#                                       /server/releases/<D5-1 sha>/bin): world must refuse it with a clear line
#                                       ("sent message ... before its hello" or "sent no hello within 10 s") and
#                                       never boot a zone in it
#   live-d5-2a.sh window <st:min> <accepted|refused>
#                                       starts one zone of this build that says another release's window
#                                       (HS_SERVERTALK_WINDOW): 2:1 (the next release, min_peer one below its version,
#                                       overlapping ours) must be accepted and speak servertalk 1; 3:2 must be refused
#                                       by world and log its own refusal of world
#   live-d5-2a.sh all <old-bin-dir>     check, old-zone, window 2:1 accepted, window 3:2 refused
#
# Environment: C (container, default hailstorm-server), NEW (this build's bin folder in the container, default
# /server/bin), WAIT (seconds to wait for each zone, default 15).
set -uo pipefail

C=${C:-hailstorm-server}
NEW=${NEW:-/server/bin}
WAIT=${WAIT:-15}
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
dx() { docker exec "$C" sh -c "$1"; }

world_log() { dx 'ls -t /server/logs/world_*.log 2>/dev/null | head -1'; }

# start_zone <tag> <bin-dir> [env assignment]: a dynamic zone, its log in /server/logs/d5-2a-<tag>.log, its pid in
# /tmp/d5-2a-<tag>.pid inside the container
start_zone() {
	local tag=$1 bin=$2 envs=${3:-}
	dx "[ -x '$bin/zone' ]" || { echo "no zone binary in $bin (inside $C)"; exit 2; }
	# the shell's pid is the zone's: exec replaces it
	docker exec -d "$C" sh -c "echo \$\$ > /tmp/d5-2a-$tag.pid; cd /server && exec env $envs '$bin/zone' > /server/logs/d5-2a-$tag.log 2>&1"
	sleep 1
}

stop_zone() {
	local tag=$1
	dx "[ -f /tmp/d5-2a-$tag.pid ] && kill \$(cat /tmp/d5-2a-$tag.pid) 2>/dev/null; rm -f /tmp/d5-2a-$tag.pid" || true
}

# wait_for <file> <regex>: up to WAIT seconds
wait_for() {
	local f=$1 re=$2 i
	for ((i = 0; i < WAIT * 2; i++)); do
		dx "sed 's/\x1b\[[0-9;]*m//g' '$f' 2>/dev/null | grep -qE '$re'" && return 0
		sleep 0.5
	done
	return 1
}

lines_since() { # lines of world's log after line <n> that match <regex>
	local log=$1 from=$2 re=$3
	dx "tail -n +$((from + 1)) '$log' | grep -E '$re'"
}

check() {
	local log
	log=$(world_log)
	[ -n "$log" ] || { fail "no world log in /server/logs"; return; }
	echo "world log: $log"
	local accepted
	accepted=$(dx "grep -cE 'Servertalk peer \[[A-Za-z]+\] at .* accepted' '$log'")
	[ "${accepted:-0}" -gt 0 ] && pass "$accepted servertalk peers accepted by world" || fail "no 'Servertalk peer ... accepted' line in $log"
	dx "grep -oE 'Servertalk peer \[[A-Za-z]+\] at [^ ]+ build \[[^]]*\] role \[[^]]*\] window \[[0-9,]+\] accepted with ours \[[0-9,]+\] speaking servertalk \[[0-9]+\]' '$log' | sed -E 's/ at [^ ]+//' | sort | uniq -c"
	local refused
	refused=$(dx "grep -cE 'Servertalk peer .* refused' '$log'")
	[ "${refused:-0}" = 0 ] && pass "no peer refused" || echo "NOTE: $refused refusal lines in $log (expected only after old-zone or window tests)"
	dx "grep -hE 'Servertalk server at .* (accepted|sent no hello|refused)' /server/logs/world_*.log /server/logs/zone/*.log /server/logs/ucs_*.log /server/logs/hs_control_*.log 2>/dev/null | sed -E 's/^.*(Servertalk server)/\1/; s/ at [^ ]+ / /' | sort | uniq -c | sort -rn | head -10"
}

old_zone() {
	local bin=${1:?old release bin folder, inside the container}
	local log from
	log=$(world_log)
	from=$(dx "wc -l < '$log'")
	start_zone old "$bin"
	if wait_for "$log" 'Servertalk peer \[Zone\] at .* refused: it sent (message|no hello)'; then
		pass "world refused the old zone"
		lines_since "$log" "$from" 'Servertalk peer \[Zone\] at .* refused' | head -2
	else
		fail "world did not log a refusal of the old zone within ${WAIT} s"
	fi
	local acc
	acc=$(lines_since "$log" "$from" 'Servertalk peer \[Zone\] at .* accepted' | wc -l)
	[ "$acc" = 0 ] && pass "no zone link accepted while the old zone tried" || echo "NOTE: $acc zone links accepted meanwhile (another zone connecting?)"
	stop_zone old
}

window() {
	local w=${1:?window, for example 2:1} want=${2:?accepted or refused}
	local tag log from
	tag=window-${w/:/-}
	log=$(world_log)
	from=$(dx "wc -l < '$log'")
	start_zone "$tag" "$NEW" "HS_SERVERTALK_WINDOW=$w"
	wait_for "/server/logs/d5-2a-$tag.log" "HS_SERVERTALK_WINDOW set" && pass "the zone says window $w" || fail "the zone did not log its HS_SERVERTALK_WINDOW"
	if [ "$want" = accepted ]; then
		if wait_for "/server/logs/d5-2a-$tag.log" 'Servertalk server at .*Zone.? link.* accepted'; then
			pass "the zone accepted world"
			dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2a-$tag.log | grep -E 'Servertalk server at .*Zone.? link' | head -1"
		else
			fail "the zone did not accept world"
		fi
		if wait_for "$log" 'Servertalk peer \[Zone\] at .* window \[[0-9]+,'"${w%%:*}"'\] accepted with ours .*speaking servertalk \[1\]'; then
			pass "world accepted the $w zone, speaking servertalk 1"
		else
			fail "world did not accept the $w zone"
		fi
	else
		if wait_for "$log" 'Servertalk peer \[Zone\] at .* refused: the peer needs servertalk'; then
			pass "world refused the $w zone"
			lines_since "$log" "$from" 'Servertalk peer \[Zone\] at .* refused' | head -1
		else
			fail "world did not refuse the $w zone"
		fi
		if wait_for "/server/logs/d5-2a-$tag.log" 'Servertalk server at .*Zone.? link.* refused: the peer speaks servertalk'; then
			pass "the zone refused world too, and backs off"
			dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2a-$tag.log | grep -E 'Servertalk server at .*refused' | head -1"
		else
			fail "the zone did not log its refusal of world"
		fi
	fi
	stop_zone "$tag"
}

cmd=${1:-}; shift || true
case "$cmd" in
	check) check ;;
	old-zone) old_zone "$@" ;;
	window) window "$@" ;;
	all)
		old=${1:?old release bin folder}
		check; old_zone "$old"; window 2:1 accepted; window 3:2 refused
		;;
	*) sed -n '2,24p' "$0"; exit 2 ;;
esac
[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
