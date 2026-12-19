#!/usr/bin/env bash
# Zone state, slice S5-12 live check of the restore (docs/server/zone-state.md 10.1, 16.12; step5-plan.md S5-12):
# NPCs that died after a copy are made dead again by "#zonestate load <file> effects" (what a takeover does, S5-20):
# the NPC is gone, its corpse is made where it died with the loot, coin and looters it had and its timers running on
# from the death (also for an NPC that is not in the copy), and its spawn2 waits its respawn time. Run on the Docker
# host of the test server with world and zones built from the S5-12 branch (custom migration hs_zone_effects applied).
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_effects_death.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (#zonestate save/load/corpses/effects, #rules setdb, #reload)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, items). Never printed
#   ZONE         the zone under test (default qeynos2): spawn points and no player.lua of its own
#   NPC_TYPE, ITEM  the quest NPC's type and its loot item (default: picked by zs_corpse_check.sql)
#   FINAL_RULES  on (default) or off: the two ZoneState rules at the end (step5-plan.md 1.7 has them on)
#
# Steps (about a minute):
#   0. zs_corpse_check.sql: the quest store is on, ZONE has no player.lua; zs_effects_death_script.sql installs the
#      test script; zs_zone_rules.quest: ZoneState:AllowLoadCommand on
#   1. zs_effects_death.quest: A (quest NPC, item and 4p3g2s1c) and B (a spawn2 NPC) up; save; A moved and killed, B
#      killed, C (not in the copy, item and 1p) spawned and killed; #zonestate corpses; load the save with effects;
#      #zonestate corpses; which NPCs are up
#   2. checks: three kind 4 rows; A's and C's corpses before the load have the item, their coin and CHAR as looter; the
#      NPC corpse lines after the load equal those before (but for the entity id and name and the timers) and the
#      decay times run on (not reset); the load's notes: A and B removed, C not in the copy, three corpses made where
#      they died; B's spawn2 waits its respawn time; no quest NPC of the type is up, B's spawn2 has no NPC
#   3. zs_effects_death_script_off.sql removes the test script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,15p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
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
		sql zs_effects_death_script_off.sql >/dev/null ||
			echo "WARN: zs_effects_death_script_off.sql failed; remove $zone/player.lua (updated_by s5-12-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { sed -n 's/^  chat: //p' "$work/$1.log"; }
# The Nth "#zonestate corpses npc" answer: its NPC corpse lines.
corpses() { # corpses NAME N
	chat "$1" | awk -v n="$2" '
		/^zonestate corpses npc / { run++; inrun = 1; next }
		/^zonestate corpse npc / { if (inrun && run == n) print; next }
		{ inrun = 0 }'
}
# A corpse line without what a load may change: the entity id and the name made from it, and the running timers.
steady() { sed -E 's/^zonestate corpse npc [0-9]+ [^ ]+ /zonestate corpse npc /; s/ decay ([0-9]+s|off)//; s/ unlock ([0-9]+s|off)//'; }
field() { sed -nE "s/.* $1 ([^ ]+).*/\1/p"; }
secs() { sed 's/s$//'; }

# 0. the test script, the rules
line=$(sql zs_corpse_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
item=${ITEM:-$(printf '%s' "$line" | cut -f4)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $item in ''|NULL|*[!0-9]*) failed "no item found (set ITEM)"; exit 1 ;; esac
info "quest NPC type $type, item $item"
sed -e "s/@TYPE@/$type/g" -e "s/@ITEM@/$item/g" "$here/zs_effects_death_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/zs_effects_death_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"
rules true false

# 1. the deaths after the save, the load with effects
sed -e "s/@ZONE@/$zone/g" "$here/zs_effects_death.quest" >"$work/death.quest"
play death "$work/death.quest"
chat death | grep -E '^zs_death|^zonestate (load|effects|effect )' | sed 's/^/  /'
setup=$(chat death | grep '^zs_death setup done: ' | tail -1)
charid=$(printf '%s\n' "$setup" | field char)
spawn=$(printf '%s\n' "$setup" | field spawn2)
[ -n "$charid" ] && [ -n "$spawn" ] && pass "setup: $setup" || { failed "setup: ${setup:-no answer}"; exit 1; }

# 2. the checks
k4=$(chat death | grep -c '^zonestate effect [0-9]* seq [0-9]* npc_died ')
[ "$k4" -ge 3 ] && pass "$k4 kind 4 (npc_died) rows after the save (A, B and C)" || failed "$k4 kind 4 rows (want 3 or more)"
before=$(corpses death 1)
after=$(corpses death 2)
for coin in 4p3g2s1c 1p0g0s0c; do
	who=$([ "$coin" = 4p3g2s1c ] && echo A || echo C)
	b=$(printf '%s\n' "$before" | grep " type $type .* loot \[[^]]*${item}x1[^]]*\] coin $coin ")
	a=$(printf '%s\n' "$after" | grep " type $type .* loot \[[^]]*${item}x1[^]]*\] coin $coin ")
	if [ "$(printf '%s\n' "$b" | grep -c .)" = 1 ] && printf '%s\n' "$b" | grep -q " looters \[$charid\] "; then
		pass "before the load, $who's corpse has item $item, $coin and $char ($charid) as its only looter"
	else
		failed "before the load, $who's corpse: ${b:-none}"
	fi
	if [ -n "$a" ] && [ "$(printf '%s\n' "$a" | steady)" = "$(printf '%s\n' "$b" | steady)" ]; then
		pass "after the load, $who's corpse equals the one before (uid, NPC uid, type, place, loot, coin, looters)"
	else
		failed "after the load, $who's corpse differs"
		diff <(printf '%s\n' "$b" | steady) <(printf '%s\n' "$a" | steady) | sed 's/^/  /'
	fi
	d0=$(printf '%s\n' "$b" | field decay | secs) d1=$(printf '%s\n' "$a" | field decay | secs)
	if [ -n "$d0" ] && [ -n "$d1" ] && [ "$d1" -le "$d0" ] && [ "$d1" -ge $((d0 - 60)) ]; then
		pass "$who's decay time runs on from the death: ${d0}s before the load, ${d1}s after"
	else
		failed "$who's decay time: ${d0:-?}s before the load, ${d1:-?}s after (want kept, not reset)"
	fi
done
if [ "$(printf '%s\n' "$before" | steady | sort)" = "$(printf '%s\n' "$after" | steady | sort)" ]; then
	pass "after the load, every NPC corpse line equals one before ($(printf '%s\n' "$after" | grep -c .) corpse(s), B's too)"
else
	failed "after the load, the NPC corpses differ from those before"
	diff <(printf '%s\n' "$before" | steady | sort) <(printf '%s\n' "$after" | steady | sort) | sed 's/^/  /'
fi
notes=$(chat death | grep '^zonestate load: effects: ')
n_removed=$(printf '%s\n' "$notes" | grep -c 'died after the copy: removed, corpse uid .* where it died')
n_absent=$(printf '%s\n' "$notes" | grep -c 'died after the copy: not in the copy, corpse uid .* where it died')
[ "$n_removed" -ge 2 ] && pass "the load removed A and B and made their corpses where they died" ||
	failed "the load's notes: $n_removed NPC(s) removed with a corpse made where it died (want 2)"
[ "$n_absent" -ge 1 ] && pass "C, not in the copy, got its corpse from the row (look and place)" ||
	failed "the load's notes: no corpse made for an NPC not in the copy"
wait_s=$(printf '%s\n' "$notes" | sed -nE "s/.*spawn2 $spawn waits ([0-9]+) s .*/\1/p" | tail -1)
[ -n "$wait_s" ] && [ "$wait_s" -gt 0 ] && pass "B's spawn2 $spawn waits ${wait_s} s (respawn_times), not 1 ms" ||
	failed "B's spawn2 $spawn: no wait in the load's notes (${wait_s:-none})"
alive=$(chat death | grep '^zs_death alive: ' | tail -1)
[ "$(printf '%s\n' "$alive" | field quest)" = 0 ] && pass "no quest NPC of type $type is up after the load (A dead again)" ||
	failed "quest NPCs up after the load: $alive"
[ "$(printf '%s\n' "$alive" | field npcs)" = 0 ] && pass "B's spawn2 has no NPC after the load" ||
	info "B's spawn2 has an NPC after the load (a respawn time shorter than the test?): $alive"
printf '%s\n' "$notes" | grep -v 'died after the copy\|waits' | sed 's/^/INFO /'

# 3. rules as asked
if [ "$final" = off ]; then rules false false; info "ZoneState rules left off"; else info "ZoneState rules left on (test server)"; fi
exit $fail
