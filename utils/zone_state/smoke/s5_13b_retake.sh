#!/usr/bin/env bash
# Zone ownership, slice S5-13b live checks (docs/server/zone-state.md 16.16; step5-plan.md S5-13b; owner answer
# 2026-12-15): at Hailstorm:UnitMode 2 a lapsed lease alone no longer stops the zone. A long tick of the zone's own
# code (#zonestate hang, longer than ZoneState:OwnerLeaseMS) lets the lease lapse; nobody took the zone, so the zone
# reads its hs_zone_owner row, takes the lease again and runs on. An epoch moved in SQL while the lease had lapsed
# still stops it (abandon). Run on the Docker host of the test server with world and zones built from a branch with
# S5-13b; nobody in ZONE and no process for it.
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/s5_13b_retake.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR            a GM of status 255 (the quests use #zone, #zonestate owner, #zonestate hang)
#   SQL             runs SQL on its stdin against the player DB (hs_zone_owner, rule_values). Never printed
#   ZONE            the zone under test (default qeynos2)
#   PORT            the UDP port of the zone process started by hand (default 7099; free and published)
#   ZONE_BIN        the zone binary in the container (default /server/bin/zone, run from /server)
#   HSC_CONTAINER   the server container (default hailstorm-server)
#   HANG            seconds of the long tick in the unmoved phase (default 5); HANG_MOVED in the moved phase (default 8)
#   FINAL_UNIT_MODE Hailstorm:UnitMode at the end, also after a failure or Ctrl-C (default 0)
#   S513B_LOGS      where the zone output and probe logs are copied (default /tmp/s5_13b_retake)
#
# Hailstorm:UnitMode 2 and ZoneState:AllowFaultCommands true are set in rule_values (every rule set) for the run only;
# the process started here reads them at boot. At the end UnitMode goes back to FINAL_UNIT_MODE and
# AllowFaultCommands to false, also after a failure or Ctrl-C.
#
# Steps (PASS/FAIL per check, exit 1 if any failed):
#   1. unmoved: the process boots ZONE and takes it at epoch E; the GM plays s5_13b_hang.quest (enters ZONE, lease
#      held, #zonestate hang HANG, lease held again); the zone logs "let its lease lapse in a long tick ... took its
#      lease again at epoch [E]" and no "lost its ownership"; the row is still at epoch E on the process's host with a
#      live lease; the process still runs 10 s later
#   2. moved: the GM plays s5_13b_moved.quest (#zonestate hang HANG_MOVED); 4 s into the spin (the renewer stopped
#      renewing after 3 s with no tick end) the epoch is taken by hand in SQL; after the tick the zone logs "lost its
#      ownership at epoch [E]: its epoch moved" (INFO says whether the zone's own re-read found it, "while its lease
#      had lapsed", or the renewer's next round did) and the process ends
#   3. the rules go back
set -u
[ $# -eq 4 ] && [ -n "${SQL:-}" ] || { sed -n '9,23p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
port=${PORT:-7099}
zone_bin=${ZONE_BIN:-/server/bin/zone}
hang=${HANG:-5}
hang_moved=${HANG_MOVED:-8}
final_mode=${FINAL_UNIT_MODE:-0}
logs=${S513B_LOGS:-/tmp/s5_13b_retake}
host=$1 user=$2 pass_=$3 char=$4
work=$(mktemp -d)
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }
mkdir -p "$logs"

[[ $zone =~ ^[a-z0-9_]+$ ]] || { echo "ZONE must be a short name"; exit 2; }
[ -n "$(sql "SHOW TABLES LIKE 'hs_zone_owner'")" ] || { echo "no hs_zone_owner in the player DB (migration 33)"; exit 2; }

pid_of() { docker exec "$container" pgrep -f "^$zone_bin $zone:$port\$" | head -1; }
out_of() { docker exec "$container" sh -c "cat /tmp/s5_13b_$1.out 2>/dev/null"; }
keep_out() { out_of "$1" >"$logs/$1.out"; }
wait_for() { # wait_for SECONDS CMD...: true once CMD succeeds within SECONDS
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
# grep_out TAG PATTERN: the console output with brackets dropped from both (the stock colorizer moves them)
grep_out() { out_of "$1" | tr -d '[]' | grep -q -- "$(printf '%s' "$2" | sed 's/\\\[//g; s/\\\]//g')"; }
count_out() { out_of "$1" | tr -d '[]' | grep -c -- "$2"; }
gone() { [ -z "$(pid_of)" ]; }
start_zone() { # start_zone TAG
	docker exec "$container" rm -f "/tmp/s5_13b_$1.out"
	docker exec -d "$container" sh -c "cd /server && exec $zone_bin $zone:$port >/tmp/s5_13b_$1.out 2>&1"
}
stop_zone() { # TERM, then KILL after 30 s
	local pid
	pid=$(pid_of)
	[ -n "$pid" ] || return 0
	docker exec "$container" kill -TERM "$pid"
	wait_for 30 sh -c "! docker exec $container kill -0 $pid 2>/dev/null" ||
		{ info "zone process $pid still runs after 30 s: KILL"; docker exec "$container" kill -KILL "$pid"; }
}
set_rule() { # set_rule NAME VALUE: every rule set; a row is made where none is
	sql "UPDATE rule_values SET rule_value = '$2' WHERE rule_name = '$1'" || return 1
	sql "INSERT INTO rule_values (ruleset_id, rule_name, rule_value, notes) SELECT rs.ruleset_id, '$1', '$2',
		's5-13b smoke' FROM rule_sets rs WHERE NOT EXISTS (SELECT 1 FROM rule_values v WHERE v.ruleset_id =
		rs.ruleset_id AND v.rule_name = '$1')" || return 1
	[ "$(sql "SELECT COUNT(*) FROM rule_values WHERE rule_name = '$1' AND rule_value <> '$2'")" = 0 ]
}
quest() { # quest FILE HANG -> $work/FILE with the placeholders filled in
	sed -e "s/@ZONE@/$zone/g" -e "s/@HANG@/$2/g" -e "s/@HANG_WAIT@/$(($2 + 4))/g" "$here/$1" >"$work/$1"
	echo "$work/$1"
}
cleanup() {
	stop_zone
	set_rule Hailstorm:UnitMode "$final_mode" && echo "Hailstorm:UnitMode is back to $final_mode" ||
		echo "!! set Hailstorm:UnitMode back to $final_mode by hand (rule_values)"
	set_rule ZoneState:AllowFaultCommands false && echo "ZoneState:AllowFaultCommands is back to false" ||
		echo "!! set ZoneState:AllowFaultCommands back to false by hand (rule_values)"
	cp "$work"/*.log "$logs"/ 2>/dev/null
	echo "== zone output and probe logs copied to $logs"
}
trap cleanup EXIT

[ -z "$(pid_of)" ] || { failed "a process for $zone:$port already runs"; exit 1; }
set_rule Hailstorm:UnitMode 2 && pass "Hailstorm:UnitMode 2 set" || { failed "could not set Hailstorm:UnitMode 2"; exit 1; }
set_rule ZoneState:AllowFaultCommands true && pass "ZoneState:AllowFaultCommands on for the run" ||
	{ failed "could not set ZoneState:AllowFaultCommands"; exit 1; }

tag=retake
start_zone "$tag"
if ! wait_for 90 grep_out "$tag" "ZoneOwner: took zone \[$zone\]"; then
	failed "no 'ZoneOwner: took zone [$zone]' within 90 s"
	out_of "$tag" | grep -E "ZoneOwner|Error|error" | tail -5 | sed 's/^/  /'
	keep_out "$tag"
	exit 1
fi
l=$(out_of "$tag" | tr -d '[]' | grep -o "ZoneOwner: took zone $zone ([0-9]*) instance 0 at epoch [0-9]*" | tail -1)
zone_id=$(printf '%s' "$l" | sed -n 's/.*(\([0-9]*\)) instance.*/\1/p')
e=$(printf '%s' "$l" | sed -n 's/.*at epoch \([0-9]*\).*/\1/p')
[ -n "$zone_id" ] && [ "${e:-0}" -ge 1 ] && pass "took $zone ($zone_id) at epoch $e" || { failed "no epoch in '$l'"; exit 1; }
row_host=$(sql "SELECT host FROM hs_zone_owner WHERE zone_id = $zone_id AND instance_id = 0")
wait_for 60 grep_out "$tag" "Zone thread started" || info "no 'Zone thread started' line within 60 s"
sleep 3

# --- 1. unmoved: a long tick, nobody takes the zone
echo "== unmoved: #zonestate hang $hang"
q=$(quest s5_13b_hang.quest "$hang")
timeout 300 "$probe" "$host" "$user" "$pass_" --char "$char" --seconds 120 --quest "$q" >"$work/hang.log" 2>&1
rc=$?
s=$(grep -o 'QUEST SUMMARY: .*' "$work/hang.log" | tail -1)
[ "$rc" = 0 ] && pass "s5_13b_hang.quest: ${s#QUEST SUMMARY: }" ||
	{ failed "s5_13b_hang.quest: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/hang.log" | sed 's/^/  /'; }
grep_out "$tag" "zonestate hang by" && pass "the zone thread spun ${hang} s" || failed "no 'zonestate hang by' line"
if grep_out "$tag" "took its lease again at epoch \[$e\]"; then
	pass "the zone took its lapsed lease again at epoch $e and ran on"
	out_of "$tag" | grep "took its lease again" | tail -1 | sed 's/^/  /'
else
	failed "no 'took its lease again at epoch [$e]' (did the lease lapse? HANG must exceed ZoneState:OwnerLeaseMS)"
fi
! grep_out "$tag" "lost its ownership" && pass "no 'lost its ownership'" || failed "the zone logged 'lost its ownership'"
r=$(sql "SELECT CONCAT(epoch, ' ', host, ' ', lease_until > NOW(3)) FROM hs_zone_owner WHERE zone_id = $zone_id AND instance_id = 0")
[ "$r" = "$e $row_host 1" ] && pass "the row is at epoch $e on host $row_host with a live lease" ||
	failed "the row is '$r', not '$e $row_host 1'"
sleep 10
[ -n "$(pid_of)" ] && pass "the process still runs 10 s after the long tick" || failed "the process ended"

# --- 2. moved: the epoch is taken by hand while the lease has lapsed
echo "== moved: #zonestate hang $hang_moved, the epoch taken by hand 4 s in"
hangs=$(count_out "$tag" "zonestate hang by")
q=$(quest s5_13b_moved.quest "$hang_moved")
timeout 300 "$probe" "$host" "$user" "$pass_" --char "$char" --seconds 90 --quest "$q" >"$work/moved.log" 2>&1 &
probe_pid=$!
if wait_for 60 sh -c "[ \"\$(docker exec $container sh -c 'cat /tmp/s5_13b_$tag.out' | tr -d '[]' | grep -c 'zonestate hang by')\" -gt $hangs ]"; then
	sleep 4
	sql "UPDATE hs_zone_owner SET epoch = epoch + 1, host = 's5-13b-by-hand', updated_at = NOW(3) WHERE zone_id = $zone_id AND instance_id = 0" &&
		pass "the epoch was taken by hand (now $((e + 1)))" || failed "the take by hand failed"
	if wait_for $((hang_moved + 5)) grep_out "$tag" "lost its ownership at epoch \[$e\]: its epoch moved"; then
		pass "the zone stopped itself after the tick (its epoch moved)"
		if grep_out "$tag" "its epoch moved while its lease had lapsed"; then
			info "found by the zone's own re-read of its lapsed lease (S5-13b path)"
		else
			info "found by the renewer's round after the tick, before the zone's check"
		fi
	else
		failed "no 'lost its ownership at epoch [$e]: its epoch moved' within $((hang_moved + 5)) s"
	fi
	wait_for 30 gone && pass "the process ended" || failed "the process still runs 30 s after the stop"
else
	failed "the GM's #zonestate hang $hang_moved did not reach the zone within 60 s"
fi
kill "$probe_pid" 2>/dev/null
wait "$probe_pid" 2>/dev/null
keep_out "$tag"
exit $fail
