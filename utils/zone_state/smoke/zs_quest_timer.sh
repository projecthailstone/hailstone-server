#!/usr/bin/env bash
# Zone state, slice S5-7 live checks (docs/server/zone-state.md 16.5, step5-plan.md S5-7): quest timers per zone,
# keyed by entity uid. A quest NPC gets a running quest timer (60 s), a paused one (30 s) and a queued signal; the state
# is saved, the zone booted fresh, the state loaded back in place: the running timer fires once at about the saved time
# left, the paused one still has its 30 s, the signal is still queued, and the quest section equals the file's. Run on
# the Docker host of the test server with world and zones built from the S5-7 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_quest_timer.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, items). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE     the quest NPC's type (default: the lowest NPC type spawned in ZONE); it must have no script in ZONE
#                and nothing in ZONE may kill it (a guard kills a wolf in qeytoqrg: there NPC_TYPE=4155, Scruffy, faction 0)
#   FIRE_MS      the running quest timer (default 60000; the save run takes about 20 s of it)
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 3 minutes):
#   0. zs_npc_check.sql: the quest store is on, ZONE has no player.lua, the NPC type has no script; zs_qt_script.sql
#      installs the two test scripts
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_qt.quest: setup (the quest NPC and a plain NPC of the same type); #zonestate timers lists the running
#      timer, the paused one (paused from player.lua on the quest NPC: filed under that NPC) and the signal; verify;
#      save zone_state/zs_qt_a; resumetimer while the timer runs restarts it with the paused time; timers the file has
#      not are set on both NPCs, the file loaded in place: the quest NPC holds the file's timers only, the plain NPC
#      (in the file, with no timers there) loses its running and paused ones; the zone is shut down before the timer
#      is due
#   3. zs_qt_load.quest: no quest NPC in the fresh zone; load; the quest NPC has zs_qt_fire with the saved time left
#      and zs_qt_paused paused; the signal is queued; the quest section equals the file's; verify passes; zs_qt_fire
#      fires once, at about the time left it had after the load; resumed, zs_qt_paused has its 30 s
#   4. zs_qt_script_off.sql removes the test scripts; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '8,19p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
final=${FINAL_RULES:-on}
fire_ms=${FIRE_MS:-60000}
host=$1 user=$2 passwd=$3 char=$4
work=$(mktemp -d)
logs=${ZS_LOGS:-/tmp}
installed=0
fail=0
type=
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }

sql() { sed -e "s/@ZONE@/$zone/g" -e "s/@TYPE@/$type/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }

play() { # play NAME QUEST-FILE: runs the quest, PASS/FAIL on its summary; the log is $work/NAME.log
	timeout 300 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 240 --quest "$2" >"$work/$1.log" 2>&1
	local rc=$? summary
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		failed "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
	fi
	return $rc
}

rules() { # rules LOAD FAULT
	sed -e "s/@LOAD@/$1/g" -e "s/@FAULT@/$2/g" "$here/zs_zone_rules.quest" >"$work/rules.quest"
	play "rules_$1_$2" "$work/rules.quest" >/dev/null || failed "setting the rules to load=$1 fault=$2"
}

cleanup() {
	if [ "$installed" = 1 ]; then
		sql zs_qt_script_off.sql >/dev/null ||
			echo "WARN: zs_qt_script_off.sql failed; remove $zone/player.lua and $zone/$type.lua (updated_by s5-7-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_qt lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_qt'
}
# The Nth "#zonestate timers" listing's line for timer NAME: its time left (ms).
timer_left() { # timer_left LOG N NAME
	chat "$1" | awk -v n="$2" -v name="$3" '
		/^zonestate timers owners/ { run++; next }
		run == n && $0 ~ ("^zonestate timer owner .* name " name " ") { for (i = 1; i < NF; i++) if ($i == "remaining") print $(i + 1); exit }'
}
num() { case $1 in ''|*[!0-9-]*) return 1 ;; esac; }

# 0. the test scripts
line=$(sql zs_npc_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
n=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE path = '$zone/$type.lua'" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err")
[ "$n" = 0 ] || { failed "$zone/$type.lua already has a script: set NPC_TYPE to another type"; exit 1; }
info "quest NPC type $type, timer $fire_ms ms"
sed -e "s/@TYPE@/$type/g" -e "s/@FIRE_MS@/$fire_ms/g" "$here/zs_qt_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
q="FROM_BASE64('$(base64 -w0 "$here/zs_qt_type.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s/@TYPE@/$type/g" -e "s|@PLAYER@|$p|g" -e "s|@NPC@|$q|g" "$here/zs_qt_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test scripts: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test scripts installed as $zone/player.lua and $zone/$type.lua"

# 1-2. rules on; the timers set, the state saved
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_qt.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
before=$(timer_left save 1 zs_qt_fire) after=$(timer_left save 2 zs_qt_fire)
if num "$before" && num "$after" && [ "$before" -ge "$after" ]; then
	pass "#zonestate timers lists zs_qt_fire around the save (${before} ms left before it, ${after} ms after)"
else
	failed "#zonestate timers should list zs_qt_fire before and after the save (got '$before' and '$after')"
fi
chat save | grep -q '^zonestate paused owner .* name zs_qt_paused remaining 30000' &&
	pass "#zonestate timers lists the paused zs_qt_paused with its 30 s" ||
	failed "#zonestate timers should list zs_qt_paused paused with 30000 ms (the pause keeps the quest NPC as its owner)"
chat save | grep -q "^zonestate signal npc $type signal 7 " && pass "#zonestate timers lists the queued signal 7" ||
	failed "#zonestate timers should list the signal 7 to NPC type $type"
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes with its load in place" ||
	failed "verify (with AllowLoadCommand on its load-in-place half must run and match)"
docker exec "$container" test -s /server/zone_state/zs_qt_a &&
	pass "zone_state/zs_qt_a exists in $container" || failed "zone_state/zs_qt_a is not in $container:/server"
rr=$(chat save | grep '^zs_qt rr remaining' | head -1 | awk '{ print $4 }')
if num "$rr" && [ "$rr" -ge 45000 ] && [ "$rr" -le 50000 ]; then
	pass "resumetimer while zs_qt_rr ran restarted it with its paused ${rr} ms"
else
	failed "resumetimer while zs_qt_rr ran should restart it with about 50000 ms (stock left the 5000 ms one), got '${rr}'"
fi
chat save | grep -q '^zs_qt late done: quest late true late_p true plain true plain_p true' &&
	pass "timers set after the save on both NPCs (running and paused)" ||
	failed "zs_qt late should set a running and a paused timer on both NPCs: $(chat save | grep '^zs_qt late' | head -1)"
ck=$(chat save | grep '^zs_qt check:' | head -1)
[ "$ck" = "zs_qt check: fire true paused true late false late_p false plain false plain_p false" ] &&
	pass "load in place: the quest NPC holds the file's timers only; the plain NPC's timers (none in the file) are gone" ||
	failed "load in place should leave the quest NPC with zs_qt_fire and zs_qt_paused only and the plain NPC with none: ${ck:-no check line}"
chat save | grep '^zonestate load: note: .*quest timer' | sed 's/^/INFO /'
chat save | grep -q '^zs_qt fired' && failed "zs_qt_fire fired before the save run ended (raise FIRE_MS)"
num "$before" || { failed "no saved time left for zs_qt_fire: cannot time the load run"; exit 1; }

# 3. the fresh zone loads the file; the timer fires once, on time
wait_s=$(( before / 1000 + 10 ))
sed -e "s/@ZONE@/$zone/g" -e "s/@WAIT@/$wait_s/g" "$here/zs_qt_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
chat load | grep -q '^zs_qt status: no quest npc' && pass "the fresh zone has no quest NPC (nor its timers) before the load" ||
	failed "the fresh zone should have no quest NPC before the load"
st=$(chat load | grep '^zs_qt status: has_fire' | head -1)
left=$(printf '%s' "$st" | awk '{ for (i = 1; i < NF; i++) if ($i == "remaining") print $(i + 1) }')
t0=$(printf '%s' "$st" | awk '{ print $NF }')
if num "$left" && [ "$left" -le "$before" ] && [ "$left" -ge $(( after - 2000 )) ]; then
	pass "after the load, zs_qt_fire has the saved time left (${left} ms; saved between ${after} and ${before})"
else
	failed "after the load, zs_qt_fire should have the saved time left (${after}-${before} ms), got: ${st:-no status}"
fi
printf '%s' "$st" | grep -q 'paused true' && pass "after the load, zs_qt_paused is paused" ||
	failed "after the load, zs_qt_paused should be paused: ${st:-no status}"
chat load | grep -q "^zonestate signal npc $type signal 7 " && pass "after the load, the signal 7 is still queued" ||
	failed "after the load, the signal 7 to NPC type $type should be queued"
l=$(chat load | grep '^zonestate load: section quest:')
case $l in
	*": equal"*) pass "after the load, section quest equals the file" ;;
	*) failed "after the load, section quest should equal the file: ${l:-no quest section line}" ;;
esac
chat load | grep '^zonestate load: note: .*quest timer' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"
fired=$(chat load | grep -c '^zs_qt fired zs_qt_fire')
t1=$(chat load | grep '^zs_qt fired zs_qt_fire' | head -1 | awk '{ print $5 }')
if [ "$fired" = 1 ] && chat load | grep -q '^zs_qt fired zs_qt_fire at [0-9]* count 1$'; then
	pass "zs_qt_fire fired once after the load"
else
	failed "zs_qt_fire should fire exactly once after the load (fired $fired time(s))"
fi
if num "$t0" && num "$t1" && num "$left"; then
	late=$(( t1 - t0 - left / 1000 ))
	# os.time() is whole seconds on both sides, and the zone checks quest timers every 100 ms.
	if [ "$late" -ge -2 ] && [ "$late" -le 2 ]; then
		pass "zs_qt_fire fired $(( t1 - t0 )) s after the status that gave it ${left} ms (off by ${late} s)"
	else
		failed "zs_qt_fire fired $(( t1 - t0 )) s after the status that gave it ${left} ms (off by ${late} s)"
	fi
fi
r=$(chat load | grep '^zs_qt resumed remaining' | head -1 | awk '{ print $4 }')
if num "$r" && [ "$r" -ge 29000 ] && [ "$r" -le 30000 ]; then
	pass "resumed after the load, zs_qt_paused had its frozen ${r} ms"
else
	failed "resumed after the load, zs_qt_paused should have about 30000 ms, got '${r}'"
fi

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
