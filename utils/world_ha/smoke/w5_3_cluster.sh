#!/usr/bin/env bash
# The HsCluster link, slice W5-3 live checks (docs/server/world-ha.md 3.5, 3.6, 4.4; step5-plan.md W5-3). Run on
# the Docker host of the test server, with world and zones built from the W5-3 branch, zones up (qeytoqrg and qeynos2
# among them, each in its own zone process, as the quest store test needs).
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#   CSQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/w5_3_cluster.sh HOST[:PORT] USER PASS CHAR [PARTS...]
#
#   SQL            runs SQL on its stdin against the player database (hs_counters). Never printed.
#   CSQL           the same for the content database (the quest store's probe scripts; part `store` only).
#   CHAR           a GM of status 255 (store_v*.quest use #zone and #rq)
#   HSC_CONTAINER  the server container (default hailstorm-server): world's logs /server/logs/world_*.log, the zones'
#                  /server/logs/zone/*.log; world is killed there with pkill -9 and Spire's launcher starts it again
#   RESTART_WAIT   the most seconds to wait for a new world (default 240); SETTLE seconds after it for the zones to
#                  reconnect and the resync wait to end (default 20)
#   PARTS          any of: restart store lowepoch (default: all three, in that order)
#
# Parts (each prints PASS/FAIL lines; the script exits 1 if any failed):
#   restart   The zone processes' pids are noted; world is killed with -9 and comes back. The new world_epoch is one
#             higher; every zone process is still the same pid; each zone with a zone loaded logged the new world's
#             "world.hello ... world_epoch [E] (new)", sent "zone.resync" and got "world.resync_done"; the new
#             world's log has "resync wait over" with no running zone missing; no zone logged a refusal.
#   store     Right after `restart`, with no zone restarted: the quest store test (utils/quests/smoke/store_v1.quest
#             with probe.py v1, then store_v2.quest with v2) passes. A local #rq names the zone server world gave
#             the zone in its hello, not the one the zone had from the old world (the wave 3 finding), so the reload
#             reaches the zone and the edit shows. The probe scripts are removed at the end.
#   lowepoch  hs_counters.world_epoch is set 2 below its value E, so the next world takes E-1; world is killed. Every
#             zone logs "refused: world_epoch [E-1] is lower than [E]" and keeps refusing on each retry; the new
#             world logs no zone.resync. Then the counter is set back to E (the next world takes E+1) and world is
#             killed again: the zones accept E+1 and resync. The counter is set back even after a failure.
set -u
[ $# -ge 4 ] && [ -n "${SQL:-}" ] || { sed -n '6,32p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
quests=$(cd "$here/../../quests/smoke" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
shift 4
parts=${*:-restart store lowepoch}
work=$(mktemp -d)
logs=${W53_LOGS:-/tmp/w5_3}
mkdir -p "$logs"
fail=0
restore_epoch=
cleanup() {
	if [ -n "$restore_epoch" ]; then
		echo "UPDATE hs_counters SET value = $restore_epoch WHERE name = 'world_epoch';" | sh -c "$SQL" &&
			echo "NOTE hs_counters.world_epoch set back to $restore_epoch (restart world once more by hand if a lower one leads)"
	fi
	if [ -n "${CSQL:-}" ] && [ -f "$work/probe_set" ]; then
		python3 "$quests/probe.py" remove | sh -c "$CSQL" && echo "NOTE probe scripts removed"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
note() { echo "NOTE $*"; }

epoch() { echo "SELECT value FROM hs_counters WHERE name = 'world_epoch'" | sh -c "$SQL -N -B" 2>/dev/null | tail -1; }
zone_pids() { docker exec "$container" pgrep -x zone | sort -n | tr '\n' ' '; }
world_pid() { docker exec "$container" pgrep -x world | head -1; }
# the zones' log lines written since unix time $1
# the HsCluster lines the zones logged from second $1 on (by each line's own time: a log file changed since then still
# holds the lines of earlier parts)
zone_logs_since() {
	docker exec "$container" sh -c 's=$(date -d @'"$(($1 - 1))"' "+%Y-%m-%d %H:%M:%S")
		find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -print0 2>/dev/null |
		xargs -0 -r grep -H "HsCluster" |
		awk -v s="$s" '"'"'match($0, /\[[0-9][0-9]-[0-9][0-9]-[0-9][0-9][0-9][0-9] [0-9][0-9]:[0-9][0-9]:[0-9][0-9]\]/) {
			t = substr($0, RSTART + 1, 19); k = substr(t, 7, 4) "-" substr(t, 1, 2) "-" substr(t, 4, 2) substr(t, 11)
			if (k >= s) print }'"'"'' 2>/dev/null
}
world_log() { docker exec "$container" sh -c "cat /server/logs/world_$1.log 2>/dev/null"; }

# kill world (-9) and wait for a new one connected to the loginserver; sets $new_pid
restart_world() {
	local old waited=0
	old=$(world_pid)
	docker exec "$container" pkill -9 -x world || { failed "pkill -9 world in $container"; return 1; }
	while :; do
		new_pid=$(world_pid)
		if [ -n "$new_pid" ] && [ "$new_pid" != "$old" ] &&
			docker exec "$container" sh -c "grep -q 'Connected to Loginserver' /server/logs/world_$new_pid.log 2>/dev/null"; then
			break
		fi
		[ "$waited" -ge "${RESTART_WAIT:-240}" ] && { failed "no new world within ${RESTART_WAIT:-240} s"; return 1; }
		sleep 2
		waited=$((waited + 2))
	done
	note "world $old -> $new_pid (about $waited s)"
	sleep "${SETTLE:-20}"
}

part_restart() {
	local e0 e1 z0 z1 since lines n_hello n_resync n_done
	e0=$(epoch)
	z0=$(zone_pids)
	[ -n "$z0" ] || { failed "restart: no zone process runs"; return; }
	since=$(date +%s)
	restart_world || return
	e1=$(epoch)
	[ "$e1" = $((e0 + 1)) ] && pass "restart: world_epoch $e0 -> $e1" || failed "restart: world_epoch $e0 -> $e1"
	z1=$(zone_pids)
	[ "$z0" = "$z1" ] && pass "restart: the zone processes kept running ($z1)" || failed "restart: zone pids $z0 -> $z1"
	lines=$(zone_logs_since "$since")
	printf '%s\n' "$lines" >"$work/restart_zones.log"
	n_hello=$(printf '%s\n' "$lines" | grep -c "world.hello from .* world_epoch \[$e1\] (new)")
	n_resync=$(printf '%s\n' "$lines" | grep -c "zone.resync sent")
	n_done=$(printf '%s\n' "$lines" | grep -c "world.resync_done")
	[ "$n_hello" -gt 0 ] && pass "restart: $n_hello zone logs took world.hello with world_epoch $e1" ||
		failed "restart: no zone logged the new world's hello (epoch $e1)"
	[ "$n_resync" -gt 0 ] && [ "$n_done" -ge "$n_resync" ] &&
		pass "restart: $n_resync zones sent zone.resync, $n_done got world.resync_done" ||
		failed "restart: $n_resync zone.resync sent, $n_done world.resync_done"
	printf '%s\n' "$lines" | grep -q "refused" && failed "restart: a zone refused the new world" || true
	world_log "$new_pid" >"$work/restart_world.log"
	grep -q "HsCluster: resync wait over" "$work/restart_world.log" &&
		pass "restart: world: $(grep -o 'resync wait over.*' "$work/restart_world.log" | head -1)" ||
		failed "restart: world logged no end of the resync wait"
	# every running zone answered (a zone that loads its zone after the hello sends its resync once it is up), so the
	# wait did not run to 10 s waiting for one that could not
	grep -q "resync wait over: \[[0-9]*\] zones resynced, \[0\] running zones did not" "$work/restart_world.log" &&
		pass "restart: no running zone was missing at the end of the wait" ||
		failed "restart: world waited for zones that did not resync: $(grep -o 'running zones did not.*' "$work/restart_world.log" | head -1)"
	grep -o 'HsCluster: world clock.*' "$work/restart_world.log" | head -1 | sed 's/^/NOTE /'
}

play() { # play QUEST -> exit code of playprobe; log in $work
	timeout 200 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 --quest "$quests/$1" \
		>"$work/${1%.quest}.log" 2>&1
}

part_store() {
	[ -n "${CSQL:-}" ] || { failed "store: CSQL is not set"; return; }
	local z0 v
	z0=$(zone_pids)
	for v in v1 v2; do
		python3 "$quests/probe.py" "$v" | sh -c "$CSQL" || { failed "store: probe.py $v"; return; }
		: >"$work/probe_set"
		if play "store_$v.quest"; then
			pass "store: store_$v.quest: $(grep -o 'QUEST SUMMARY: .*' "$work/store_$v.log" | tail -1)"
		else
			failed "store: store_$v.quest: $(grep -o 'QUEST SUMMARY: .*' "$work/store_$v.log" | tail -1)"
			grep 'QUEST FAIL' "$work/store_$v.log" | sed 's/^/  /'
		fi
	done
	[ "$z0" = "$(zone_pids)" ] && pass "store: no zone process restarted" || failed "store: zone pids changed"
}

part_lowepoch() {
	local e since lines n
	e=$(epoch)
	case $e in ''|*[!0-9]*) failed "lowepoch: no world_epoch"; return ;; esac
	[ "$e" -ge 3 ] || { failed "lowepoch: world_epoch $e is too low to lower"; return; }
	restore_epoch=$e
	echo "UPDATE hs_counters SET value = $((e - 2)) WHERE name = 'world_epoch';" | sh -c "$SQL"
	since=$(date +%s)
	restart_world || return
	[ "$(epoch)" = $((e - 1)) ] && pass "lowepoch: the new world took world_epoch $((e - 1))" ||
		failed "lowepoch: the new world took $(epoch), not $((e - 1))"
	sleep 6 # at least one retry (5 s after a refusal)
	lines=$(zone_logs_since "$since")
	printf '%s\n' "$lines" >"$work/lowepoch_zones.log"
	n=$(printf '%s\n' "$lines" | grep -c "world_epoch $((e - 1)) is lower than $e")
	[ "$n" -gt 0 ] && pass "lowepoch: $n refusals logged (world_epoch $((e - 1)) is lower than $e)" ||
		failed "lowepoch: no zone refused world_epoch $((e - 1))"
	printf '%s\n' "$lines" | grep -q "zone.resync sent" && failed "lowepoch: a zone resynced with the lower world" ||
		pass "lowepoch: no zone resynced with the lower world"

	# back: the next world takes e + 1
	echo "UPDATE hs_counters SET value = $e WHERE name = 'world_epoch';" | sh -c "$SQL"
	restore_epoch=
	since=$(date +%s)
	restart_world || return
	lines=$(zone_logs_since "$since")
	printf '%s\n' "$lines" >"$work/lowepoch_back_zones.log"
	printf '%s\n' "$lines" | grep -q "world.hello from .* world_epoch \[$((e + 1))\] (new)" &&
		printf '%s\n' "$lines" | grep -q "world.resync_done" &&
		pass "lowepoch: world_epoch $((e + 1)) accepted and the zones resynced" ||
		failed "lowepoch: the zones did not take world_epoch $((e + 1))"
}

for p in $parts; do
	case $p in
		restart) part_restart ;;
		store) part_store ;;
		lowepoch) part_lowepoch ;;
		*) failed "unknown part $p" ;;
	esac
done
echo "logs in $logs"
exit $fail
