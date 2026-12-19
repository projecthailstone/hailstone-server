#!/usr/bin/env bash
# Zone state, slice S5-9 live checks (docs/server/zone-state.md 16.11, step5-plan.md S5-9): a raid encounter goes on
# where it was after a save and load, in place and into a freshly booted zone; and the smoke add-on's hs.state and a
# running timer survive the same. The test encounter zs_enc registers its handlers by function name (carried); a
# second one, zs_enc_inline, registers an inline function (refused, so a load does not make it). Run on the Docker host
# of the test server with world and zones built from the S5-9 branch, and the smoke add-ons of this branch installed
# (utils/addons/smoke/smoke_core: "#smoke timer <seconds>" and its tell by character are S5-9's).
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_encounter.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #smoke, #rules setdb, #reload rules, #zoneshutdown)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points, no player.lua and no encounters/zs_enc*.lua of its own
#   NPC_TYPE     the boss's NPC type (default: the lowest NPC type spawned in ZONE); it must have no script in ZONE and
#                nothing in ZONE may kill it (qeytoqrg: NPC_TYPE=4155, as for zs_lua.sh)
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 4 minutes):
#   0. zs_npc_check.sql: the quest store is on, ZONE has no player.lua, the NPC type has no script;
#      zs_encounter_script.sql installs the three test scripts
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_encounter.quest: boss and encounters, phase 2, add-on count 2 and a 90 s timer; #zonestate lua and addons;
#      verify; save zone_state/zs_enc_a; phase 3 and count 3; load in place: phase 2 again and the next hit says the
#      phase 3 line again, count back to 2; the zone is shut down
#   3. zs_encounter_load.quest: the fresh zone loads the file: zs_enc made at phase 2 with its registrations, boss and
#      timer; zs_enc_inline not made (note); the next hit says the phase 3 line; count 2 carried; verify; the add-on
#      timer fires about 75 s after the load
#   4. zs_encounter_script_off.sql removes the test scripts; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,20p' "$0"; exit 2; }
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

play() { # play NAME QUEST-FILE [SECONDS]: runs the quest, PASS/FAIL on its summary; the log is $work/NAME.log
	local secs=${3:-240}
	timeout $((secs + 60)) "$probe" "$host" "$user" "$passwd" --char "$char" --seconds "$secs" --quest "$2" \
		>"$work/$1.log" 2>&1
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
		sql zs_encounter_script_off.sql >/dev/null ||
			echo "WARN: zs_encounter_script_off.sql failed; remove $zone/player.lua and $zone/encounters/zs_enc*.lua (updated_by s5-9-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate, zs_enc and smoke lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_enc\|^smoke'
}
# The Nth "zs_enc status" line.
status() { chat "$1" | grep '^zs_enc status:' | sed -n "${2}p"; }
expect() { # expect WHAT LINE PATTERN
	case $2 in
		$3) pass "$1: $2" ;;
		*) failed "$1: expected '$3', got '${2:-nothing}'" ;;
	esac
}
ticks() { printf '%s' "$1" | awk '{ print $NF }'; }

# 0. the test scripts
line=$(sql zs_npc_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
n=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE path IN ('$zone/$type.lua', '$zone/encounters/zs_enc.lua', '$zone/encounters/zs_enc_inline.lua')" |
	sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err")
[ "$n" = 0 ] || { failed "$zone/$type.lua or $zone/encounters/zs_enc*.lua already has a script: set NPC_TYPE or ZONE"; exit 1; }
info "boss NPC type $type"
sed -e "s/@TYPE@/$type/g" "$here/zs_encounter_player.lua" >"$work/player.lua"
sed -e "s/@TYPE@/$type/g" "$here/zs_encounter_enc.lua" >"$work/enc.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
q="FROM_BASE64('$(base64 -w0 "$work/enc.lua")')"
r="FROM_BASE64('$(base64 -w0 "$here/zs_encounter_inline.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" -e "s|@ENC@|$q|g" -e "s|@INLINE@|$r|g" "$here/zs_encounter_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test scripts: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test scripts installed as $zone/player.lua, $zone/encounters/zs_enc.lua and zs_enc_inline.lua"

# 1-2. rules on; the fight built, listed, saved, moved on and loaded back in place
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_encounter.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
s1=$(status save 1)
expect "the fight before the save" "$s1" "zs_enc status: phase 2 hits 2 shared true boss boss ticks *"
# the encounter's load line comes in the same window as "setup done", which the quest expects (one expect-chat per
# window: each clears what it looked at)
chat save | grep -q '^zs_enc loaded' && pass "the encounter loaded (event_encounter_load ran)" ||
	failed "no \"zs_enc loaded\" line before the fight"
chat save | grep -q '^zonestate lua encounter zs_enc registrations 2' &&
	pass "#zonestate lua: zs_enc is carried with its 2 registrations by name" ||
	failed "#zonestate lua should list zs_enc with 2 registrations"
chat save | grep '^zonestate lua registration zs_enc' | sed 's/^/INFO /'
chat save | grep -q '^zonestate lua encounter zs_enc_inline refused 1 first function' &&
	pass "#zonestate lua: zs_enc_inline is refused (an inline function)" ||
	failed "#zonestate lua should list zs_enc_inline refused for a function: $(chat save | grep 'zs_enc_inline' | head -1)"
chat save | grep -q '^zonestate addon smoke_core version .* timers 1' &&
	pass "#zonestate addons: smoke_core with its timer" ||
	failed "#zonestate addons should list smoke_core with 1 timer: $(chat save | grep '^zonestate addon smoke_core' | head -1)"
chat save | grep '^zonestate addon' | sed 's/^/INFO /'
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes with its load in place" ||
	failed "verify (with AllowLoadCommand on its load-in-place half must run and match)"
s2=$(status save 2)
expect "load in place brings the fight back to phase 2 (not 3)" "$s2" \
	"zs_enc status: phase 2 hits 2 shared true boss boss ticks *"
[ "$(chat save | grep -c '^zs_enc phase 3: the boss enrages')" -ge 2 ] &&
	pass "after the load in place the next hit says the phase 3 line again" ||
	failed "the phase 3 line should come twice (before and after the load in place)"
[ "$(chat save | grep -c '^smoke pong count=3')" -ge 2 ] &&
	pass "the add-on's hs.state came back with the load in place (count 2, a ping says 3 again)" ||
	failed "after the load in place a ping should say count=3 again"
l=$(chat save | grep '^zonestate load: section lua:')
info "after the load in place: ${l:-no lua section line}"
chat save | grep '^zonestate load: note: \(encounter\|addon\|lua encounter\)' | sed 's/^/INFO /'

# 3. the fresh zone loads the file
sed -e "s/@ZONE@/$zone/g" "$here/zs_encounter_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
first=$(status load 1)
case $first in
	"zs_enc status:"*) expect "after the load into the fresh zone" "$first" \
		"zs_enc status: phase 2 hits 2 shared true boss boss ticks *" ;;
	*) failed "the fresh zone should answer zs_enc status only after the load" ;;
esac
chat load | grep -q "^zonestate load: note: encounter zs_enc_inline of the state is not made" &&
	pass "zs_enc_inline is not made by the load (its registration was refused)" ||
	failed "the load should note that zs_enc_inline is not made"
chat load | grep -q '^zs_enc inline said' && failed "zs_enc_inline answered after the load (it should not exist)" ||
	pass "zs_enc_inline does not answer after the load"
chat load | grep -q '^zs_enc phase 3: the boss enrages' && pass "the carried registrations go on: the phase 3 line" ||
	failed "the next hit after the load should say the phase 3 line"
s3=$(status load 2)
expect "the fight goes on from the carried state" "$s3" "zs_enc status: phase 3 hits 3 shared true boss boss ticks *"
t1=$(ticks "$first") t2=$(ticks "$s3")
[ -n "$t1" ] && [ -n "$t2" ] && [ "$t2" -gt "$t1" ] && pass "the encounter's timer runs on after the load ($t1 -> $t2)" ||
	failed "the encounter's timer should run on after the load (ticks '$t1' -> '$t2')"
chat load | grep -q '^smoke pong count=3' && pass "the add-on's hs.state was carried (count 2, a ping says 3)" ||
	failed "after the load a ping should say count=3"
chat load | grep -q '^zonestate addon smoke_core timer tell remaining [1-9]' &&
	pass "the add-on's timer was carried (ms left on this zone's clock)" ||
	failed "#zonestate addons should list smoke_core's timer tell with time left"
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"
chat load | grep -q '^smoke timer fired' && pass "the carried add-on timer fired in the fresh zone" ||
	failed "the carried add-on timer should fire (smoke timer fired)"
chat load | grep '^zonestate load: note:' | sed 's/^/INFO /'

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
