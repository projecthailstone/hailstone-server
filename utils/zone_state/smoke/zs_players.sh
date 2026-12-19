#!/usr/bin/env bash
# Zone state, slice S5-16 live checks (docs/server/zone-state.md 16.14, step5-plan.md S5-16): players.
#   Round 1, two playprobe clients A and B: they group; A buffs itself and targets B; a trade of A and B is opened and
#   A accepts it; B has a pending rez offer. A saves the zone state and loads it in place: the group, A's buff and
#   target, the trade (both sides back to "trading": both must accept again) and B's rez offer are kept, verify passes,
#   and both clients' content feed still answers (FEED=1: a content version applied after the load reaches them).
#   Round 2, the owner away: A summons a pet and spawns a bot, saves (zs_players_b) and camps; B loads zs_players_b with
#   A away (A's record, pet and bot are held); A logs in again within the hold and its arrival makes its bot and updates
#   its pet from the held records (question 17.13).
#   Round 3, the owner played on elsewhere: A saves (zs_players_c) with its pet and bot and zones to OTHER; B loads
#   zs_players_c with A away (held); A zones back: a zone-in from another zone drops the hold (ZoneInDropsHold) and
#   its bot and pet stay as they came.
# Run on the Docker host of the test server with world and zones built from the S5-16 branch.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_players.sh HOST[:PORT] USER PASS CHAR USER2 PASS2 CHAR2
#
#   CHAR, CHAR2  A and B: GMs of status 255 on two accounts (the quests use #zone, #zonestate, #castspell, #rules)
#   ZONE, OTHER  the zone under test and a second zone (shuts ZONE down; round 3 zones there) (default qeynos2, qeynos)
#   BUFF         a self buff A casts with #castspell (default 278)
#   PET_SPELL    a summon-pet spell A casts (default 0: CONTENT_SQL's zs_pets_check.sql finds one; none: no pet check)
#   BOT          A's bot (default Averinden; made with ^botcreate as a human cleric when A has none of that name)
#   CONTENT_SQL  runs SQL on its stdin against the content database (only for PET_SPELL=0 and FEED=1). Never printed
#   FEED         1: before round 1 utils/content_feed/smoke/edit.sql is run on the content database, A applies it after
#                the load (#content apply) and both clients must get spell 3's new name; restore.sql and an apply put it
#                back at the end. 0 (default): only expect-content-version any after the load
#   FINAL_RULES  on (default) or off: ZoneState:AllowLoadCommand and Bots:Enabled at the end
#
# Steps (about 8 minutes):
#   1. zs_players_rules.quest: ZoneState:AllowLoadCommand and Bots:Enabled on; ZONE shut down
#   2. round 1: zs_players_a.quest and zs_players_b.quest together
#   3. round 2: zs_players_a2.quest (pet, bot, save, camp) with zs_players_b2.quest (load with A away, held, stays),
#      then zs_players_a3.quest (A back: the arrival)
#   4. round 3: zs_players_a4.quest (pet, bot, save, zone to OTHER and back) with zs_players_b3.quest (the load)
#   5. FEED=1: restore.sql, zs_players_feed_restore.quest; the rules as FINAL_RULES says
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 7 ] || { sed -n '15,26p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
feed_dir=$(cd "$here/../../content_feed/smoke" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
buff=${BUFF:-278}
bot=${BOT:-Averinden}
feed=${FEED:-0}
final=${FINAL_RULES:-on}
host=$1 ua=$2 pa=$3 ca=$4 ub=$5 pb=$6 cb=$7
work=$(mktemp -d)
logs=${ZS_LOGS:-/tmp}
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
skip() { echo "SKIP $*"; }
info() { echo "INFO $*"; }
trap 'cp "$work"/*.log "$logs"/ 2>/dev/null; rm -rf "$work"' EXIT

fill() { # fill FILE: the quest with its placeholders filled in, as $work/FILE
	sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" -e "s/@A@/$ca/g" -e "s/@B@/$cb/g" -e "s/@BUFF@/$buff/g" \
		-e "s/@PET_SPELL@/${pet_spell:-0}/g" -e "s/@BOT@/$bot/g" -e "s/@LOAD@/${load:-true}/g" -e "s/@BOTS@/${bots:-true}/g" \
		"$here/$1" >"$work/$1"
	[ "$feed" = 1 ] || sed -i '/^# feed begin/,/^# feed end/d' "$work/$1"
	echo "$work/$1"
}
start() { # start NAME USER PASS CHAR QUEST: runs a probe in the background; its pid in $pid
	timeout 300 stdbuf -oL "$probe" "$host" "$2" "$3" --char "$4" --seconds 240 --quest "$5" >"$work/$1.log" 2>&1 &
	pid=$!
}
finish() { # finish NAME PID: waits for the probe, PASS/FAIL on its summary
	local rc=0 summary
	wait "$2" || rc=$?
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		failed "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
	fi
}
play() { start "$1" "$2" "$3" "$4" "$5"; finish "$1" "$pid"; }
chat() { sed -n 's/^  chat: //p' "$work/$1.log"; }
# The Nth "#zonestate players" answer line for character NAME.
players_line() { chat "$1" | grep "^zonestate players $2 " | sed -n "${3}p"; }

sql_content() { sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }

# 0. the pet spell and the feed edit
pet_spell=${PET_SPELL:-0}
if [ "$pet_spell" = 0 ] && [ -n "${CONTENT_SQL:-}" ]; then
	pet_spell=$(sed -e "s/@ZONE@/$zone/g" "$here/zs_pets_check.sql" | sql_content | tail -1 | cut -f4)
	case $pet_spell in ''|NULL|*[!0-9]*) pet_spell=0 ;; esac
fi
[ "$pet_spell" != 0 ] && info "pet spell $pet_spell" || info "no pet spell (PET_SPELL or CONTENT_SQL): the pet checks are skipped"
if [ "$feed" = 1 ]; then
	[ -n "${CONTENT_SQL:-}" ] || { failed "FEED=1 needs CONTENT_SQL"; exit 1; }
	sql_content <"$feed_dir/edit.sql" && pass "content feed: edit.sql ran (applied after the load)" ||
		{ failed "edit.sql: $(cat "$work/sql.err")"; exit 1; }
fi

# 1. rules
load=true bots=true
play rules "$ua" "$pa" "$ca" "$(fill zs_players_rules.quest)"

# 2. round 1
start a "$ua" "$pa" "$ca" "$(fill zs_players_a.quest)"; pid_a=$pid
sleep 3
start b "$ub" "$pb" "$cb" "$(fill zs_players_b.quest)"; pid_b=$pid
finish a "$pid_a"
finish b "$pid_b"
chat a | grep '^zonestate ' | sed 's/^/  /'
before=$(players_line a "$ca" 1) after=$(players_line a "$ca" 2)
before_b=$(players_line a "$cb" 1) after_b=$(players_line a "$cb" 2)
for which in before after; do
	l=${!which}
	lb=$(eval echo "\"\${${which}_b}\"")
	[ -n "$l" ] || { failed "$which the load: no #zonestate players line for $ca"; continue; }
	printf '%s\n' "$l" | grep -q "buffs \[[^]]*\b$buff:" && pass "$which the load, $ca has buff $buff" ||
		failed "$which the load, $ca should have buff $buff: $l"
	printf '%s\n' "$l" | grep -q " target $cb " && pass "$which the load, $ca targets $cb" ||
		failed "$which the load, $ca should target $cb: $l"
	printf '%s\n' "$l" | grep -Eq " group [0-9]+ \[[^]]*$cb" && pass "$which the load, $ca and $cb are grouped" ||
		failed "$which the load, $ca should be grouped with $cb: $l"
	printf '%s\n' "$lb" | grep -q " rez [0-9]*:5000:" && pass "$which the load, $cb has its rez offer (5000 xp)" ||
		failed "$which the load, $cb should have its rez offer: ${lb:-no line}"
done
printf '%s\n' "$before" | grep -q " trade with $cb mine accepted theirs trading " &&
	pass "before the load, $ca had accepted the trade with $cb" ||
	failed "before the load, $ca should have accepted the trade: $before"
printf '%s\n' "$after" | grep -q " trade with $cb mine trading theirs trading " &&
	pass "after the load, the trade is open with both sides to accept again" ||
	failed "after the load, the trade should be open with both sides trading: $after"
# The reset arrives before "load done". An expect-chat for that line already
# cleared the probe's chat history. Check both real messages in the saved logs.
for x in a b; do
	chat "$x" | grep -Fq 'was reset: accept it again.' &&
		pass "$x: received the trade reset" || failed "$x: no trade reset notification"
done
chat a | grep -q '^zonestate load: note: .*trade of .* kept, both must accept again' &&
	pass "the load notes the trade kept, both to accept again" || info "no trade note in the load's lines"
chat a | grep -q 'zonestate load: section players: equal\|zonestate load done: every section equals' &&
	info "the players section equals the file after the load" ||
	chat a | grep '^zonestate load:   players\[' | head -5 | sed 's/^/INFO   /'
chat a | grep -q 'load in place, save again: bytes equal' && pass "verify passes after the load, with its load in place" ||
	failed "verify after the load"
grep -q 'QUEST PASS.*content version' "$work/a.log" && pass "$ca's content feed answers after the load" ||
	failed "$ca's content feed after the load"
grep -q 'QUEST PASS.*content version' "$work/b.log" && pass "$cb's content feed answers after the load" ||
	failed "$cb's content feed after the load"
if [ "$feed" = 1 ]; then
	for x in a b; do
		grep -q 'QUEST PASS.*Feed Test Spell' "$work/$x.log" && pass "$x: a content version applied after the load reached the client" ||
			failed "$x: the content version applied after the load did not reach the client"
	done
fi

# 3. round 2: the owner away
if [ "$pet_spell" = 0 ]; then skip "the pet in round 2 (no pet spell)"; fi
start a2 "$ua" "$pa" "$ca" "$(fill zs_players_a2.quest)"; pid_a=$pid
finish a2 "$pid_a"
# Camp has a countdown. Do not depend on a fixed delay to decide that A is absent.
grep -q 'Camped out' "$work/a2.log" || failed "a2: the owner did not camp cleanly"
start b2 "$ub" "$pb" "$cb" "$(fill zs_players_b2.quest)"; pid_b=$pid
n=0 # A returns only once B has loaded the saved state.
until grep -q 'chat: zonestate load done' "$work/b2.log" 2>/dev/null || [ $n -ge 150 ]; do sleep 2; n=$((n + 2)); done
grep -q 'chat: zonestate load done' "$work/b2.log" || failed "b2: no 'zonestate load done' within 150 s"
play a3 "$ua" "$pa" "$ca" "$(fill zs_players_a3.quest)"
finish b2 "$pid_b"
chat a2 | grep '^zonestate pets' | sed 's/^/  a2: /'
chat b2 | grep '^zonestate \(held\|load: note\)' | sed 's/^/  b2: /'
chat a3 | grep '^zonestate \(held\|pets\)' | sed 's/^/  a3: /'
held=$(chat b2 | grep "^zonestate held $ca " | head -1)
[ -n "$held" ] && pass "the load with $ca away holds its record and companions: $held" ||
	failed "the load with $ca away should hold $ca: $(chat b2 | grep '^zonestate held' | head -3)"
printf '%s\n' "$held" | grep -q "bots \[[^]]*$bot" && pass "$bot is held for $ca" || failed "$bot should be held for $ca: $held"
chat a3 | grep -q "^zonestate held arrival $ca (zone-in)" && pass "$ca's arrival used the hold" ||
	failed "$ca's arrival should use the hold: $(chat a3 | grep '^zonestate held' | head -3)"
chat a3 | grep -Eq "^zonestate held bot $bot \(bot id [0-9]+\): (made|updated)" &&
	pass "$ca's bot $bot came back from its held record" ||
	failed "$ca's bot should come back from its record: $(chat a3 | grep "^zonestate held bot" | head -2)"
chat a3 | grep -q "^zonestate pets bot $bot " && pass "#zonestate pets shows $bot after the arrival" ||
	failed "#zonestate pets should show $bot after the arrival"
if [ "$pet_spell" != 0 ]; then
	chat a3 | grep -Eq "^zonestate held pet .*: (made|updated)" && pass "$ca's pet came back from its held record" ||
		failed "$ca's pet should come back from its record: $(chat a3 | grep '^zonestate held pet' | head -2)"
fi

# 4. round 3: the owner played on in another zone
start a4 "$ua" "$pa" "$ca" "$(fill zs_players_a4.quest)"; pid_a=$pid
sleep 3
start b3 "$ub" "$pb" "$cb" "$(fill zs_players_b3.quest)"; pid_b=$pid
finish a4 "$pid_a"
finish b3 "$pid_b"
chat b3 | grep '^zonestate \(held\|load: note\)' | sed 's/^/  b3: /'
chat a4 | grep '^zonestate held' | sed 's/^/  a4: /'
chat b3 | grep -q "^zonestate held $ca " && pass "the load with $ca in $other holds its record and companions" ||
	failed "the load with $ca in $other should hold $ca: $(chat b3 | grep '^zonestate held' | head -3)"
chat a4 | grep -q "^zonestate held the held records are dropped: it came from another zone" &&
	pass "$ca's zone-in from $other drops the hold (its pet and bot are newer than the held records)" ||
	failed "$ca's zone-in from $other should drop the hold: $(chat a4 | grep '^zonestate held' | head -3)"
chat a4 | grep -Eq "^zonestate held (bot|pet) .*: (made|updated)" &&
	failed "$ca's zone-in from $other should not make or update its bot or pet from the held records" ||
	pass "$ca's bot and pet were left as they came from $other"

# 5. the feed restored, the rules
if [ "$feed" = 1 ]; then
	sql_content <"$feed_dir/restore.sql" || failed "restore.sql: $(cat "$work/sql.err")"
	play feed_restore "$ua" "$pa" "$ca" "$(fill zs_players_feed_restore.quest)"
fi
if [ "$final" = off ]; then
	load=false bots=false
	play rules_off "$ua" "$pa" "$ca" "$(fill zs_players_rules.quest)"
	info "rules left off"
else
	info "ZoneState:AllowLoadCommand and Bots:Enabled left on (test server)"
fi
exit $fail
