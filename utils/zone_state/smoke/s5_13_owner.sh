#!/usr/bin/env bash
# Zone ownership, slice S5-13 live checks (docs/server/zone-state.md 9.2, 16.15; step5-plan.md S5-13): the epoch
# and the lease in hs_zone_owner on real zone processes. With Hailstorm:UnitMode 2 a zone whose epoch moves, or whose
# lease cannot be renewed for ZoneState:OwnerLeaseMS (3 s), stops itself; with UnitMode 1 the same only logs "would
# stop" and the zone runs on. Also S5-14's older-epoch case with real epochs: a second process for the zone takes the
# next epoch and world routes to it; the first is stale and never becomes the owner again. Run on the Docker host of
# the test server with world and zones built from the S5-13 branch (migration 33 applied: world applies it at boot).
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' utils/zone_state/smoke/s5_13_owner.sh
#
#   SQL             runs SQL on its stdin against the player DB (hs_zone_owner, rule_values). Never printed
#   ZONE            the zone under test (default qeynos2): nobody in it, and no process for it while the test runs
#   PORT, PORT2     UDP ports of the two zone processes started by hand (default 7099, 7098; free and published)
#   ZONE_BIN        the zone binary in the container (default /server/bin/zone, run from /server)
#   HSC_CONTAINER   the server container (default hailstorm-server): world's log /server/logs/world_<pid>.log
#   MODES           the unit modes to run (default "2 1")
#   LOCK_S          how long the lease row is held locked in the expiry phase (default 8)
#   FINAL_UNIT_MODE Hailstorm:UnitMode at the end, also after a failure or Ctrl-C (default 0)
#   S513_LOGS       where the zone processes' output is copied (default /tmp/s5_13_owner)
#
# Hailstorm:UnitMode is set in rule_values (every rule set) for the processes this script starts, which read it at
# boot; a zone world boots meanwhile reads it too, and nothing else is reloaded. It goes back to FINAL_UNIT_MODE at
# the end.
#
# Per mode M in MODES (PASS/FAIL per check; exit 1 if any failed):
#   M.moved   process 1 boots ZONE and takes it (log "ZoneOwner: took zone", epoch E >= 1); world registers it at its
#             real epoch ("zone server [..] owns zone [ZONE] ... at epoch [E]"); the epoch is taken by hand (UPDATE
#             hs_zone_owner SET epoch = epoch + 1); M 2: within 5 s "lost its ownership at epoch [E]: its epoch moved"
#             and the process exits within 20 s; M 1: "would stop ... its epoch moved", no stop, still running 10 s on
#   M.expiry  process 1 again (epoch E+2); the row is held locked for LOCK_S s by another session, so no renewal
#             goes through; M 2: "lost its ownership ...: its lease expired" within LOCK_S s and the process exits;
#             M 1: "would stop ... its lease expired", then (after the lock) "holds its lease ... again", still running
#   M.routing process 1 (epoch F), then process 2 for the same zone (epoch F+1): world logs the owner change from
#             process 1 to process 2 at epoch F+1; M 2: process 1 stops itself (its epoch moved); M 1: process 1 logs
#             "would stop" and runs on, stale; process 2 is stopped and world's zone has no owner left (process 1,
#             at the older epoch, is never promoted: an older epoch's registration is ignored)
# Finally Hailstorm:UnitMode goes back to FINAL_UNIT_MODE.
set -u
[ -n "${SQL:-}" ] || { sed -n '9,23p' "$0"; exit 2; }
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
port=${PORT:-7099}
port2=${PORT2:-7098}
zone_bin=${ZONE_BIN:-/server/bin/zone}
modes=${MODES:-2 1}
lock_s=${LOCK_S:-8}
final_mode=${FINAL_UNIT_MODE:-0}
logs=${S513_LOGS:-/tmp/s5_13_owner}
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }
mkdir -p "$logs"

[[ $zone =~ ^[a-z0-9_]+$ ]] || { echo "ZONE must be a short name"; exit 2; }
[ -n "$(sql "SHOW TABLES LIKE 'hs_zone_owner'")" ] ||
	{ echo "no hs_zone_owner in the player DB: start world from the S5-13 build first (migration 33)"; exit 2; }

pid_of() { docker exec "$container" pgrep -f "^$zone_bin $zone:$1\$" | head -1; }
out_of() { docker exec "$container" sh -c "cat /tmp/s5_13_$1.out 2>/dev/null"; }
world_pid() { docker exec "$container" pgrep -x world | head -1; }
world_log() { docker exec "$container" sh -c "cat /server/logs/world_$(world_pid).log 2>/dev/null"; }
wait_for() { # wait_for SECONDS CMD...: true once CMD succeeds within SECONDS
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
start_zone() { # start_zone TAG PORT
	docker exec "$container" rm -f "/tmp/s5_13_$1.out"
	docker exec -d "$container" sh -c "cd /server && exec $zone_bin $zone:$2 >/tmp/s5_13_$1.out 2>&1"
}
stop_zone() { # stop_zone PORT: TERM, then KILL after 30 s
	local pid
	pid=$(pid_of "$1")
	[ -n "$pid" ] || return 0
	docker exec "$container" kill -TERM "$pid"
	wait_for 30 sh -c "! docker exec $container kill -0 $pid 2>/dev/null" ||
		{ info "zone process $pid still runs after 30 s: KILL"; docker exec "$container" kill -KILL "$pid"; }
}
keep_out() { out_of "$1" >"$logs/$1.out"; }
set_mode() { # set_mode M: every rule set; a row is made where none is
	sql "UPDATE rule_values SET rule_value = '$1' WHERE rule_name = 'Hailstorm:UnitMode'" || return 1
	sql "INSERT INTO rule_values (ruleset_id, rule_name, rule_value, notes) SELECT rs.ruleset_id, 'Hailstorm:UnitMode',
		'$1', 's5-13 smoke' FROM rule_sets rs WHERE NOT EXISTS (SELECT 1 FROM rule_values v WHERE v.ruleset_id =
		rs.ruleset_id AND v.rule_name = 'Hailstorm:UnitMode')" || return 1
	[ "$(sql "SELECT COUNT(*) FROM rule_values WHERE rule_name = 'Hailstorm:UnitMode' AND rule_value <> '$1'")" = 0 ]
}
cleanup() {
	stop_zone "$port2"
	stop_zone "$port"
	if set_mode "$final_mode"; then
		echo "Hailstorm:UnitMode is back to $final_mode"
	else
		echo "!! set Hailstorm:UnitMode back to $final_mode by hand (rule_values)"
	fi
}
trap cleanup EXIT

[ -z "$(pid_of "$port")" ] && [ -z "$(pid_of "$port2")" ] || { failed "a process for $zone:$port or :$port2 already runs"; exit 1; }

# grep_out TAG PATTERN: the process's console output, brackets dropped from both. The console colorizer (stock
# EQEmuLogSys) rewrites each word holding brackets, so "epoch [3]: its" prints as "epoch [3:] its"; the zone has no
# file log of its own here
grep_out() { out_of "$1" | tr -d '[]' | grep -q -- "$(printf '%s' "$2" | sed 's/\\\[//g; s/\\\]//g')"; }
gone() { [ -z "$(pid_of "$1")" ]; }
reg_line() { # reg_line SINCE EPOCH: world registered ZONE at EPOCH after line SINCE of its log
	world_log | tail -n +"$(($1 + 1))" |
		grep -q "ZoneRouting: zone server \[[0-9]*\] owns zone \[$zone\] ($zone_id) instance \[0\] at epoch \[$2\]"
}
took() { out_of "$1" | grep -o "ZoneOwner: took zone \[$zone\] ([0-9]*) instance \[0\] at epoch \[[0-9]*\]" | tail -1; }
# boot TAG PORT: starts a process for ZONE and waits for its take; sets zone_id and epoch
boot() {
	start_zone "$1" "$2"
	if ! wait_for 90 grep_out "$1" "ZoneOwner: took zone \[$zone\]"; then
		failed "$1: no 'ZoneOwner: took zone [$zone]' within 90 s"
		out_of "$1" | grep -E "ZoneOwner|Error|error" | tail -5 | sed 's/^/  /'
		return 1
	fi
	local l
	l=$(took "$1")
	zone_id=$(printf '%s' "$l" | sed -n 's/.*(\([0-9]*\)) instance.*/\1/p')
	epoch=$(printf '%s' "$l" | sed -n 's/.*at epoch \[\([0-9]*\)\].*/\1/p')
	[ -n "$zone_id" ] && [ "${epoch:-0}" -ge 1 ] && pass "$1: took $zone ($zone_id) at epoch $epoch" ||
		{ failed "$1: no epoch in '$l'"; return 1; }
	# the boot is done once the zone listens; renewals are then tick-bound
	wait_for 60 grep_out "$1" "Zone thread started" ||
		info "$1: no 'Zone thread started' line within 60 s"
	sleep 3
}
for mode in $modes; do
	echo "== Hailstorm:UnitMode $mode"
	set_mode "$mode" && pass "Hailstorm:UnitMode $mode set" || { failed "could not set Hailstorm:UnitMode $mode"; exit 1; }

	# --- moved: the epoch is taken by hand
	tag="m${mode}_moved"
	since=$(world_log | wc -l)
	if boot "$tag" "$port"; then
		e=$epoch
		if wait_for 30 reg_line "$since" "$e"; then
			pass "$tag: world registered the zone at its real epoch $e"
		else
			failed "$tag: world logged no 'owns zone [$zone] ($zone_id) instance [0] at epoch [$e]'"
		fi
		sql "UPDATE hs_zone_owner SET epoch = epoch + 1, host = 's5-13-by-hand', updated_at = NOW(3) WHERE zone_id = $zone_id AND instance_id = 0" ||
			failed "$tag: the take by hand failed"
		if [ "$mode" -ge 2 ]; then
			wait_for 5 grep_out "$tag" "lost its ownership at epoch \[$e\]: its epoch moved" &&
				pass "$tag: the zone stopped itself within 5 s (its epoch moved)" ||
				failed "$tag: no 'lost its ownership at epoch [$e]: its epoch moved' within 5 s"
			wait_for 20 gone "$port" &&
				pass "$tag: the process ended" || failed "$tag: the process still runs 20 s after the stop"
		else
			wait_for 5 grep_out "$tag" "would stop zone \[$zone\] ($zone_id) instance \[0\] (epoch \[$e\]): its epoch moved" &&
				pass "$tag: 'would stop' logged (its epoch moved)" || failed "$tag: no 'would stop ... its epoch moved' within 5 s"
			sleep 10
			if [ -n "$(pid_of "$port")" ] && ! grep_out "$tag" "lost its ownership"; then
				pass "$tag: the zone runs on (UnitMode $mode)"
			else
				failed "$tag: the zone stopped at UnitMode $mode"
			fi
		fi
		stop_zone "$port"
	fi
	keep_out "$tag"

	# --- expiry: the row is held locked, so no renewal goes through
	tag="m${mode}_expiry"
	if boot "$tag" "$port"; then
		e=$epoch
		info "$tag: the row is held locked for $lock_s s"
		sql "START TRANSACTION; SELECT epoch FROM hs_zone_owner WHERE zone_id = $zone_id AND instance_id = 0 FOR UPDATE; DO SLEEP($lock_s); ROLLBACK;" >/dev/null &
		locker=$!
		if [ "$mode" -ge 2 ]; then
			wait_for $((lock_s + 2)) grep_out "$tag" "lost its ownership at epoch \[$e\]: its lease expired" &&
				pass "$tag: the zone stopped itself (its lease expired)" ||
				failed "$tag: no 'lost its ownership at epoch [$e]: its lease expired' within $((lock_s + 2)) s"
			wait_for 30 gone "$port" &&
				pass "$tag: the process ended" || failed "$tag: the process still runs 30 s after the stop"
		else
			wait_for $((lock_s + 2)) grep_out "$tag" "would stop zone \[$zone\] ($zone_id) instance \[0\] (epoch \[$e\]): its lease expired" &&
				pass "$tag: 'would stop' logged (its lease expired)" || failed "$tag: no 'would stop ... its lease expired'"
			wait "$locker"
			wait_for 10 grep_out "$tag" "holds its lease at epoch \[$e\] again" &&
				pass "$tag: the lease is held again after the lock" || failed "$tag: no 'holds its lease at epoch [$e] again'"
			[ -n "$(pid_of "$port")" ] && ! grep_out "$tag" "lost its ownership" &&
				pass "$tag: the zone runs on (UnitMode $mode)" || failed "$tag: the zone stopped at UnitMode $mode"
		fi
		wait "$locker" 2>/dev/null
		stop_zone "$port"
	fi
	keep_out "$tag"

	# --- routing: a second process takes the next epoch (S5-14's older-epoch case with real epochs)
	tag="m${mode}_p1" tag2="m${mode}_p2"
	since=$(world_log | wc -l)
	if boot "$tag" "$port"; then
		f=$epoch
		p1=$(world_log | tail -n +"$((since + 1))" | grep "owns zone \[$zone\] ($zone_id) instance \[0\] at epoch \[$f\]" |
			sed -n 's/.*zone server \[\([0-9]*\)\].*/\1/p' | tail -1)
		since=$(world_log | wc -l)
		if boot "$tag2" "$port2"; then
			f2=$epoch
			[ "$f2" = $((f + 1)) ] && pass "routing: process 2 took epoch $f2" || failed "routing: process 2 took epoch $f2, not $((f + 1))"
			owner_line() { world_log | tail -n +"$((since + 1))" | grep "ZoneRouting: owner changed: zone \[$zone\] ($zone_id) instance \[0\] owner \[${p1:-x}\] -> \[[0-9]*\] epoch \[$f2\]"; }
			if [ -n "$p1" ] && wait_for 30 owner_line; then
				p2=$(owner_line | tail -1 | sed -n 's/.*owner \[[0-9]*\] -> \[\([0-9]*\)\].*/\1/p')
				pass "routing: world moved the owner from process 1 ($p1) to process 2 ($p2) at epoch $f2"
			else
				failed "routing: world logged no owner change from process 1 (${p1:-not found}) at epoch $f2"
				p2=
			fi
			if [ "$mode" -ge 2 ]; then
				wait_for 5 grep_out "$tag" "lost its ownership at epoch \[$f\]: its epoch moved" &&
					pass "routing: process 1 stopped itself (its epoch moved)" || failed "routing: process 1 did not stop itself"
			else
				wait_for 5 grep_out "$tag" "would stop zone \[$zone\] ($zone_id) instance \[0\] (epoch \[$f\]): its epoch moved" &&
					pass "routing: process 1 logged 'would stop' and runs on" || failed "routing: no 'would stop' from process 1"
				since=$(world_log | wc -l)
				stop_zone "$port2"
				none_line() { world_log | tail -n +"$((since + 1))" | grep "ZoneRouting: owner changed: zone \[$zone\] ($zone_id) instance \[0\] owner \[${p2:-x}\] -> \[0\]"; }
				if [ -n "$p2" ] && wait_for 30 none_line; then
					pass "routing: process 2 stopped and the zone has no owner: process 1 (epoch $f, stale) is not promoted"
				else
					failed "routing: no 'owner [${p2:-?}] -> [0]' after process 2 stopped (was the older process 1 promoted?)"
					world_log | tail -n +"$((since + 1))" | grep "ZoneRouting" | tail -5 | sed 's/^/  /'
				fi
			fi
			stop_zone "$port2"
		fi
		stop_zone "$port"
	fi
	keep_out "$tag"
	keep_out "$tag2"
done

echo "== zone output copied to $logs"
exit $fail
