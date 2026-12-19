#!/bin/sh
# Group ids across a world restart, live (docs/server/world-ha.md 4.4 step 2, slice W5-2): A and B group in
# Qeytoq Hills and the group's id is read from the group_id table; world is killed (the container's loop starts it
# again); A and B group again. The second id must be at or above the hs_counters group_id value read before the
# restart, so it differs from the first. Stock world started its counter at 1 again, so a zone took the same range
# twice and the second group usually got the first one's id.
#
# Usage: SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#          group_ids.sh HOST[:PORT] USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B
#   SQL        runs the SQL on its stdin against the player database (read only here). Never printed.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   HSC_CONTAINER  the server container (default hailstorm-server), where `pkill -x world` is run.
#   WORLD_WAIT seconds to wait after the new world is up before the second round logs in (default 20); RESTART_WAIT
#              the most seconds to wait for the new world (default 240; world takes about 60 s to exit).
#   A and B are GMs (status 255, so `zone` works) on different accounts, not grouped. Needs the N0 group verbs
#   (group-invite, group-wait-invite, group-answer, expect-group-member, expect-no-group-member, group-leave).
#   Takes about 4 minutes. Checks:
#     1. hs_counters exists and has a group_id row (migration 17 ran);
#     2. round 1: A and B group (both quests pass); the group's id is read while they are grouped;
#     3. the counter's value C is read; world is killed and comes back;
#     4. round 2: A and B group again; the new id is >= C, and differs from the first;
#     5. the counter rose past C (each zone that reconnected, and each new range, took 1000 ids).
set -u
[ $# -eq 7 ] && [ -n "${SQL:-}" ] || { sed -n '8,21p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
host=$1 ua=$2 pa=$3 ca=$4 ub=$5 pb=$6 cb=$7
work=$(mktemp -d)
logs=${GROUP_IDS_LOGS:-/tmp}
trap 'cp "$work"/*.log "$logs"/ 2>/dev/null; rm -rf "$work"' EXIT
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }

read_ids() { # prints "COUNTER<TAB>GROUP_ID" (GROUP_ID is NULL when A is in no group)
	sed -e "s/@CHAR@/$ca/g" "$here/group_ids.sql" | sh -c "$SQL -N -B" 2>"$work/sql.err" | tail -1
}
quest() { # quest FILE -> $work/FILE with %A% and %B% filled in
	sed -e "s/%A%/$ca/g" -e "s/%B%/$cb/g" "$here/$1" >"$work/$1"
	echo "$work/$1"
}
round() { # round N: plays both quests; sets $gid to the group id seen while grouped (empty when none)
	gid=
	qa=$(quest group_ids_a.quest) qb=$(quest group_ids_b.quest)
	timeout 200 "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds 150 --quest "$qa" >"$work/round$1_a.log" 2>&1 &
	pid_a=$!
	timeout 200 "$probe" "$host" "$ub" "$pb" --char "$cb" --seconds 150 --quest "$qb" >"$work/round$1_b.log" 2>&1 &
	pid_b=$!
	n=0
	while [ $n -lt 120 ] && kill -0 "$pid_a" 2>/dev/null; do
		g=$(read_ids | cut -f2)
		if [ -n "$g" ] && [ "$g" != NULL ]; then gid=$g; break; fi
		sleep 2; n=$((n + 2))
	done
	for x in a b; do
		rc=0
		eval "wait \$pid_$x" || rc=$?
		summary=$(grep -o 'QUEST SUMMARY: .*' "$work/round$1_$x.log" | tail -1)
		if [ "$rc" = 0 ]; then
			pass "round $1, $x: ${summary#QUEST SUMMARY: }"
		else
			failed "round $1, $x: ${summary:-no summary (exit $rc)}"
			grep 'QUEST FAIL' "$work/round$1_$x.log" | sed 's/^/  /'
		fi
	done
}

# 1. the counter
line=$(read_ids)
c0=$(printf '%s' "$line" | cut -f1)
case $c0 in
	''|NULL|*[!0-9]*) failed "no hs_counters group_id row (migration 17 not applied?): $(cat "$work/sql.err")"; exit 1 ;;
esac
pass "hs_counters group_id is $c0"

# 2. round 1
round 1
[ -n "$gid" ] && pass "round 1: group id $gid" || { failed "round 1: no group_id row for $ca while grouped"; exit 1; }
id1=$gid

# 3. restart world
c1=$(read_ids | cut -f1)
[ "$id1" -lt "$c1" ] && pass "round 1's id $id1 is below the counter $c1" || failed "round 1's id $id1 is not below the counter $c1"
old_pid=$(docker exec "$container" pgrep -x world)
docker exec "$container" pkill -x world && pass "world killed" || failed "pkill world in $container"
# World takes about 60 s to exit after SIGTERM on the test server (stock behaviour, step 4's world too), and the
# launcher starts it again after that: wait for a new world process whose log says it is connected to the
# loginserver, then WORLD_WAIT seconds more for the zones to reconnect. RESTART_WAIT caps the wait (default 240 s).
waited=0
while :; do
	new_pid=$(docker exec "$container" pgrep -x world)
	if [ -n "$new_pid" ] && [ "$new_pid" != "$old_pid" ] &&
		docker exec "$container" sh -c "grep -q 'Connected to Loginserver' /server/logs/world_$new_pid.log 2>/dev/null"; then
		break
	fi
	[ "$waited" -ge "${RESTART_WAIT:-240}" ] && { failed "no new world ready within ${RESTART_WAIT:-240} s"; exit 1; }
	sleep 5
	waited=$((waited + 5))
done
pass "world $new_pid is back (about $waited s after the kill)"
sleep "${WORLD_WAIT:-20}"

# 4. round 2
round 2
[ -n "$gid" ] && pass "round 2: group id $gid" || { failed "round 2: no group_id row for $ca while grouped"; exit 1; }
id2=$gid
[ "$id2" -ge "$c1" ] && pass "round 2's id $id2 is at or above the counter before the restart ($c1)" ||
	failed "round 2's id $id2 is below the counter before the restart ($c1): a range was handed out again"
[ "$id2" != "$id1" ] && pass "the ids differ ($id1, $id2)" || failed "the same group id $id1 after the restart"

# 5. the counter moved up
c2=$(read_ids | cut -f1)
[ "$c2" -gt "$c1" ] && pass "the counter rose: $c1 -> $c2" || failed "the counter did not rise: $c1 -> $c2"
exit $fail
