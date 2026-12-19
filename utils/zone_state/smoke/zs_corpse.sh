#!/usr/bin/env bash
# Zone state, slice S5-6 live checks (docs/server/zone-state.md 16.7, step5-plan.md S5-6): corpses, auras and
# beacons. A quest NPC with loot and coin is killed by the GM (an NPC corpse, with a variable, the GM as a looter,
# locked), the GM makes an aura and casts a rain spell (a beacon); #zonestate verify passes; the state is saved, the
# zone booted fresh, the state loaded back in place: the corpse is back with its loot, coin, looters, lock, variable,
# the uid of the NPC that died and its decay time; the GM's aura (made again as it zoned in) is paired with the saved
# one and keeps its owner, spell and remaining time; the beacon comes back with its caster when it was still up; the
# corpses and traps sections equal the file's. Run on the Docker host of the test server with world and zones built
# from the S5-6 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_corpse.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, items, auras, spells_new).
#                Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE, ITEM, AURA, RAIN  the quest NPC's type, its loot item, an aura spell and a rain spell (default: picked by
#                zs_corpse_check.sql; with no aura row or rain spell those checks are skipped)
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about 2 minutes):
#   0. zs_corpse_check.sql: the quest store is on, ZONE has no player.lua; zs_corpse_script.sql installs the test script
#   1. zs_zone_rules.quest: both rules on (verify runs its load-in-place half)
#   2. zs_corpse.quest: setup (the corpse, the aura); #zonestate corpses; verify; size; the rain (a beacon);
#      #zonestate corpses; save zone_state/zs_corpse_a; the zone is shut down
#   3. zs_corpse_load.quest: no quest corpse in the fresh zone; load; #zonestate corpses: the corpse line equals the
#      saved one (but for its entity id and the time gone by), the aura and the beacon kept; the sections equal the
#      file's; verify passes
#   4. zs_corpse_script_off.sql removes the test script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '11,25p' "$0"; exit 2; }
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
		sql zs_corpse_script_off.sql >/dev/null ||
			echo "WARN: zs_corpse_script_off.sql failed; remove $zone/player.lua (updated_by s5-6-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_corpse lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_corpse'
}
# The Nth "#zonestate corpses" answer of a log: its count line and the corpse, beacon, aura and encounter lines after it.
corpses() { # corpses NAME N
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate corpses npc / { run++; inrun = 1; if (run == n) print; next }
		/^zonestate (corpse|beacon|aura|encounter) / { if (inrun && run == n) print; next }
		{ inrun = 0 }'
}
# The quest corpse's line (its variable) without what may change across the load: the entity id (and the name made
# from it) and the timers, which run on.
quest_corpse() { grep ' vars \[zs_corpse=a\]'; }
corpse_steady() { sed -E 's/^zonestate corpse npc [0-9]+ [^ ]+ /zonestate corpse npc /; s/ decay [0-9]+s//; s/ unlock ([0-9]+s|off)//'; }
field() { sed -nE "s/.* $1 ([^ ]+).*/\1/p"; } # field NAME: the word after " NAME "
secs() { sed 's/s$//'; }

# 0. the test script
line=$(sql zs_corpse_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
item=${ITEM:-$(printf '%s' "$line" | cut -f4)}
aura=${AURA:-$(printf '%s' "$line" | cut -f5)} rain=${RAIN:-$(printf '%s' "$line" | cut -f6)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $item in ''|NULL|*[!0-9]*) failed "no item found (set ITEM)"; exit 1 ;; esac
case $aura in ''|NULL|*[!0-9]*) info "no aura spell with an auras row (set AURA): the aura checks are skipped"; aura=0 ;; esac
case $rain in ''|NULL|*[!0-9]*) info "no rain spell (set RAIN): the beacon checks are skipped"; rain=0 ;; esac
info "quest NPC type $type, item $item, aura spell $aura, rain spell $rain"
sed -e "s/@TYPE@/$type/g" -e "s/@ITEM@/$item/g" -e "s/@AURA@/$aura/g" -e "s/@RAIN@/$rain/g" \
	"$here/zs_corpse_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/zs_corpse_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1-2. rules on; the corpse, the aura, the beacon; the state saved
rules true false
sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" "$here/zs_corpse.quest" >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
chat save | grep -q '^zs_corpse setup done: .* items [1-9][0-9]* coin 4p3g2s1c' &&
	pass "setup: the NPC died to the GM and left a corpse with the item and the coin" || failed "setup (the corpse)"
first=$(corpses save 1)
c1=$(printf '%s\n' "$first" | quest_corpse)
if [ -n "$c1" ]; then
	printf '%s\n' "$c1" | grep -q " type $type .* loot \[[^]]*${item}x1" && printf '%s\n' "$c1" | grep -q ' locked 1 ' &&
		pass "#zonestate corpses shows the quest corpse: type, loot, coin, locked, variable" ||
		failed "the quest corpse line: $c1"
	printf '%s\n' "$c1" | grep -Eq ' npc_uid [0-9a-fx]*[1-9a-f]' && pass "the corpse names the uid of the NPC that died" ||
		failed "the corpse should carry its NPC's uid: $c1"
else
	failed "#zonestate corpses shows no corpse with zs_corpse=a"
fi
if [ "$aura" != 0 ]; then
	printf '%s\n' "$first" | grep -q "^zonestate aura .* owner $char listed aura:[0-9]* aura_spell $aura " &&
		pass "the GM's aura is up and in its aura list" || failed "the GM's aura (spell $aura) is not up: $first"
fi
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes with a corpse and an aura" ||
	failed "verify (with AllowLoadCommand its load-in-place half must run and match)"
chat save | grep '^zonestate size' | grep -Ei 'corpses|traps' | sed 's/^/INFO size: /'
saved=$(corpses save 2)
cs=$(printf '%s\n' "$saved" | quest_corpse)
as=$(printf '%s\n' "$saved" | grep "^zonestate aura .* owner $char .* aura_spell $aura ")
bs=$(printf '%s\n' "$saved" | grep "^zonestate beacon .* spell $rain ")
[ "$rain" = 0 ] || { [ -n "$bs" ] && pass "at the save, the rain spell's beacon is up: $bs" ||
	info "at the save, no beacon of spell $rain was seen (the beacon check after the load is skipped)"; }
docker exec "$container" test -s /server/zone_state/zs_corpse_a &&
	pass "zone_state/zs_corpse_a exists in $container" || failed "zone_state/zs_corpse_a is not in $container:/server"

# 3. the fresh zone loads the file
sed -e "s/@ZONE@/$zone/g" "$here/zs_corpse_load.quest" >"$work/load.quest"
play load "$work/load.quest"
chat load | sed 's/^/  /'
[ -z "$(corpses load 1 | quest_corpse)" ] && pass "the fresh zone has no quest corpse before the load" ||
	failed "the fresh zone should have no quest corpse before the load"
loaded=$(corpses load 2)
cl=$(printf '%s\n' "$loaded" | quest_corpse)
if [ -n "$cl" ] && [ "$(printf '%s\n' "$cl" | corpse_steady)" = "$(printf '%s\n' "$cs" | corpse_steady)" ]; then
	pass "after the load, the corpse line equals the saved one (uid, NPC uid, type, place, loot, coin, looters, lock," \
		"variable)"
else
	failed "after the load, the corpse line differs from the saved one"
	diff <(printf '%s\n' "$cs" | corpse_steady) <(printf '%s\n' "$cl" | corpse_steady) | sed 's/^/  /'
fi
d0=$(printf '%s\n' "$cs" | field decay | secs) d1=$(printf '%s\n' "$cl" | field decay | secs)
if [ -n "$d0" ] && [ -n "$d1" ] && [ "$d1" -le "$d0" ] && [ "$d1" -ge $((d0 - 60)) ]; then
	pass "the corpse's decay time is kept: ${d0}s at the save, ${d1}s after the load (not reset, not lost)"
else
	failed "the corpse's decay time: ${d0:-?}s at the save, ${d1:-?}s after the load"
fi
if [ "$aura" != 0 ] && [ -n "$as" ]; then
	al=$(printf '%s\n' "$loaded" | grep "^zonestate aura .* aura_spell $aura ")
	n=$(printf '%s\n' "$al" | grep -c .)
	[ "$n" = 1 ] && pass "after the load, one aura of spell $aura (the one made as the GM zoned in, paired with the saved one)" ||
		failed "after the load, $n auras of spell $aura (want 1): $al"
	printf '%s\n' "$al" | grep -Eq "owner $char listed aura:([0-9]+) " && [ "$(printf '%s\n' "$al" | sed -nE 's/^zonestate aura ([0-9]+) .*/\1/p')" = \
		"$(printf '%s\n' "$al" | sed -nE 's/.* listed aura:([0-9]+) .*/\1/p')" ] &&
		pass "the aura is the GM's, in its aura list under its own entity id" || failed "the aura's owner or list entry: $al"
	[ "$(printf '%s\n' "$al" | field uid)" = "$(printf '%s\n' "$as" | field uid)" ] &&
		pass "the aura took the saved uid" || failed "the aura's uid: saved $(printf '%s\n' "$as" | field uid), now $(printf '%s\n' "$al" | field uid)"
	r0=$(printf '%s\n' "$as" | field remove | secs) r1=$(printf '%s\n' "$al" | field remove | secs)
	case "$r0$r1" in
		*off*) [ "$r0" = "$r1" ] && pass "the aura's remove timer is off before and after" || failed "the aura's remove timer: $r0 -> $r1" ;;
		*) [ -n "$r1" ] && [ "$r1" -le "$r0" ] && [ "$r1" -ge $((r0 - 60)) ] &&
			pass "the aura's remaining time is the saved one: ${r0}s at the save, ${r1}s after the load" ||
			failed "the aura's remaining time: ${r0:-?}s at the save, ${r1:-?}s after the load" ;;
	esac
elif [ "$aura" != 0 ]; then
	skip "no aura at the save"
fi
if [ -n "${bs:-}" ]; then
	bl=$(printf '%s\n' "$loaded" | grep "^zonestate beacon .* spell $rain ")
	printf '%s\n' "$bl" | grep -q " caster $char " && pass "after the load, the beacon is back with the GM as its caster: $bl" ||
		info "after the load, no beacon of spell $rain with caster $char (it may have run out): ${bl:-none}"
fi
for s in corpses traps; do
	l=$(chat load | grep "^zonestate load: section $s:")
	case $l in
		*": equal"*) pass "after the load, section $s equals the file" ;;
		'') info "section $s: not in the state" ;;
		*)
			# The GM came back with another entity id and uid: a looter, the aura's owner, the beacon's caster and the
			# mobs the aura cast on differ in those two fields and keep the character id; timers move on by the few
			# seconds between the save after the load and its look.
			others=$(chat load | grep "^zonestate load:   $s\[" |
				grep -Evc '(entity_id|[._]uid|age_ms|remaining_ms): ')
			if [ "$others" = 0 ]; then
				pass "after the load, section $s equals the file but for the GM's new entity id and uid and running timers"
			else
				failed "after the load, section $s differs: $l"
			fi
			;;
	esac
done
chat load | grep '^zonestate load: note: ' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"

# 4. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
