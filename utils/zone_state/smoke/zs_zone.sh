#!/usr/bin/env bash
# Zone state, slice S5-2 live checks (docs/server/zone-state.md 16, step5-plan.md S5-2): the zone-level state
# saved, the zone booted fresh, the state loaded back in place with the same section digests; #zonestate verify; and
# #zonestate crash, hang and load refused while their rules are off. Run on the Docker host of the test server with
# world and zones built from the S5-2 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_zone.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, ground_spawns, zone). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                doors and no player.lua of its own; ground spawns are used when it has some (else that step is SKIP)
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end. step5-plan.md 1.7 has them on on the test
#                server
#   FAULTS=1     also run zs_zone_faults.quest: hang 5 returns, crash takes the zone process down (a core where the
#                container's core pattern puts one)
#
# Steps (about 4 minutes):
#   0. zs_zone_check.sql: the quest store is on and ZONE has no player.lua; zs_zone_script.sql installs the test script
#   1. zs_zone_rules.quest: both rules off
#   2. zs_zone.quest: crash, hang and load refused; setup (zone variable, zone timers, a door held open); a ground
#      spawn picked; verify passes (its load-in-place half skipped: AllowLoadCommand is off); save
#      zone_state/zs_zone_a; the zone is shut down
#   3. zs_zone_rules.quest: both rules on
#   4. zs_zone_load.quest: the fresh zone's digest differs from the file's; load; the sections zone, doors, objects
#      and traps equal the file's (objects but for dropped items while ZoneState:PersistGroundItems is off: a load in
#      place does not make them again, by design) (spawns and ids are reported: NPCs and players are not carried until S5-3/S5-16);
#      the uid generator is not wound back to the file's era; the clients were sent the re-keyed ground spawns and
#      doors; the digest after the load; verify passes with its load-in-place half
#   5. (FAULTS=1) zs_zone_faults.quest
#   6. zs_zone_script_off.sql removes the test script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '7,18p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
final=${FINAL_RULES:-on}
host=$1 user=$2 passwd=$3 char=$4
work=$(mktemp -d)
logs=${ZS_LOGS:-/tmp}
installed=0
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
skip() { echo "SKIP $*"; }
info() { echo "INFO $*"; }

sql() { sed -e "s/@ZONE@/$zone/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }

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
		sql zs_zone_script_off.sql >/dev/null || echo "WARN: zs_zone_script_off.sql failed; remove $zone/player.lua (updated_by s5-2-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_zone'
}

# 0. the test script
line=$(sql zs_zone_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2) grounds=$(printf '%s' "$line" | cut -f3)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
body="FROM_BASE64('$(base64 -w0 "$here/zs_zone_player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@BODY@|$body|g" "$here/zs_zone_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1-2. rules off; the zone's state saved
rules false false
pickup='# '
if [ "${grounds:-0}" -gt 0 ]; then pickup=''; else skip "ground spawn: $zone has none in ground_spawns"; fi
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" -e "s/@PICKUP@/$pickup/g" "$here/zs_zone.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
saved=$(chat save | grep -o 'digest 0x[0-9a-f]*' | head -1)
chat save | grep -q 'load in place, save again: skipped' && pass "verify with AllowLoadCommand off skips the load in place" ||
	failed "verify with AllowLoadCommand off should skip its load in place"
docker exec "$container" test -s /server/zone_state/zs_zone_a &&
	pass "zone_state/zs_zone_a exists in $container" || failed "zone_state/zs_zone_a is not in $container:/server"

# 3-4. rules on; the fresh zone loads the file
rules true true
sed -e "s/@ZONE@/$zone/g" "$here/zs_zone_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
fresh=$(chat load | grep '^zonestate digest' | head -1 | grep -o 'digest 0x[0-9a-f]*')
[ -n "$fresh" ] && [ "$fresh" != "$saved" ] && pass "the fresh zone's state differs from the file before the load ($fresh)" ||
	failed "the fresh zone's digest ($fresh) should differ from the saved one ($saved)"
# ZoneState:PersistGroundItems (ruleset 1), for the objects section below; empty when it cannot be read
persist=$(echo "SELECT rule_value FROM rule_values WHERE ruleset_id = 1 AND rule_name = 'ZoneState:PersistGroundItems'" |
	sh -c "$CONTENT_SQL -N -B" 2>/dev/null | tail -1)
for s in zone doors objects traps; do
	l=$(chat load | grep "^zonestate load: section $s:")
	case $l in
		*": equal"*) pass "after the load, section $s equals the file" ;;
		'') info "section $s: not in the state (none of these in $zone)" ;;
		*)
			# Before S5-3 the fresh zone's NPCs are not the saved ones and may hold a saved door's or ground spawn's
			# entity id (more or fewer NPCs spawned): the load then keeps the item's own id and notes it ("... keeps
			# entity id N: the saved id M is held here"). Such a section differs only in entity ids: accepted when
			# those notes are there for it and every difference #zonestate diff shows for it is an entity_id.
			# A dropped item (objects kind 2, S5-11) in the file is not made again by a load in place while
			# ZoneState:PersistGroundItems is off: by design, putting dropped items back is that setting's job. Such a
			# record shows as "objects[uid]: only in the first (kind 2)"; it is accepted (INFO) unless the rule is on.
			case $s in doors) kind=door ;; objects) kind="ground spawn" ;; *) kind="" ;; esac
			held=0; other=1; dropped=0
			if [ -n "$kind" ]; then
				held=$(chat load | grep -Ec "^zonestate load: note: $kind (keeps|takes) entity id .* is held here")
				other=$(chat load | grep "^zonestate diff: $s\[" | grep -vc "\.entity_id: ")
				if [ "$s" = objects ]; then
					dropped=$(chat load | grep "^zonestate diff: objects\[" | grep -c ": only in the first (kind 2)$")
					other=$((other - dropped))
				fi
			fi
			if [ "$dropped" -gt 0 ] && [ "$persist" = true ]; then
				failed "after the load, section $s lacks $dropped dropped item(s) though ZoneState:PersistGroundItems is on: $l"
			elif [ "$other" = 0 ] && [ "$dropped" -gt 0 ]; then
				pass "after the load, section $s equals the file but for $dropped dropped item(s) a load in place does not make again (ZoneState:PersistGroundItems ${persist:-unknown}, by design) and $held held entity id(s)"
			elif [ "$held" -gt 0 ] && [ "$other" = 0 ]; then
				pass "after the load, section $s equals the file but for $held entity id(s) the fresh zone's NPCs hold (S5-3 carries NPCs)"
			else
				failed "after the load, section $s differs: $l"
			fi
			;;
	esac
done
for s in ids spawns; do
	l=$(chat load | grep "^zonestate load: section $s:")
	info "section $s (NPCs and players are S5-3's and S5-16's): ${l#zonestate load: }"
done
whole=$(chat load | grep '^zonestate load: whole state')
file_d=$(printf '%s' "$whole" | sed -n 's/.*file \(0x[0-9a-f]*\).*/\1/p')
now_d=$(printf '%s' "$whole" | sed -n 's/.* now \(0x[0-9a-f]*\).*/\1/p')
if [ -n "$file_d" ] && [ "$file_d" = "$now_d" ]; then
	pass "the whole state's digest after the load equals the file's ($file_d)"
else
	info "whole state: file $file_d, after the load $now_d (differs only through ids and spawns before S5-3/S5-16)"
fi
l=$(chat load | grep '^zonestate load: note: uids continue')
[ -n "$l" ] && pass "the uid generator kept this boot's era (${l#zonestate load: note: })" ||
	failed "the load across a restart should keep this boot's uid era (no 'uids continue' note)"
l=$(chat load | grep '^zonestate load: clients here were sent')
info "${l:-no ground spawn or door needed sending again}"
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load (with AllowLoadCommand on its load-in-place half must run and match)"

# 5. faults
if [ "${FAULTS:-0}" = 1 ]; then
	sed -e "s/@ZONE@/$zone/g" "$here/zs_zone_faults.quest" >"$work/faults.quest"
	play faults "$work/faults.quest" || true
	chat faults | grep -q 'hang over' && pass "hang 5 spun the zone thread and returned" || failed "hang 5"
	docker exec "$container" sh -c 'grep -l "zonestate crash by" /server/logs/zone/*.log 2>/dev/null | tail -1' |
		grep -q . && pass "the zone log has the crash line (check the core and the launcher's restart by hand)" ||
		failed "no 'zonestate crash by' line in /server/logs/zone"
else
	skip "faults with the rule on (FAULTS=1 runs them: hang returns, crash takes the zone process down)"
fi

# 6. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
