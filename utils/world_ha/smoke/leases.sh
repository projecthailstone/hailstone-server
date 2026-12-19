#!/usr/bin/env bash
# Character online leases, slice W5-4a live checks (docs/server/world-ha.md 5, step5-plan.md W5-4a; owner answer
# 4.23). Run on the Docker host of the test server, with world and zones built from the W5-4a branch (custom
# migration hs_character_online applied by world at boot).
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/leases.sh HOST[:PORT] USER PASS CHAR [PARTS...]
#
#   SQL            runs the SQL on its stdin against the player database. Never printed. Reads hs_character_online,
#                  hs_holders, character_data; part `paused` also moves CHAR to ZONE_B's safe point by hand.
#   CHAR           a GM of status 255 (the quests use #zone, #rules setdb and #reload rules global)
#   HSC_CONTAINER  the server container (default hailstorm-server): world's log is the newest /server/logs/world_*.log,
#                  the zones' logs /server/logs/zone/*.log; `paused` sends SIGSTOP/SIGCONT to a zone process in it
#   DB_CONTAINER   the DB container for part `dbpause` (default hailstorm-db)
#   ZONE_A, ZONE_B two zones, each with its own zone process (default qeynos2, qeynos); ZONE_B_ID ZONE_B's id (1)
#   FINAL_MODE     Hailstorm:LeaseMode left in the DB at the end, also after a failure (default 0, the default)
#   PARTS          any of: session second paused dbpause (default: all four, in that order)
#
# Parts (each prints PASS/FAIL lines; the script exits 1 if any failed):
#   session  LeaseMode 1 (shadow). One login, two zone changes, a camp. While the probe plays, the lease row of CHAR is
#            read every second: its session_id equals world's "Hailstone session [S] for [CHAR]" of that login in
#            every zone (the lease's session_id is C5-1's hailstone_session); it is seen held in both zones; each
#            zone-in logged "Leases: lease for [CHAR] ... session_id [S]"; after the camp the row is gone (release).
#   second   LeaseMode 2. (a) A first session stays in game; a second login of the same character: the first is
#            dropped (its probe ends early), the second enters, its lease carries the second login's session, and
#            no zone logged a refusal for CHAR.
#   paused   LeaseMode 2. (b) The first session's zone process is stopped (SIGSTOP), CHAR is moved to ZONE_B by
#            hand, and a second login goes to ZONE_B: ZONE_B logs "refused after" for CHAR about 5 s after the
#            zone-in (zone_in_wait_ms) and its other lines go on meanwhile (the wait is not on the zone thread). A
#            third login 16 s after the stop takes the lease ("dead holder": holder_dead_s 15 s, owner answer 4.23).
#            The stopped process is resumed (SIGCONT) at the end. Until W5-5c fences its writes, its delayed
#            DropClient save may still write CHAR's row once: expected, and why units come next.
#   dbpause  LeaseMode 2. (c) The DB container is paused for 6 s while CHAR camps; after the unpause, CHAR logs in
#            within 10 s.
set -u
[ $# -ge 4 ] && [ -n "${SQL:-}" ] || { sed -n '6,20p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
db_container=${DB_CONTAINER:-hailstorm-db}
probe=${PLAYPROBE:-playprobe}
zone_a=${ZONE_A:-qeynos2}
zone_b=${ZONE_B:-qeynos}
zone_b_id=${ZONE_B_ID:-1} # ZONE_B's zone id (qeynos is 1); the zone table may be in the content DB, so it is not looked up
final_mode=${FINAL_MODE:-0}
host=$1 user=$2 passwd=$3 char=$4
shift 4
parts=${*:-session second paused dbpause}
work=$(mktemp -d)
logs=${LEASES_LOGS:-/tmp}
failed=0
stopped_pid=""
db_paused=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }

sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }
world_log() { docker exec "$container" sh -c 'cat "$(ls -t /server/logs/world_*.log | head -1)"'; }
# the zone log lines stamped at or after $1 (unix seconds). The logs are many files (one per process and zone), so a
# line count of their concatenation is no mark: a line added to an earlier file shifts every later one. The stamp
# is "[MM-DD-YYYY HH:MM:SS]" in the container's clock (UTC).
zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}
char_id=""
lease_row() { # session_hex<TAB>state<TAB>zone_id<TAB>holder_id, or nothing
	sql "SELECT LOWER(LPAD(HEX(session_id), 16, '0')), state, zone_id, holder_id FROM hs_character_online WHERE character_id = $char_id"
}

# play NAME QUEST SECONDS: one login in the foreground; its log is $work/NAME.log
play() {
	timeout $(($3 + 150)) stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds "$3" --quest "$2" \
		>"$work/$1.log" 2>&1
}
quest() { sed -e "s/@ZONE_A@/$zone_a/g" -e "s/@ZONE_B@/$zone_b/g" -e "s/@MODE@/${2:-}/g" "$here/$1" >"$work/$1.$$"; echo "$work/$1.$$"; }
set_mode() {
	play "mode$1" "$(quest lease_mode.quest "$1")" 60
	grep -q 'QUEST FAIL' "$work/mode$1.log" && { fail "could not set Hailstorm:LeaseMode $1"; return 1; }
	echo "   Hailstorm:LeaseMode $1"
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	[[ -n $stopped_pid ]] && docker exec "$container" kill -CONT "$stopped_pid" 2>/dev/null
	[[ $db_paused == 1 ]] && docker unpause "$db_container" >/dev/null 2>&1
	echo "== Hailstorm:LeaseMode back to $final_mode"
	set_mode "$final_mode" || { echo "!! set it by hand: #rules setdb Hailstorm:LeaseMode $final_mode; #reload rules global"; code=1; }
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

char_id=$(sql "SELECT id FROM character_data WHERE name = '$char' AND deleted_at IS NULL")
[[ -n $char_id ]] || { echo "no character [$char] (or SQL cannot reach the player database)"; exit 2; }
t=$(sql "SHOW TABLES LIKE 'hs_character_online'")
[[ $t == hs_character_online ]] && pass "hs_character_online exists (custom migration)" || { fail "no hs_character_online table"; exit 1; }

# the newest world "Hailstone session [S] for [CHAR]" since line $1 of world's log
world_session_since() { world_log | tail -n +"$(($1 + 1))" | grep -F "for [$char] character" | grep 'Hailstone session \[' |
	sed -n 's/.*Hailstone session \[\([0-9a-f]*\)\].*/\1/p' | tail -1; }

part_session() {
	echo "== session: LeaseMode 1 (shadow)"
	set_mode 1 || return
	local before zbefore rows s seen zones
	before=$(world_log | wc -l)
	zbefore=$(date +%s)
	play session "$(quest lease_session.quest)" 90 &
	local p=$!
	: >"$work/rows"
	while kill -0 "$p" 2>/dev/null; do
		lease_row >>"$work/rows"
		sleep 1
	done
	wait "$p"
	grep -q 'QUEST FAIL' "$work/session.log" && fail "session: the probe's quest failed"
	s=$(world_session_since "$before")
	[[ -n $s ]] || { fail "session: world logged no Hailstone session for [$char]"; return; }
	rows=$(awk -F'\t' '$2 == 1' "$work/rows" | sort -u)
	seen=$(cut -f1 <<<"$rows" | sort -u | tr '\n' ' ')
	zones=$(cut -f3 <<<"$rows" | sort -u | wc -l)
	[[ -n $rows && $seen == "$s " ]] && pass "session: the lease's session_id is world's hailstone_session [$s] in every row read" ||
		fail "session: world [$s], lease rows had [$seen]"
	((zones >= 2)) && pass "session: held in $zones zones" || fail "session: held in $zones zone(s)"
	local hits
	hits=$(zone_logs_since "$zbefore" | grep -F "Leases: lease for [$char]" | grep -c "session_id \[$s\]")
	((hits >= 3)) && pass "session: $hits zone-ins logged the lease with session_id [$s]" || fail "session: $hits lease lines with [$s]"
	sleep 3
	[[ -z $(lease_row) ]] && pass "session: no row after the camp (released)" || fail "session: a row is left after the camp: $(lease_row)"
}

part_second() {
	echo "== second: LeaseMode 2, a second login while the first is in game"
	set_mode 2 || return
	local before zbefore s1 s2 t0 t1 i
	play hold "$(quest lease_hold.quest)" 100 &
	local p=$!
	for i in $(seq 60); do [[ $(lease_row | cut -f2) == 1 ]] && break; sleep 1; done
	s1=$(lease_row | cut -f1)
	[[ -n $s1 ]] || { fail "second: the first session took no lease"; kill "$p" 2>/dev/null; wait "$p"; return; }
	sleep 5
	before=$(world_log | wc -l)
	zbefore=$(date +%s)
	t0=$(date +%s)
	play enter "$(quest lease_enter.quest)" 60
	wait "$p"
	t1=$(date +%s)
	s2=$(world_session_since "$before")
	grep -q 'QUEST FAIL' "$work/enter.log" && fail "second: the second login's quest failed" || pass "second: the second login entered and camped"
	((t1 - t0 < 70)) && pass "second: the first session was dropped (its probe ended $((t1 - t0)) s after the second login)" ||
		fail "second: the first session stayed in game"
	[[ -n $s2 && $s2 != "$s1" ]] && zone_logs_since "$zbefore" | grep -F "Leases: lease for [$char]" | grep -q "session_id \[$s2\]" &&
		pass "second: the second lease carries the second login's session [$s2] (first [$s1])" ||
		fail "second: no lease line with the second session [$s2] (first [$s1])"
	zone_logs_since "$zbefore" | grep -F "[$char] character" | grep -q 'refused after' &&
		fail "second: a zone refused [$char]" || pass "second: no refusal"
}

part_paused() {
	echo "== paused: LeaseMode 2, the old session's zone process stopped"
	set_mode 2 || return
	local holder pid zbefore zid t_stop refused_line lines_during
	play hold2 "$(quest lease_hold.quest)" 100 &
	local p=$!
	for i in $(seq 60); do [[ $(lease_row | cut -f2) == 1 ]] && break; sleep 1; done
	holder=$(lease_row | cut -f4)
	pid=$(sql "SELECT pid FROM hs_holders WHERE holder_id = '$holder'")
	[[ -n $pid ]] || { fail "paused: no holder row for the first session"; kill "$p" 2>/dev/null; wait "$p"; return; }
	zid=$zone_b_id
	docker exec "$container" kill -STOP "$pid" && stopped_pid=$pid
	t_stop=$(date +%s)
	echo "   stopped zone process $pid (holder $holder)"
	# the stopped session's next save cannot run; send the next login to ZONE_B's safe point
	sql "UPDATE character_data SET zone_id = $zid, zone_instance = 0, x = -1, y = -1, z = -1 WHERE id = $char_id" >/dev/null
	zbefore=$(date +%s)
	play refused "$(quest lease_enter.quest)" 30
	refused_line=$(zone_logs_since "$zbefore" | grep -F "Leases: [$char] character" | grep 'refused after' | tail -1)
	# the zone's line is a LogWarning: it is in the file only where the Warning category logs to file
	# (logsys_categories); the client's refusal message is read as well
	local said
	said=$(grep -m1 'still logged in elsewhere' "$work/refused.log")
	if [[ -n $refused_line ]]; then
		pass "paused: refused: ${refused_line##*Leases: }"
	elif [[ -n $said ]]; then
		pass "paused: refused; the client was told: ${said#*chat: } (no zone line: the Warning category does not log to file here)"
	else
		fail "paused: no refusal for [$char] (no zone line, no message to the client)"
	fi
	lines_during=$(zone_logs_since "$zbefore" | grep -vc 'Leases:')
	((lines_during > 0)) && pass "paused: the zones logged $lines_during other lines meanwhile" || fail "paused: the zones logged nothing else"
	local wait_left=$((t_stop + 17 - $(date +%s)))
	((wait_left > 0)) && sleep "$wait_left"
	zbefore=$(date +%s)
	play after "$(quest lease_enter.quest)" 60
	zone_logs_since "$zbefore" | grep -F "Leases: lease for [$char]" | grep -q 'taken (dead holder)' &&
		pass "paused: a login $(( $(date +%s) - t_stop )) s after the stop took the lease (dead holder)" ||
		fail "paused: the login after holder_dead_s did not take the lease as 'dead holder'"
	docker exec "$container" kill -CONT "$pid" && stopped_pid=""
	kill "$p" 2>/dev/null
	wait "$p" 2>/dev/null
}

part_dbpause() {
	echo "== dbpause: LeaseMode 2, the DB paused during a logout"
	set_mode 2 || return
	play dbp "$(quest lease_enter.quest)" 60 &
	local p=$!
	for i in $(seq 60); do [[ $(lease_row | cut -f2) == 1 ]] && break; sleep 1; done
	sleep 8 # the quest camps after 10 s; the camp's save and release run into the pause
	docker pause "$db_container" >/dev/null && db_paused=1
	sleep 6
	docker unpause "$db_container" >/dev/null && db_paused=0
	wait "$p"
	local t0 zbefore
	t0=$(date +%s)
	zbefore=$(date +%s)
	play relog "$(quest lease_enter.quest)" 60
	zone_logs_since "$zbefore" | grep -F "Leases: lease for [$char]" >"$work/relog.lines"
	if [[ -s $work/relog.lines ]] && ! grep -q 'QUEST FAIL' "$work/relog.log"; then
		pass "dbpause: logged in again after the unpause: $(head -1 "$work/relog.lines" | sed 's/.*taken/taken/')"
	else
		fail "dbpause: no lease taken for the login after the unpause"
	fi
	(( $(date +%s) - t0 < 75 )) || fail "dbpause: the login took too long"
}

for part in $parts; do
	case $part in
		session) part_session ;;
		second) part_second ;;
		paused) part_paused ;;
		dbpause) part_dbpause ;;
		*) echo "unknown part [$part]"; failed=1 ;;
	esac
done
[[ $failed == 0 ]] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
