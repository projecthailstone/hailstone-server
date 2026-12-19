#!/usr/bin/env bash
# Zone state, slice S5-3 live checks (docs/server/zone-state.md 16.2, step5-plan.md S5-3): NPC core state. A quest
# changes NPCs (loot, entity variables, a special ability, an override, a proximity); #zonestate npc shows the quest
# NPC's generation go up on AddItem; verify and size; the state saved, the zone booted fresh, the state loaded back in
# place: the NPCs' loot, variables, overrides, abilities and proximity are the saved ones and the npcs section equals
# the file's. Run on the Docker host of the test server with world and zones built from the S5-3 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_npc.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, items). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE, ITEM_ID  the quest NPC's type and the item given (default: the lowest NPC type spawned in ZONE, the
#                lowest item id above 1000). NPC_TYPE must have no script of its own in ZONE
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 3 minutes):
#   0. zs_npc_check.sql: the quest store is on, ZONE has no player.lua, the NPC type has no script; zs_npc_script.sql
#      installs the two test scripts
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_npc.quest: setup; #zonestate npc before and after a quest AddItem (the generation goes up); verify; size;
#      save zone_state/zs_npc_a; the zone is shut down
#   3. zs_npc_load.quest: no zs_npc NPC in the fresh zone; load; the zs_npc NPCs equal the saved ones (but for entity
#      id, uid and generation: so also level, level roll, hp, max hp and damage, across the restart); no NPC's hp
#      is above its max hp; the npcs and traps sections equal the file's; verify passes
#   4. zs_npc_script_off.sql removes the test scripts; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,21p' "$0"; exit 2; }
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
type=
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
skip() { echo "SKIP $*"; }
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
		sql zs_npc_script_off.sql >/dev/null ||
			echo "WARN: zs_npc_script_off.sql failed; remove $zone/player.lua and $zone/$type.lua (updated_by s5-3-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_npc'
}
# The zs_npc NPC lines of one "#zonestate npc var zs_npc" (the Nth in the log), without what a load may change: the
# entity id, uid, generation and record size.
npcs() { # npcs NAME N
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate (npc |no NPC matches)/ { if (!inrun) { run++; inrun = 1 } if (run == n && /^zonestate npc /) print; next }
		{ inrun = 0 }' |
		sed -E 's/ id [0-9]+ uid 0x[0-9a-f]+//; s/ generation [0-9]+//; s/ record [0-9]+ bytes//' | sort
}
generation() { # generation NAME N: the quest NPC's (spawn2 0) generation in the Nth listing
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate (npc |no NPC matches)/ { if (!inrun) { run++; inrun = 1 } if (run == n && / spawn2 0 /) print; next }
		{ inrun = 0 }' | grep -o 'generation [0-9]*' | head -1 | cut -d' ' -f2
}

# 0. the test scripts
line=$(sql zs_npc_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)} item=${ITEM_ID:-$(printf '%s' "$line" | cut -f4)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $item in ''|NULL|*[!0-9]*) failed "no item id (set ITEM_ID)"; exit 1 ;; esac
n=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE path = '$zone/$type.lua'" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err")
[ "$n" = 0 ] || { failed "$zone/$type.lua already has a script: set NPC_TYPE to another type"; exit 1; }
info "quest NPC type $type, item $item"
sed -e "s/@TYPE@/$type/g" -e "s/@ITEM@/$item/g" "$here/zs_npc_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
q="FROM_BASE64('$(base64 -w0 "$here/zs_npc_type.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s/@TYPE@/$type/g" -e "s|@PLAYER@|$p|g" -e "s|@NPC@|$q|g" "$here/zs_npc_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test scripts: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test scripts installed as $zone/player.lua and $zone/$type.lua"

# 1-2. rules on; the NPCs changed, the state saved
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_npc.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
g1=$(generation save 1) g2=$(generation save 2)
if [ -n "$g1" ] && [ -n "$g2" ] && [ "$g2" -gt "$g1" ]; then
	pass "a quest AddItem bumped the quest NPC's state generation ($g1 -> $g2)"
else
	failed "the quest NPC's generation should go up on AddItem (before '$g1', after '$g2')"
fi
saved=$(npcs save 3)
[ "$(printf '%s\n' "$saved" | grep -c 'proximity yes')" -ge 1 ] && pass "the quest NPC has its proximity" ||
	failed "the quest NPC should have a proximity (signal 77 to $zone/$type.lua)"
[ "$(printf '%s\n' "$saved" | grep -c .)" -ge 2 ] && pass "two zs_npc NPCs (quest and spawn point) before the save" ||
	failed "expected two zs_npc NPCs before the save, got: $saved"
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes with its load in place" ||
	failed "verify (with AllowLoadCommand on its load-in-place half must run and match)"
l=$(chat save | grep '^zonestate size' | grep -i 'npcs' | head -1)
info "size: ${l:-no npcs line in #zonestate size}"
docker exec "$container" test -s /server/zone_state/zs_npc_a &&
	pass "zone_state/zs_npc_a exists in $container" || failed "zone_state/zs_npc_a is not in $container:/server"

# 3. the fresh zone loads the file
sed -e "s/@ZONE@/$zone/g" "$here/zs_npc_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
chat load | grep -q '^zonestate no NPC matches var zs_npc' && pass "the fresh zone has no zs_npc NPC before the load" ||
	failed "the fresh zone should have no zs_npc NPC before the load"
loaded=$(npcs load 2)
if [ -n "$loaded" ] && [ "$loaded" = "$saved" ]; then
	pass "after the load, the zs_npc NPCs equal the saved ones (loot, coin, variables, overrides, abilities, proximity," \
		"level, level roll, hp, max hp, damage)"
else
	failed "after the load, the zs_npc NPCs differ from the saved ones"
	diff <(printf '%s\n' "$saved") <(printf '%s\n' "$loaded") | sed 's/^/  /'
fi
printf '%s\n' "$loaded" | grep -o 'level [0-9]* rolled [0-9]* hp [0-9-]*/[0-9]* dmg [0-9]*-[0-9]*' | sed 's/^/INFO loaded: /'
over=$(printf '%s\n' "$loaded" | grep -o 'hp [0-9-]*/[0-9]*' | awk '{ split($2, v, "/"); if (v[1] + 0 > v[2] + 0) print }')
[ -z "$over" ] && pass "after the load, no zs_npc NPC has more hp than its max hp" ||
	failed "after the load, hp above max hp: $over"
for s in npcs traps; do
	l=$(chat load | grep "^zonestate load: section $s:")
	case $l in
		*": equal"*) pass "after the load, section $s equals the file" ;;
		'') info "section $s: not in the state" ;;
		*)
			# An NPC whose saved entity id a player holds here (the GM itself, zoning in first) keeps or takes another
			# id and the load notes it: accepted when every difference the load itself lists for the section (its
			# "zonestate load:   <section>[uid]" lines, taken at the load; a later #zonestate diff also shows NPCs that
			# walked since) is an entity id. An NPC saved with hp above the max hp it has here (a max-hp buff: buffs
			# are carried from S5-4) is held to its max and noted; its npc.hp line is accepted with that note.
			held=$(chat load | grep -Ec "^zonestate load: note: .* (keeps|takes) entity id .* is held here")
			clamped=$(chat load | grep -c "^zonestate load: note: NPC .*: hp [0-9]* is above its max hp [0-9]* here, held to it")
			hp_lines=$(chat load | grep "^zonestate load:   $s\[" | grep -c "\.hp: ")
			others=$(chat load | grep "^zonestate load:   $s\[" | grep -Evc "\.(entity_id|trigger_entity_id|hp): ")
			[ "$hp_lines" -le "$clamped" ] || others=$((others + hp_lines))
			[ "$hp_lines" = 0 ] || info "section $s: $hp_lines NPC(s) saved above their max hp here, held to it (max-hp buffs: S5-4)"
			if [ "$held" -gt 0 ] && [ "$others" = 0 ]; then
				pass "after the load, section $s equals the file but for $held entity id(s) held here by players"
			else
				failed "after the load, section $s differs: $l"
			fi
			;;
	esac
done
for s in ids spawns; do
	l=$(chat load | grep "^zonestate load: section $s:")
	info "section $s (the uid era and players are S5-16's; spawn timers run on): ${l#zonestate load: }"
done
chat load | grep '^zonestate load: note: ' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
