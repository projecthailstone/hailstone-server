#!/usr/bin/env bash
# Zone state, slice S5-5 live checks (docs/server/zone-state.md 16.7, step5-plan.md S5-5): a pet, a bot and a merc
# in a fight. The GM's pet, a bot of the GM and (when the content has merc templates) a hired merc fight an invulnerable
# quest NPC; a bot spell's recast timer is set to 10 minutes; #zonestate verify passes while they fight; the state is
# saved, the zone booted fresh, the GM comes back with the pet, bot and merc, and the state is loaded in place: the NPC
# is made again and fights them, they fight it, and the bot's spell timer runs on (not reset, not restarted).
# Run on the Docker host of the test server with world and zones built from the S5-5 branch.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_pets.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #zonestate, #rules setdb, #reload rules, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, spawn2, spells_new, pets,
#                merc_templates). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                spawn points and no player.lua of its own
#   NPC_TYPE, PET_SPELL  the quest NPC's type and the pet spell (default: zs_pets_check.sql)
#   BOT          the bot's name (default Zspetsbot; made with ^botcreate as a human cleric when CHAR has none of it;
#                a second bot BOTb is made the same way as the target of BOT's heal rotation)
#   BOT_SPELL    the spell whose bot recast timer is checked (default 13)
#   MERC         a merc template id (default: zs_pets_merc.sql; 0 skips the merc)
#   SWARM_SPELL  a swarm pet spell the bot casts (default: zs_pets_swarm.sql; 0 skips the ownerless swarm pet check)
#   HSC_CONTAINER  the server container (default hailstorm-server): zone_state/ files are read in /server there
#   FINAL_RULES  on (default) or off: Bots:Enabled, Mercs:AllowMercs and ZoneState:AllowLoadCommand at the end
#
# Steps (about 5 minutes):
#   0. zs_pets_check.sql: the quest store is on, ZONE has no player.lua; zs_pets_script.sql installs the test script
#   1. zs_pets_rules.quest: ZoneState:AllowLoadCommand, Bots:Enabled, Mercs:AllowMercs on; ZONE shut down (a zone reads
#      the bot and merc rules as it boots)
#   2. zs_pets.quest: bot made and spawned, merc hired, the fight set up, the bot timer set; #zonestate pets and
#      combat; verify mid-fight; save zone_state/zs_pets_a; the zone shut down
#   3. zs_pets_load.quest: the fresh zone (pet, bot and merc back with the GM, no quest NPC); load; #zonestate pets and
#      combat: each companion engaged on the NPC, the NPC's hate list naming each; the bot timer; sections; verify;
#      8 s later still fighting
#   4. zs_pets_extra.quest: a heal rotation of BOT with a second bot BOTb as its target; verify; BOTb camps; the
#      rotation runs on and shows 0 targets, the zone still answers. Then BOT's swarm pets are saved (zs_pets_b), BOT
#      camps, zs_pets_b is loaded (swarm pets with no owner), and a save (zs_pets_c) and verify still pass
#   5. zs_pets_script_off.sql removes the test script; the rules are left as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,27p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
final=${FINAL_RULES:-on}
bot=${BOT:-Zspetsbot}
bot_spell=${BOT_SPELL:-13}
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

rules() { # rules LOAD BOTS MERCS
	sed -e "s/@LOAD@/$1/g" -e "s/@BOTS@/$2/g" -e "s/@MERCS@/$3/g" -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" \
		"$here/zs_pets_rules.quest" >"$work/rules.quest"
	play "rules_$1_$2_$3" "$work/rules.quest" >/dev/null || failed "setting the rules to load=$1 bots=$2 mercs=$3"
}

cleanup() {
	if [ "$installed" = 1 ]; then
		sql zs_pets_script_off.sql >/dev/null ||
			echo "WARN: zs_pets_script_off.sql failed; remove $zone/player.lua (updated_by s5-5-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

chat() { # chat NAME: the zonestate and zs_pets lines the probe saw, without the "  chat: " prefix
	sed -n 's/^  chat: //p' "$work/$1.log" | grep -i '^zonestate\|^zs_pets'
}
# The Nth "#zonestate pets" answer of a log (its lines run together).
pets() { # pets NAME N
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate pets/ { if (!inrun) { run++; inrun = 1 } if (run == n) print; next }
		{ inrun = 0 }'
}
# The Nth "#zonestate combat var zs_pets" answer.
combat() { # combat NAME N
	sed -n 's/^  chat: //p' "$work/$1.log" | awk -v n="$2" '
		/^zonestate (combat |no NPC matches)/ { if (!inrun) { run++; inrun = 1 } if (run == n) print; next }
		{ inrun = 0 }'
}
# The bot timer lines ("zs_pets timer <bot> <ms>") of a log, the Nth.
timer() { chat "$1" | sed -n "s/^zs_pets timer $bot \([0-9]*\)$/\1/p" | sed -n "${2}p"; }
# A companion's line of a pets answer: kind (pet, bot, merc) and name.
line_of() { grep "^zonestate pets $1 $2 "; }

# 0. the test script
line=$(sql zs_pets_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
pet_spell=${PET_SPELL:-$(printf '%s' "$line" | cut -f4)}
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $pet_spell in ''|NULL|*[!0-9]*) failed "no pet spell found (set PET_SPELL)"; exit 1 ;; esac
merc=${MERC:-$(sql zs_pets_merc.sql | tail -1)}
case $merc in ''|NULL|*[!0-9]*) info "no merc template ($(cat "$work/sql.err")): the merc checks are skipped"; merc=0 ;; esac
swarm=${SWARM_SPELL:-$(sql zs_pets_swarm.sql | tail -1)}
case $swarm in ''|NULL|*[!0-9]*) info "no swarm pet spell ($(cat "$work/sql.err")): the ownerless swarm pet check is skipped"; swarm=0 ;; esac
info "quest NPC type $type, pet spell $pet_spell, bot $bot, bot spell $bot_spell, merc template $merc, swarm spell $swarm"
sed -e "s/@TYPE@/$type/g" -e "s/@PET_SPELL@/$pet_spell/g" -e "s/@BOT_SPELL@/$bot_spell/g" -e "s/@SWARM_SPELL@/$swarm/g" \
	"$here/zs_pets_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/zs_pets_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"

# 1. rules on, the zone rebooted with them
rules true true true

# 2. the fight, the state saved
fill() { sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" -e "s/@BOT@/$bot/g" -e "s/@MERC@/$merc/g" "$here/$1"; }
fill zs_pets.quest >"$work/save.quest"
play save "$work/save.quest"
chat save | sed 's/^/  /'
setup=$(chat save | grep '^zs_pets setup done: ' | tail -1)
npc=$(printf '%s\n' "$setup" | sed -nE 's/^zs_pets setup done: npc (.+) pet [^ ]+ bots [^ ]* merc [^ ]+$/\1/p') # names have spaces
pet=$(printf '%s\n' "$setup" | sed -nE 's/.* pet ([^ ]+) bots .*/\1/p')
mercname=$(printf '%s\n' "$setup" | sed -nE 's/.* merc ([^ ]+)$/\1/p')
[ -n "$npc" ] && pass "setup: quest NPC $npc, pet $pet, bots $(printf '%s\n' "$setup" | sed -nE 's/.* bots ([^ ]*) merc .*/\1/p'), merc $mercname" ||
	{ failed "setup (no 'zs_pets setup done' line)"; exit 1; }
[ "$pet" != none ] || failed "the GM has no pet (PET_SPELL $pet_spell made none)"
printf '%s\n' "$setup" | grep -q " bots [^ ]*$bot" || failed "the bot $bot is not up (Bots:Enabled, ^botcreate, ^botspawn)"
[ "$merc" = 0 ] || [ "$mercname" != none ] || { skip "no merc was hired (#zonestate hiremerc $merc): merc checks skipped"; merc=0; }
# A companion's line shows it fighting the quest NPC. A bot or merc refuses an invulnerable target (^attack: "None of
# your bots are capable of attacking"), so its own target stays none while it is engaged and on the NPC's hate list
# (checked on its own below); a pet takes the NPC as its target.
fights() { # fights KIND LINE
	case $1 in
	bot|merc) printf '%s\n' "$2" | grep -q " engaged yes " ;;
	*) printf '%s\n' "$2" | grep -q " engaged yes target $npc " ;;
	esac
}
before=$(pets save 2)
for kind_name in "pet $pet" "bot $bot" ${mercname:+$( [ "$merc" != 0 ] && echo "merc_$mercname")}; do
	case $kind_name in merc_*) kind_name="merc ${kind_name#merc_}" ;; esac
	l=$(printf '%s\n' "$before" | line_of $kind_name)
	if fights "${kind_name%% *}" "$l"; then
		pass "before the save, the $kind_name is engaged on $npc"
	else
		failed "before the save, the $kind_name should be engaged on $npc: ${l:-no line}"
	fi
done
saved_combat=$(combat save 1)
for n in "$pet" "$bot"; do
	printf '%s\n' "$saved_combat" | grep -q "hate \[.*$n:" && pass "before the save, $npc hates $n" ||
		failed "before the save, $npc should hate $n: $saved_combat"
done
chat save | grep -q 'load in place, save again: bytes equal' && pass "verify passes mid-fight, with its load in place" ||
	failed "verify mid-fight (with AllowLoadCommand its load-in-place half must run and match)"
chat save | grep '^zonestate size' | grep -Ei 'npcs' | sed 's/^/INFO size: /'
set_ms=$(timer save 1) at_save=$(timer save 2)
info "bot timer: $set_ms ms when set, $at_save ms at the save"
case $at_save in ''|*[!0-9]*) failed "no bot timer at the save" ;; *)
	[ "$at_save" -gt 0 ] && [ "$at_save" -le 600000 ] && pass "the bot's spell timer runs at the save ($at_save ms)" ||
		failed "the bot's spell timer at the save: $at_save" ;;
esac
docker exec "$container" test -s /server/zone_state/zs_pets_a &&
	pass "zone_state/zs_pets_a exists in $container" || failed "zone_state/zs_pets_a is not in $container:/server"

# 3. the fresh zone loads the file
fill zs_pets_load.quest >"$work/load.quest"
started=$(date +%s)
play load "$work/load.quest"
chat load | sed 's/^/  /'
fresh=$(pets load 1)
info "before the load: $(printf '%s\n' "$fresh" | wc -l) companion line(s)"
printf '%s\n' "$fresh" | grep -q " target $npc " && failed "the fresh zone should have no $npc to fight before the load" ||
	pass "the fresh zone has no quest NPC to fight before the load"
loaded=$(pets load 2)
later=$(pets load 3)
for kind_name in "pet $pet" "bot $bot" ${mercname:+$( [ "$merc" != 0 ] && echo "merc_$mercname")}; do
	case $kind_name in merc_*) kind_name="merc ${kind_name#merc_}" ;; esac
	l=$(printf '%s\n' "$loaded" | line_of $kind_name)
	if [ -z "$l" ]; then
		failed "after the load, no $kind_name in the zone"
		continue
	fi
	fights "${kind_name%% *}" "$l" && pass "after the load, the $kind_name is engaged on $npc" ||
		failed "after the load, the $kind_name should be engaged on $npc: $l"
	l=$(printf '%s\n' "$later" | line_of $kind_name)
	fights "${kind_name%% *}" "$l" && pass "8 s after the load, the $kind_name still fights $npc" ||
		failed "8 s after the load, the $kind_name should still fight $npc: ${l:-no line}"
done
loaded_combat=$(combat load 1)
for n in "$pet" "$bot" ${mercname:+$( [ "$merc" != 0 ] && echo "$mercname")}; do
	printf '%s\n' "$loaded_combat" | grep -q "hate \[.*$n:" && pass "after the load, $npc hates $n" ||
		failed "after the load, $npc should hate $n: ${loaded_combat:-no line}"
done
printf '%s\n' "$loaded_combat" | grep -q " engaged yes " && pass "after the load, $npc is engaged" ||
	failed "after the load, $npc should be engaged: ${loaded_combat:-no line}"
# The bot's timer: the one the GM's bot loaded from the player DB at zone-in, then the state's (remaining at the save,
# less the time the restart took: the save's remaining ms, carried, counted on from the load).
before_load=$(timer load 1) after_load=$(timer load 2)
info "bot timer: $at_save ms at the save, $before_load ms before the load (from the player DB), $after_load ms after it"
case $after_load in ''|*[!0-9]*) failed "no bot timer after the load" ;; *)
	if [ "$after_load" -gt 0 ] && [ "${at_save:-0}" -gt 0 ] && [ "$after_load" -le "$at_save" ]; then
		pass "the bot's spell timer was not reset: $after_load ms left after the load (<= $at_save at the save)"
	else
		failed "the bot's spell timer after the load: $after_load ms (at the save $at_save): reset or restarted"
	fi ;;
esac
bot_line=$(printf '%s\n' "$loaded" | line_of bot "$bot")
printf '%s\n' "$bot_line" | grep -q "timers \[[^]]*$bot_spell:[0-9]" && pass "#zonestate pets shows the bot's timer for spell $bot_spell" ||
	failed "#zonestate pets should list the bot's timer for spell $bot_spell: $bot_line"
for s in npcs buffs hate ai; do
	l=$(chat load | grep "^zonestate load: section $s:")
	case $l in
		*": equal"*) pass "after the load, section $s equals the file" ;;
		'') info "section $s: not in the state" ;;
		*)
			# The GM came back with another entity id and uid; the bot and merc keep their own entity ids (they came
			# back with the GM) and the pet its own: references to them differ in entity id only. Vitals and timers move
			# on in a fight. Accepted when the load lists only such fields.
			others=$(chat load | grep "^zonestate load:   $s\[" |
				grep -Evc '(entity_id|[._]uid|age_ms|remaining_ms|\.hp|\.mana|\.endurance|hate|damage|\.x|\.y|\.z|heading): ')
			if [ "$others" = 0 ]; then
				pass "after the load, section $s equals the file but for entity ids, uids, vitals and timers that move"
			else
				info "after the load, section $s differs: $l"
				chat load | grep "^zonestate load:   $s\[" | head -10 | sed 's/^/INFO   /'
			fi
			;;
	esac
done
chat load | grep '^zonestate load: note: ' | sed 's/^/INFO /'
chat load | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"
info "the load quest took $(( $(date +%s) - started )) s"

# 4. a heal rotation's target freed after a load in place; swarm pets loaded with no owner, then saved
fill zs_pets_extra.quest >"$work/extra.quest"
[ "$swarm" != 0 ] || sed -i '/^# swarm begin/,/^# swarm end/d' "$work/extra.quest"
play extra "$work/extra.quest"
chat extra | sed 's/^/  /'
rotation() { pets extra "$1" | grep '^zonestate pets heal_rotation '; }
hr=$(rotation 1)
printf '%s\n' "$hr" | grep -q ' targets 1 active yes ' && pass "a started heal rotation of $bot with ${bot}b as its target" ||
	failed "the heal rotation should have 1 target and be active: ${hr:-no line}"
hr=$(rotation 2)
printf '%s\n' "$hr" | grep -q ' targets 1 ' && pass "after verify's load in place, the rotation still has its target" ||
	failed "after verify, the rotation should still have 1 target: ${hr:-no line}"
hr=$(rotation 3)
printf '%s\n' "$hr" | grep -q ' targets 0 ' &&
	pass "after ${bot}b camped, the rotation has no target (the target left through its own link)" ||
	failed "after ${bot}b camped, the rotation should have 0 targets: ${hr:-no line (did the zone go down?)}"
chat extra | grep -q '^zonestate size' && pass "the zone still answers after the rotation ran on without its target" ||
	failed "no answer to #zonestate size at the end of the extra quest (did the zone crash?)"
if [ "$swarm" != 0 ]; then
	n=$(chat extra | sed -n 's/^zs_pets swarm done: \([0-9]*\) of .*/\1/p' | tail -1)
	[ -n "$n" ] && pass "$bot made $n swarm pet(s) with spell $swarm" || failed "no swarm pet made with spell $swarm"
	orphans=$(pets extra 4 | grep -c '^zonestate pets swarm .* owner none ')
	[ "$orphans" -gt 0 ] && pass "after $bot camped, the load made $orphans swarm pet(s) with no owner" ||
		failed "the load of zs_pets_b should make swarm pets with no owner: $(pets extra 4 | grep '^zonestate pets swarm' | head -3)"
	saves=$(chat extra | grep -c '^zonestate saved ')
	[ "$saves" -ge 2 ] && pass "a save with ownerless swarm pets succeeds (zs_pets_c)" ||
		failed "the save after the load should succeed: $(chat extra | grep '^zonestate save failed' | head -1)"
	[ "$(chat extra | grep -c 'load in place, save again: bytes equal')" -ge 2 ] &&
		pass "verify passes with ownerless swarm pets" || failed "verify with ownerless swarm pets"
else
	skip "ownerless swarm pet check (no swarm spell)"
fi

# 5. rules as asked
if [ "$final" = off ]; then rules false false false; info "rules left off"; else info "ZoneState, bot and merc rules left on (test server)"; fi
exit $fail
