#!/usr/bin/env bash
# Zone state, slice S5-11 live checks (docs/server/zone-state.md 10.2, 16; step5-plan.md S5-11): with
# ZoneState:PersistGroundItems on, an item dropped in a zone is still on the ground after the zone restarts and can be
# picked up once (its hs_ground_items row is written by the drop and deleted by the pickup); with the rule off the item
# is gone after the restart and no row is written, as today. Run on the Docker host of the test server with world and
# zones built from the S5-11 branch (custom migration hs_ground_items applied).
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYER_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_items.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quests use #rules setdb, #reload rules, #reload quest, #zoneshutdown, #zone)
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts, zone). Never printed
#   PLAYER_SQL   the same for the player database (hs_ground_items). Never printed
#   ZONE, OTHER  the zone under test and a second zone to shut it down from (default qeynos2, qeynos). ZONE must have
#                no player.lua of its own
#   ITEM         the item dropped (default 13073, Bone Chips: droppable, not lore)
#   FINAL_RULE   off (default) or on: ZoneState:PersistGroundItems at the end. The owner turns it on for good after
#                this test (step5-plan.md 4.16); the test leaves it off unless asked
#
# Steps (about 7 minutes):
#   0. zs_items_check.sql: the quest store is on and ZONE has no player.lua; zs_items_script.sql installs the script
#   1. rule on. zs_items_drop.quest: clean, drop one ITEM (count 1 on the ground), shut ZONE down from OTHER
#   2. one hs_ground_items row for ITEM in ZONE while the zone is down
#   3. zs_items_after.quest: the fresh ZONE has the item on the ground (count 1); pickup puts it in the bags
#      (expect-item); count 0; one more restart: still 0 (picked up once, not twice)
#   4. no row left
#   4b. zs_items_drop.quest again; zs_items_gone.quest: the zone boots with the item on the ground, then
#      zs_items_take_row.sql deletes the row while the zone is up (another owner of the zone or an admin took it);
#      the pickup is refused ("That item is no
#      longer there."), nothing reaches the bags, the object leaves the ground
#   5. rule off. zs_items_drop.quest again; no row is written; zs_items_after.quest: count 0 after the restart (gone,
#      as in stock EQEmu)
#   6. zs_items_script_off.sql removes the script; the rule is left as FINAL_RULE says. A run that stops early (a
#      failure, Ctrl-C, a kill) after turning the rule on sets it back off on its way out unless FINAL_RULE=on
# Prints PASS/FAIL/SKIP/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] && [ -n "${PLAYER_SQL:-}" ] || { sed -n '8,20p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
other=${OTHER:-qeynos}
item=${ITEM:-13073}
final=${FINAL_RULE:-off}
host=$1 user=$2 passwd=$3 char=$4
work=$(mktemp -d)
logs=${ZS_LOGS:-/tmp}
installed=0
rule_on=0
fail=0
zone_id=
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }

case $item in ''|*[!0-9]*) echo "ITEM must be an item id"; exit 2 ;; esac
fill() { sed -e "s/@ZONE@/$zone/g" -e "s/@OTHER@/$other/g" -e "s/@ITEM@/$item/g" -e "s/@ZONEID@/${zone_id:-0}/g" "$here/$1"; }
content() { fill "$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
rows() { fill zs_items_rows.sql | sh -c "$PLAYER_SQL -N -B" 2>"$work/sql.err" | tail -1; }

play() { # play NAME QUEST-FILE: runs the quest, PASS/FAIL on its summary; the log is $work/NAME.log
	# line-buffered, so the gone step's watcher sees the quest's chat as it comes
	timeout 300 stdbuf -oL -eL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 240 --quest "$2" \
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

rule() { # rule true|false
	sed -e "s/@PERSIST@/$1/g" "$here/zs_items_rules.quest" >"$work/rule.quest"
	if play "rule_$1" "$work/rule.quest" >/dev/null; then
		[ "$1" = true ] && rule_on=1 || rule_on=0
	else
		failed "setting ZoneState:PersistGroundItems to $1"
		[ "$1" = true ] && rule_on=1 # it may have been set before the probe failed
	fi
}

after() { # after NAME COUNT PICK
	fill zs_items_after.quest | sed -e "s/@COUNT@/$2/g" -e "s/@PICK@/$3/g" >"$work/$1.quest"
	play "$1" "$work/$1.quest"
}

cleanup() {
	trap - INT TERM HUP
	if [ "$rule_on" = 1 ] && [ "$final" != on ]; then
		echo "clean-up: setting ZoneState:PersistGroundItems back off"
		rule false
		[ "$rule_on" = 0 ] ||
			echo "WARN: ZoneState:PersistGroundItems may still be on: #rules setdb ZoneState:PersistGroundItems false, #reload rules global"
	fi
	if [ "$installed" = 1 ]; then
		content zs_items_script_off.sql >/dev/null ||
			echo "WARN: zs_items_script_off.sql failed; remove $zone/player.lua (updated_by s5-11-smoke) by hand"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP # so the EXIT trap runs on a signal too

# 0. the test script
line=$(content zs_items_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2) zone_id=$(printf '%s' "$line" | cut -f3)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty): one row would turn it on"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
case $zone_id in ''|*[!0-9]*) failed "no zone row for $zone"; exit 1 ;; esac
before=$(rows)
case $before in ''|*[!0-9]*) failed "cannot read hs_ground_items on the player database (migration applied?): $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$before" = 0 ] || { failed "$before hs_ground_items row(s) of item $item in $zone already: wait for them to decay (5 min after the drop) or pick another ITEM"; exit 1; }
body="FROM_BASE64('$(fill zs_items_player.lua | base64 -w0)')"
fill zs_items_script.sql | sed -e "s|@BODY@|$body|g" | sh -c "$CONTENT_SQL" 2>"$work/sql.err" ||
	{ failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua (zone id $zone_id, item $item)"

# 1-4. rule on: the item survives the restart and is picked up once
rule true
fill zs_items_drop.quest >"$work/drop.quest"
play drop_on "$work/drop.quest"
n=$(rows)
[ "$n" = 1 ] && pass "rule on: one hs_ground_items row while $zone is down" || failed "rule on: $n row(s) after the drop (want 1)"
after after_on 1 ''
n=$(rows)
[ "$n" = 0 ] && pass "rule on: the pickup deleted the row" || failed "rule on: $n row(s) after the pickup (want 0)"

# 4b. rule on, the row gone before the pickup: refused, nothing handed out
play drop_gone "$work/drop.quest"
# The row goes while the zone is up and holds the item (a zone booting after the row went would not load it): once
# the gone quest has counted the item on the ground, during its 10 s wait.
fill zs_items_gone.quest >"$work/gone.quest"
rm -f "$work/gone.log" "$work/taken"
(
	for _ in $(seq 1 120); do
		grep -q 'zs_items count 1' "$work/gone.log" 2>/dev/null && break
		sleep 0.5
	done
	fill zs_items_take_row.sql | sh -c "$PLAYER_SQL -N -B" 2>"$work/sql_take.err" | tail -1 >"$work/taken"
) &
take_pid=$!
play gone "$work/gone.quest"
wait "$take_pid"
taken=$(cat "$work/taken" 2>/dev/null)
[ "$taken" = 1 ] && pass "rule on: the row deleted while $zone is up with the item on its ground" ||
	failed "rule on: deleting the row took ${taken:-?} row(s) (want 1) $(cat "$work/sql_take.err" 2>/dev/null)"

# 5. rule off: today's behaviour
rule false
play drop_off "$work/drop.quest"
n=$(rows)
[ "$n" = 0 ] && pass "rule off: the drop wrote no row" || failed "rule off: $n row(s) after the drop (want 0)"
after after_off 0 '# '

# 6. the rule as asked
if [ "$final" = on ]; then rule true; info "ZoneState:PersistGroundItems left on"; else info "ZoneState:PersistGroundItems left off"; fi
exit $fail
