#!/usr/bin/env bash
# Zone state, slice S5-10 live checks (docs/server/zone-state.md 16.3, step5-plan.md S5-10): a door moved by a quest
# keeps its place across #zonestate save, a zone restart and #zonestate load, and a door a quest made is made again by
# the load; a fellowship invitation survives a save
# and load in place. Run on the Docker host of the test server with world and zones built from the S5-10 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> [MEMBER_USER=.. MEMBER_PASS=.. MEMBER_CHAR=..] \
#   utils/zone_state/smoke/zs_systems.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   MEMBER_*     a second account and character (any status) for the fellowship check; without them it is SKIP.
#                Fellowship:FellowshipsEnabled must be on, and neither character in a fellowship
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts). Never printed
#   ZONE, OTHER  the zone under test and a second zone (default qeynos2, qeynos). ZONE must have a plain door and no
#                player.lua of its own
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: both ZoneState rules at the end (step5-plan.md 1.7: on on the test server)
#
# Steps (about 4 minutes):
#   0. zs_zone_check.sql: the quest store is on and ZONE has no player.lua; zs_systems_script.sql installs the script
#   1. zs_zone_rules.quest: ZoneState:AllowLoadCommand on (verify runs its load-in-place half, load is allowed)
#   2. zs_systems_door.quest: a door made by the quest (eq.create_door); the nearest plain door moved 6 units, turned
#      and made bigger by the quest; verify passes; saved to zone_state/zs_sys_a; the zone is shut down
#   3. zs_systems_load.quest: in the fresh zone the door is back at its content place; after the load it is where the
#      quest put it (same x, y, z, heading, size); the made door is gone in the fresh zone and after the load it is
#      there again, once, where it was made; section doors equals the file; verify passes
#   4. (MEMBER_*) zs_systems_fs_leader.quest and zs_systems_fs_member.quest at once: an invitation open at the save,
#      declined, loaded back: a second invite is refused as "already considering an invitation"; section systems
#      equals the file after the load
#   5. zs_systems_script_off.sql removes the script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '6,18p' "$0"; exit 2; }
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

run_probe() { # run_probe NAME QUEST-FILE USER PASS CHAR: the log is $work/NAME.log; returns the probe's exit code
	timeout 300 "$probe" "$host" "$3" "$4" --char "$5" --seconds 240 --quest "$2" >"$work/$1.log" 2>&1
}

report() { # report NAME RC: PASS/FAIL on the probe's summary
	local summary
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
	if [ "$2" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		failed "$1: ${summary:-no summary (exit $2)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
	fi
}

play() { # play NAME QUEST-FILE: as CHAR
	run_probe "$1" "$2" "$user" "$passwd" "$char"
	local rc=$?
	report "$1" $rc
	return $rc
}

rules() { # rules LOAD FAULT
	sed -e "s/@LOAD@/$1/g" -e "s/@FAULT@/$2/g" "$here/zs_zone_rules.quest" >"$work/rules.quest"
	play "rules_$1_$2" "$work/rules.quest" >/dev/null || failed "setting the rules to load=$1 fault=$2"
}

cleanup() {
	if [ "$installed" = 1 ]; then
		sql zs_systems_script_off.sql >/dev/null ||
			echo "WARN: zs_systems_script_off.sql failed; remove $zone/player.lua (updated_by s5-10-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_sys lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_sys'
}

section_equal() { # section_equal LOG SECTION: PASS/FAIL on "zonestate load: section SECTION: equal"
	local l
	l=$(chat "$1" | grep "^zonestate load: section $2:")
	case $l in
		*": equal"*) pass "after the load, section $2 equals the file" ;;
		'') info "section $2: not in the state" ;;
		*)
			# Before S5-3 the fresh zone's NPCs are not the saved ones and may hold a saved door's entity id: the load
			# keeps the door's own id and notes it. Accepted when every difference #zonestate diff shows for the
			# section is an entity_id (zs_zone.sh does the same).
			local held other
			held=$(chat "$1" | grep -Ec "^zonestate load: note: door (keeps|takes) entity id .* is held here")
			other=$(chat "$1" | grep "^zonestate diff: $2\[" | grep -vc "\.entity_id: ")
			if [ "$2" = doors ] && [ "$held" -gt 0 ] && [ "$other" = 0 ]; then
				pass "after the load, section doors equals the file but for $held entity id(s) the fresh zone's NPCs hold"
			else
				failed "after the load, section $2 differs: $l"
			fi
			;;
	esac
}

# 0. the test script
line=$(sql zs_zone_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
body="FROM_BASE64('$(base64 -w0 "$here/zs_systems_player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@BODY@|$body|g" "$here/zs_systems_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1. loads allowed
rules true false

# 2. a door moved by the quest, saved
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_systems_door.quest" >"$work/door.quest"
play door "$work/door.quest"
chat door | sed 's/^/  /'
moved=$(chat door | sed -n 's/^zs_sys moved: //p' | head -1)
before=$(chat door | sed -n 's/^zs_sys before: //p' | head -1)
door=$(printf '%s' "$moved" | sed -n 's/^zs_sys door \([0-9]*\) at .*/\1/p')
if [ -z "$door" ]; then
	failed "the quest moved no door (no 'zs_sys moved' line): does $zone have a plain door?"
	exit 1
fi
[ "$moved" != "$before" ] && pass "the quest moved door $door: $before -> ${moved#zs_sys door $door at }" ||
	failed "door $door did not move ($before)"
created=$(chat door | sed -n 's/^zs_sys created: //p' | head -1)
made=$(printf '%s' "$created" | sed -n 's/^zs_sys door \([0-9]*\) at .*/\1/p')
if [ -n "$made" ]; then
	pass "the quest made door $made: ${created#zs_sys door $made at }"
else
	failed "the quest made no door (no 'zs_sys created' line)"
	made=0
fi
docker exec "$container" test -s /server/zone_state/zs_sys_a &&
	pass "zone_state/zs_sys_a exists in $container" || failed "zone_state/zs_sys_a is not in $container:/server"

# 3. the fresh zone loads it
sed -e "s/@ZONE@/$zone/g" -e "s/@DOOR@/$door/g" -e "s/@MADE@/$made/g" "$here/zs_systems_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
fresh=$(chat load | sed -n 's/^zs_sys now: //p' | sed -n 1p)
after=$(chat load | sed -n 's/^zs_sys now: //p' | sed -n 2p)
[ "$fresh" = "$before" ] && pass "the fresh zone has door $door at its content place again" ||
	info "the fresh zone's door $door: $fresh (before the quest: $before)"
[ -n "$after" ] && [ "$after" = "$moved" ] && pass "after the load door $door is where the quest put it: ${after#zs_sys door $door at }" ||
	failed "after the load door $door is at '${after#zs_sys door $door at }', the quest had put it at '${moved#zs_sys door $door at }'"
made_fresh=$(chat load | sed -n 's/^zs_sys made: //p' | sed -n 1p)
made_after=$(chat load | sed -n 's/^zs_sys made: //p' | sed -n 2p)
if [ "$made" != 0 ]; then
	[ "$made_fresh" = "no door $made" ] && pass "the fresh zone has no door $made (the made door went with the old zone)" ||
		info "the fresh zone's door $made: $made_fresh"
	[ "$made_after" = "$created count 1" ] && pass "after the load the made door $made is there again, once, where it was made" ||
		failed "after the load the made door is '$made_after', it was made as '$created' (want count 1)"
	chat load | grep -q "^zonestate load: note: made door $made (.*) made again" &&
		pass "the load notes the made door made again" || info "no 'made door $made ... made again' note"
fi
section_equal load doors
l=$(chat load | grep '^zonestate load: clients here were sent')
case $l in *"whole door list"*) pass "the clients in the zone were sent the door list again" ;;
	*) info "${l:-no door or ground spawn needed sending again}" ;; esac
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"

# 4. a fellowship invitation across a save and load in place
if [ -n "${MEMBER_USER:-}" ] && [ -n "${MEMBER_PASS:-}" ] && [ -n "${MEMBER_CHAR:-}" ]; then
	sed -e "s/@ZONE@/$zone/g" "$here/zs_systems_fs_member.quest" >"$work/fs_member.quest"
	sed -e "s/@ZONE@/$zone/g" -e "s/@MEMBER@/$MEMBER_CHAR/g" "$here/zs_systems_fs_leader.quest" >"$work/fs_leader.quest"
	run_probe fs_member "$work/fs_member.quest" "$MEMBER_USER" "$MEMBER_PASS" "$MEMBER_CHAR" &
	member_pid=$!
	sleep 3
	run_probe fs_leader "$work/fs_leader.quest" "$user" "$passwd" "$char"
	leader_rc=$?
	wait "$member_pid"
	member_rc=$?
	report fs_member $member_rc
	report fs_leader $leader_rc
	chat fs_leader | sed 's/^/  /'
	chat fs_leader | grep '^zonestate diff: ' | grep -q 'fellowship_invite' &&
		pass "after the decline, #zonestate diff shows the invitation gone from the zone" ||
		failed "the diff after the decline should name the fellowship_invite record"
	section_equal fs_leader systems
	sed -n 's/^  chat: //p' "$work/fs_leader.log" | grep -q 'is already considering an invitation' &&
		pass "after the load the server holds the invitation again (a second invite is refused)" ||
		failed "after the load a second invite should be refused as 'already considering an invitation'"
else
	skip "fellowship invitation (MEMBER_USER, MEMBER_PASS and MEMBER_CHAR name a second character)"
fi
skip "pending housing transfer: playprobe has no transfer verb (the unit test ZoneStateSystemsTest::HousingTest covers the record)"

# 5. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else rules true true; info "ZoneState rules left on (test server)"; fi
exit $fail
