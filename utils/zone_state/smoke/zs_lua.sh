#!/usr/bin/env bash
# Zone state, slice S5-8 live checks (docs/server/zone-state.md 16.7, step5-plan.md S5-8): quest scripts' file-level
# state (Lua upvalues and globals) survives a save and load. player.lua of the zone under test keeps a counter, a list
# and an index sharing their entries, a table holding itself, a quest NPC object, a module class instance and a
# global; the quest NPC's own script holds a closure made at runtime, which the capture refuses, so that script is
# reset at a load. Run on the Docker host of the test server with world and zones built from the S5-8 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_lua.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE     the quest NPC's type (default: the lowest NPC type spawned in ZONE); it must have no script in ZONE
#                and nothing in ZONE may kill it (qeytoqrg: NPC_TYPE=4155, as for zs_quest_timer.sh)
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 2 minutes):
#   0. zs_npc_check.sql: the quest store is on, ZONE has no player.lua, the NPC type has no script; zs_lua_script.sql
#      installs the two test scripts
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_lua.quest: setup, 3 bumps; #zonestate lua lists player carried and npc_<type> refused (function); the report
#      counts 1 refused; verify; save zone_state/zs_lua_a; 2 more bumps; load in place: counter 3 again, list and index
#      still shared, the NPC script reset; the zone is shut down
#   3. zs_lua_load.quest: the fresh zone's player.lua is as its load leaves it (counter 0); load: counter 3, shared,
#      ring, the quest NPC object, the box and the global back; a bump goes on to 4; verify passes
#   4. zs_lua_script_off.sql removes the test scripts; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '8,18p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
final=${FINAL_RULES:-on}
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
		sql zs_lua_script_off.sql >/dev/null ||
			echo "WARN: zs_lua_script_off.sql failed; remove $zone/player.lua and $zone/$type.lua (updated_by s5-8-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_lua lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_lua'
}
# The Nth "zs_lua status" line.
status() { chat "$1" | grep '^zs_lua status:' | sed -n "${2}p"; }
expect() { # expect WHAT LINE PATTERN
	case $2 in
		$3) pass "$1: $2" ;;
		*) failed "$1: expected '$3', got '${2:-nothing}'" ;;
	esac
}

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
info "quest NPC type $type"
sed -e "s/@TYPE@/$type/g" "$here/zs_lua_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
q="FROM_BASE64('$(base64 -w0 "$here/zs_lua_type.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s/@TYPE@/$type/g" -e "s|@PLAYER@|$p|g" -e "s|@NPC@|$q|g" "$here/zs_lua_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test scripts: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test scripts installed as $zone/player.lua and $zone/$type.lua"

# 1-2. rules on; the state built, listed, saved, changed and loaded back in place
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_lua.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
box=$(chat save | grep '^zs_lua setup done' | head -1 | awk '{ print $NF }')
[ "$box" = true ] || info "lua_modules/aa_box did not load (box $box): the class instance is not tested"
s1=$(status save 1)
expect "the state before the save" "$s1" "zs_lua status: counter 3 list 3 shared true ring true npc *:quest area * global g3"
chat save | grep -q '^zs_lua npc hits [1-9][0-9]* cb true' && pass "the NPC script holds its runtime closure" ||
	failed "the NPC script should say hits >= 1 cb true before the save: $(chat save | grep '^zs_lua npc' | head -1)"
chat save | grep -q '^zonestate lua script player entries [1-9]' && pass "#zonestate lua: player is carried" ||
	failed "#zonestate lua should list player with entries: $(chat save | grep '^zonestate lua script player' | head -1)"
chat save | grep -q "^zonestate lua script npc_$type refused [0-9]* first function at upvalue g:event_signal^cb" &&
	pass "#zonestate lua: npc_$type is refused (a function made at runtime, upvalue cb)" ||
	failed "#zonestate lua should list npc_$type refused for cb: $(chat save | grep "^zonestate lua script npc_$type" | head -1)"
chat save | grep '^zonestate lua upvalue\|^zonestate lua global' | sed 's/^/INFO /'
chat save | grep '^zonestate lua report' | sed 's/^/INFO /'
chat save | grep -q '^zonestate lua report cause function: [1-9]' && pass "#zonestate lua report counts the refusal by cause" ||
	failed "#zonestate lua report should count a function refusal"
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes with its load in place" ||
	failed "verify (with AllowLoadCommand on its load-in-place half must run and match)"
s2=$(status save 2)
expect "load in place brings the saved state back (counter 3, not 5)" "$s2" \
	"zs_lua status: counter 3 list 3 shared true ring true npc *:quest area * global g3"
[ "$(printf '%s' "$s1" | awk '{ print $14 }')" = "$(printf '%s' "$s2" | awk '{ print $14 }')" ] &&
	pass "the box's area is the saved one" || failed "the box's area should be the saved one: '$s1' vs '$s2'"
chat save | grep -q '^zs_lua npc hits 0 cb false' && pass "load in place reset the NPC script (refused state)" ||
	failed "load in place should reset the NPC script: $(chat save | grep '^zs_lua npc' | tail -1)"
chat save | grep -q "^zonestate load: note: lua npc_$type: its state was not captured" &&
	pass "the load notes the reset of npc_$type" || failed "the load should note the reset of npc_$type"
l=$(chat save | grep '^zonestate load: section lua:')
case $l in *": equal"*) pass "after the load in place, section lua equals the file (the reset script is refused again)" ;;
	*) info "after the load in place: ${l:-no lua section line} (the reset NPC script holds no closure until signal 9)" ;; esac

# 3. the fresh zone loads the file
sed -e "s/@ZONE@/$zone/g" "$here/zs_lua_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
expect "the fresh zone's player.lua is as its load leaves it" "$(status load 1)" \
	"zs_lua status: counter 0 list 0 shared false ring true npc nil area * global nil"
expect "after the load into the fresh zone" "$(status load 2)" \
	"zs_lua status: counter 3 list 3 shared true ring true npc *:quest area * global g3"
[ "$(status load 2 | awk '{ print $14 }')" = "$(printf '%s' "$s1" | awk '{ print $14 }')" ] &&
	pass "the box's area came back" || failed "the box's area should come back: '$(status load 2)' vs '$s1'"
expect "the handlers go on from the carried state" "$(status load 3)" \
	"zs_lua status: counter 4 list 4 shared true ring true npc *:quest area * global g4"
chat load | grep -q '^zs_lua npc hits 0 cb false' && pass "the NPC script starts fresh (its state was refused)" ||
	failed "the NPC script should start fresh after the load: $(chat load | grep '^zs_lua npc' | head -1)"
l=$(chat load | grep '^zonestate load: section lua:')
info "after the load: ${l:-no lua section line}"
chat load | grep '^zonestate load: note: lua' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
