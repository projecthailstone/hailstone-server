#!/usr/bin/env bash
# World routing per zone owner and epoch, slice S5-14 live checks (docs/server/zone-state.md 13 and S5-14;
# step5-plan.md S5-14): two zone processes registered for one zone; a tell and a cross-zone signal reach the owner
# only; zone-ins land on the owner. Since S5-13 every boot takes the next epoch in hs_zone_owner, so process 2
# owns the zone at a higher epoch and process 1 is stale: when process 2 stops, the zone has no owner and process 1 is
# never promoted (before S5-13 every epoch was 0, the newest won, and process 1 was promoted back). Run on the Docker
# host of the test server with world and zones built from a branch with S5-13, Hailstorm:UnitMode below 2 (at 2 process
# 1 stops itself when process 2 takes the zone: s5_13_owner.sh).
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/s5_14_routing.sh HOST[:PORT] \
#       USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B
#
#   CHAR_A, CHAR_B  GMs of status 255 on two accounts (the quests use #zone, #reload quest, #zonestate owner)
#   CONTENT_SQL     runs SQL on its stdin against the content database (quest_scripts). Never printed
#   ZONE            the zone under test (default qeynos2): no player.lua of its own, and no second process for it
#   PORT            the UDP port of the second zone process (default 7099; free, and published by the container)
#   ZONE_BIN        the zone binary in the container (default /server/bin/zone, run from /server)
#   HSC_CONTAINER   the server container (default hailstorm-server): world's log /server/logs/world_<pid>.log
#   WINDOW          seconds A waits on process 1 while process 2 runs and B plays (default 300; steps 2-4 must
#                   end within it)
#
# Steps (about 5 minutes; PASS/FAIL per check, exit 1 if any failed; probe logs are copied to ${S514_LOGS:-/tmp}):
#   0. the quest store is on and ZONE has no player.lua; s5_14_script.sql installs s5_14_player.lua for ZONE
#   1. A plays s5_14_a.quest: enters ZONE (process 1, its owner) and waits there for WINDOW seconds
#   2. process 2 is started for ZONE (`zone ZONE:PORT`, a static zone); world logs it as the new owner
#      ("ZoneRouting: owner changed: zone [ZONE] ... owner [P1] -> [P2]") and process 1 as stale (older epoch)
#   3. B plays s5_14_b.quest: B's zone-in lands on process 2 (it says it is the owner); B's own tell and signal reach
#      B; B's tell and signal to A do not reach A (A is on process 1, which is never routed to while it is stale)
#   4. process 2 is stopped (TERM, then KILL after 30 s); world logs the owner change to none ("owner [P2] -> [0]"):
#      process 1, at the older epoch, is not promoted
#   5. A, at the end of its window: no tell or signal reached it during the window; world told process 1 it is not
#      the owner
#   6. s5_14_script_off.sql removes the test script (also on a failure)
set -u
[ $# -eq 7 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '8,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
port=${PORT:-7099}
zone_bin=${ZONE_BIN:-/server/bin/zone}
window=${WINDOW:-300}
host=$1 ua=$2 pa=$3 ca=$4 ub=$5 pb=$6 cb=$7
work=$(mktemp -d)
logs=${S514_LOGS:-/tmp}
installed=0
p2=
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }

sql() { sed -e "s/@ZONE@/$zone/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
quest() { # quest FILE -> $work/FILE with the placeholders filled in
	sed -e "s/@ZONE@/$zone/g" -e "s/@A@/$ca/g" -e "s/@B@/$cb/g" -e "s/@WINDOW@/$window/g" "$here/$1" >"$work/$1"
	echo "$work/$1"
}
summary() { # summary NAME RC
	local s
	s=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
	if [ "$2" = 0 ]; then
		pass "$1: ${s#QUEST SUMMARY: }"
	else
		failed "$1: ${s:-no summary (exit $2)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
	fi
}
p2_pid() { docker exec "$container" pgrep -f "^$zone_bin $zone:$port\$" | head -1; }
world_pid() { docker exec "$container" pgrep -x world | head -1; }
world_log() { docker exec "$container" sh -c "cat /server/logs/world_$(world_pid).log 2>/dev/null"; }
# wait_for SECONDS CMD...: true once CMD succeeds, within SECONDS
wait_for() {
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 2
		n=$((n + 2))
	done
}
stop_p2() {
	local pid
	pid=$(p2_pid)
	[ -n "$pid" ] || return 0
	docker exec "$container" kill -TERM "$pid"
	wait_for 30 sh -c "! docker exec $container kill -0 $pid 2>/dev/null" ||
		{ info "process 2 ($pid) still runs after 30 s: KILL"; docker exec "$container" kill -KILL "$pid"; }
}

cleanup() {
	[ -n "$p2" ] && stop_p2
	if [ "$installed" = 1 ]; then
		sql s5_14_script_off.sql >/dev/null ||
			echo "WARN: s5_14_script_off.sql failed; remove $zone/player.lua (updated_by s5-14-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

# 0. the test script
line=$(echo "SELECT (SELECT COUNT(*) FROM quest_scripts), (SELECT COUNT(*) FROM quest_scripts WHERE path = '$zone/player.lua')" |
	sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err" | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty)"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
[ -z "$(p2_pid)" ] || { failed "a process for $zone:$port already runs"; exit 1; }
p="FROM_BASE64('$(base64 -w0 "$here/s5_14_player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/s5_14_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1. A enters the zone on process 1 and stays
qa=$(quest s5_14_a.quest) qb=$(quest s5_14_b.quest)
timeout $((window + 200)) "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds $((window + 150)) --quest "$qa" \
	>"$work/a.log" 2>&1 &
pid_a=$!
if ! wait_for 120 grep -q 'zonestate owner: zone server' "$work/a.log"; then
	failed "A did not get into $zone within 120 s"
	kill "$pid_a" 2>/dev/null
	exit 1
fi
p1=$(sed -n 's/.*zonestate owner: zone server \([0-9]*\).*/\1/p' "$work/a.log" | head -1)
info "A is in $zone on zone server $p1 (process 1)"

# 2. process 2 for the same zone
since=$(world_log | wc -l)
docker exec -d "$container" sh -c "cd /server && exec $zone_bin $zone:$port >/dev/null 2>&1"
p2=yes
owner_line() { world_log | tail -n +"$((since + 1))" | grep "ZoneRouting: owner changed: zone \[$zone\]" | grep "owner \[$p1\] -> \[" ; }
if wait_for 120 owner_line; then
	l=$(owner_line | tail -1)
	p2id=$(printf '%s' "$l" | sed -n 's/.*owner \[[0-9]*\] -> \[\([0-9]*\)\].*/\1/p')
	pass "world: process 2 (zone server $p2id) owns $zone, process 1 ($p1) does not: ${l#*ZoneRouting: }"
	world_log | tail -n +"$((since + 1))" | grep -q "ZoneRouting: zone server \[$p2id\] owns zone \[$zone\]" &&
		pass "world: zone server $p2id registered as the owner" ||
		failed "world logged no 'zone server [$p2id] owns zone [$zone]'"
else
	failed "world logged no owner change for $zone within 120 s (process 2 did not start or register?)"
	kill "$pid_a" 2>/dev/null
	exit 1
fi

# 3. B on the owner
timeout 200 "$probe" "$host" "$ub" "$pb" --char "$cb" --seconds 150 --quest "$qb" >"$work/b.log" 2>&1
summary b $?
grep -q "zonestate owner: zone server $p2id: .*is the owner" "$work/b.log" &&
	pass "B's zone-in landed on the owner (zone server $p2id)" ||
	failed "B is not on zone server $p2id: $(grep -o 'zonestate owner: .*' "$work/b.log" | tail -1)"

# 4. process 2 stops: the zone has no owner (process 1 is stale since S5-13)
since=$(world_log | wc -l)
stop_p2
p2=
none_line() { world_log | tail -n +"$((since + 1))" | grep "ZoneRouting: owner changed: zone \[$zone\]" | grep -- "owner \[$p2id\] -> \[0\]"; }
wait_for 30 none_line && pass "world: $zone has no owner; process 1 ($p1, older epoch) is not promoted" ||
	failed "world logged no 'owner [$p2id] -> [0]' for $zone within 30 s (was process 1 promoted?)"

# 5. A's window ends
wait "$pid_a"
summary a $?
exit "$fail"
