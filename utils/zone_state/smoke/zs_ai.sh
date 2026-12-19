#!/usr/bin/env bash
# Zone state, slice S5-4 live checks (docs/server/zone-state.md 16.4, step5-plan.md S5-4): NPC combat and AI state
# mid-fight. A quest NPC is engaged on the GM, buffed (max hp) and snared by the GM, and starts a 12 s cast at the GM;
# #zonestate verify passes while it fights; the state is saved, the zone booted fresh, the state loaded back in place:
# the NPC is engaged on the GM again (found by character id: another entity id and uid), with the same buffs and their
# caster, its max hp still raised by the buff, its cast still running and then finishing; the buffs, hate, ai and npcs
# sections equal the file's. Run on the Docker host of the test server with world and zones built from the S5-4 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_ai.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, spells_new). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE, BUFF, DEBUFF  the quest NPC's type, a max-hp buff and a snare (default: the lowest-level NPC type spawned
#                in ZONE, the lowest spell ids of each kind; zs_ai_check.sql)
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 3 minutes):
#   0. zs_ai_check.sql: the quest store is on, ZONE has no player.lua; zs_ai_script.sql installs the test script
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_ai.quest: #zonestate combat idle twice, 4 s apart (the zone's NPCs at rest write no combat record, and
#      none changes by itself); setup (engaged, buffed, snared); #zonestate combat; verify mid-fight; size; the NPC starts a cast;
#      #zonestate combat; save zone_state/zs_ai_a; the zone is shut down
#   3. zs_ai_load.quest: no zs_ai NPC in the fresh zone; load; #zonestate combat equals the saved line (engaged, target,
#      hate list by name, feign memory, buffs with their casters, the cast and its target, max hp); the sections equal
#      the file's; verify passes; 14 s on the cast has finished
#   4. zs_ai_script_off.sql removes the test script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,22p' "$0"; exit 2; }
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
		sql zs_ai_script_off.sql >/dev/null ||
			echo "WARN: zs_ai_script_off.sql failed; remove $zone/player.lua (updated_by s5-4-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_ai lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_ai'
}
# The Nth "#zonestate combat" answer of a log (its combat lines, or its "no NPC matches" line).
combat() { # combat NAME N
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate combat idle/ { inrun = 0; next }
		/^zonestate (combat |no NPC matches)/ { if (!inrun) { run++; inrun = 1 } if (run == n) print; next }
		{ inrun = 0 }'
}
# A combat line without what moves on its own in a fight: hp (regen; max hp is kept) and the AI record's size.
steady() { sed -E 's/ hp [0-9-]+\/([0-9]+)/ maxhp \1/; s/ ai [0-9]+ bytes//'; }

# 0. the test script
line=$(sql zs_ai_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
buff=${BUFF:-$(printf '%s' "$line" | cut -f4)} debuff=${DEBUFF:-$(printf '%s' "$line" | cut -f5)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $buff in ''|NULL|*[!0-9]*) failed "no max-hp buff found (set BUFF)"; exit 1 ;; esac
case $debuff in ''|NULL|*[!0-9]*) failed "no snare found (set DEBUFF)"; exit 1 ;; esac
info "quest NPC type $type, buff $buff, debuff $debuff"
sed -e "s/@TYPE@/$type/g" -e "s/@BUFF@/$buff/g" -e "s/@DEBUFF@/$debuff/g" "$here/zs_ai_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/zs_ai_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1-2. rules on; the fight, the state saved
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_ai.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
# NPCs at rest (rule 4): no record, and nothing that changes between two looks (S5-19's deltas would resend it).
idle=$(chat save | grep '^zonestate combat idle: ' | tail -1)
if [ -z "$idle" ]; then
	failed "no #zonestate combat idle answer"
else
	info "${idle#zonestate }"
	rest=$(printf '%s\n' "$idle" | sed -nE 's/.* ([0-9]+) at rest, .*/\1/p')
	writing=$(printf '%s\n' "$idle" | sed -nE 's/.* ([0-9]+) at rest write a record.*/\1/p')
	changed=$(printf '%s\n' "$idle" | sed -nE 's/.* ([0-9]+) of ([0-9]+) at rest both times changed.*/\1/p')
	[ "${rest:-0}" -gt 0 ] || info "no NPC at rest in $zone: the idle checks prove nothing here"
	[ "$writing" = 0 ] && pass "NPCs at rest write no buffs, hate or ai record" || {
		failed "$writing NPC(s) at rest write a combat record (rule 4: an idle NPC writes none)"
		chat save | grep '^zonestate combat idle writes: ' | tail -5 | sed 's/^/  /'
	}
	[ "$changed" = 0 ] && pass "the combat records of NPCs at rest do not change between two looks 4 s apart" ||
		failed "$changed NPC(s) at rest changed their combat records by themselves within 4 s"
fi
chat save | grep -q '^zs_ai setup done: .* engaged true .* buff true debuff true' &&
	pass "setup: the NPC is engaged, buffed and snared" || failed "setup (engaged, buff and debuff on the NPC)"
first=$(combat save 1)
printf '%s\n' "$first" | grep -q " engaged yes target $char hate \[$char:hate\]" &&
	pass "before the save, the NPC is engaged on $char" || failed "before the save, the NPC should be engaged on $char: $first"
printf '%s\n' "$first" | grep -q "buffs \[.*$buff:$char.*\]" && printf '%s\n' "$first" | grep -q "$debuff:$char" &&
	pass "before the save, the NPC has the buff and the debuff, cast by $char" || failed "buffs before the save: $first"
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes mid-fight, with its load in place" ||
	failed "verify mid-fight (with AllowLoadCommand its load-in-place half must run and match)"
chat save | grep '^zonestate size' | grep -Ei 'buffs|hate|ai' | sed 's/^/INFO size: /'
saved=$(combat save 2)
printf '%s\n' "$saved" | grep -q " casting $debuff on $char " && pass "at the save, the NPC is casting $debuff at $char" ||
	info "at the save, no cast in progress was seen (the cast check after the load is skipped): $saved"
docker exec "$container" test -s /server/zone_state/zs_ai_a &&
	pass "zone_state/zs_ai_a exists in $container" || failed "zone_state/zs_ai_a is not in $container:/server"

# 3. the fresh zone loads the file
sed -e "s/@ZONE@/$zone/g" "$here/zs_ai_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
combat load 1 | grep -q '^zonestate no NPC matches var zs_ai' && pass "the fresh zone has no zs_ai NPC before the load" ||
	failed "the fresh zone should have no zs_ai NPC before the load"
loaded=$(combat load 2)
if [ -n "$loaded" ] && [ "$(printf '%s\n' "$loaded" | steady)" = "$(printf '%s\n' "$saved" | steady)" ]; then
	pass "after the load, the NPC's combat line equals the saved one (engaged on $char, hate list, buffs and casters," \
		"the cast and its target, max hp)"
else
	failed "after the load, the NPC's combat line differs from the saved one"
	diff <(printf '%s\n' "$saved" | steady) <(printf '%s\n' "$loaded" | steady) | sed 's/^/  /'
fi
over=$(printf '%s\n' "$loaded" | grep -o 'hp [0-9-]*/[0-9]*' | awk '{ split($2, v, "/"); if (v[1] + 0 > v[2] + 0) print }')
[ -z "$over" ] && pass "after the load, the NPC's hp is within its (buffed) max hp" || failed "hp above max hp: $over"
for s in buffs hate ai npcs content; do
	l=$(chat load | grep "^zonestate load: section $s:")
	case $l in
		*": equal"*) pass "after the load, section $s equals the file" ;;
		'') info "section $s: not in the state" ;;
		*)
			# The GM came back with another entity id and uid (a fresh uid era): every reference to it (a buff's
			# caster, the hate entry, the target, the cast's target) differs in those two fields and keeps its
			# character id; an NPC's entity id held here by a player (S5-3) is noted by the load. Accepted when the load
			# lists only such fields (its "zonestate load:   <section>[uid] <field>: a -> b" lines), and the
			# timer.remaining_ms and age_ms of a few ms the save after the load can see.
			others=$(chat load | grep "^zonestate load:   $s\[" |
				grep -Evc '(entity_id|[._]uid|age_ms|remaining_ms): ')
			if [ "$others" = 0 ]; then
				pass "after the load, section $s equals the file but for the GM's new entity id and uid (found by character id)"
			else
				failed "after the load, section $s differs: $l"
			fi
			;;
	esac
done
chat load | grep '^zonestate load: note: ' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"
if printf '%s\n' "$saved" | grep -q " casting $debuff on $char "; then
	later=$(combat load 3)
	printf '%s\n' "$later" | grep -q ' casting 0 on ' && pass "the cast carried across the restart has finished" ||
		failed "the carried cast should have finished 14 s after the load: $later"
fi

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
