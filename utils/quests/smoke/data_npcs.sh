#!/bin/sh
# Quest data slice Q10, live (docs/server/quest-data.md 10 and 11.6): the Find window lists a quest.data stub by
# its published data. Captain Tillin's Lua is converted by lua2data.py (data_probe.py v1) into a quest data draft
# and a stub whose own handlers are 0 (only event_signal stays in Lua); #content apply publishes it.
#   1. data_npcs_lua.quest: qeynos up, Tillin listed with flags 3 from his Lua;
#   2. data_probe.py v1, data_npcs_v1.quest: apply, reload, the data answers the hail; Tillin listed with 3, which
#      can only come from the data: the stub's quest_scripts row has handlers 0 and data_name qeynos/Captain_Tillin,
#      its hs_quest_published row has_say 1 and has_trade 1;
#   3. the draft's trade rules deleted, data_npcs_say.quest: 3 before the apply, 2 pushed after it (not asked again);
#   4. the draft disabled, data_npcs_off.quest: 2 before, Tillin gone after the apply;
#   5. cleanup, run whatever happened before: data_probe.py remove (drafts deleted, the stock scripts back),
#      data_remove.quest (apply tombstones them, reload, Tillin's Lua answers), data_npcs_lua.quest (listed with 3
#      again), the script row has data_name NULL.
# A failed step stops the steps after it (the cleanup always runs).
#
# Usage: data_npcs.sh HOST[:PORT] USER PASS CHAR
#   QUESTS     the quests folder quest_scripts came from (the test server's runtime/quests; after slice Q8
#              converted qeynos and qeynos2, its quests repository runtime/quests-git); required
#   MARIADB    the client command for the content database, as one string (default: mariadb), for example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Never printed.
#   PLAYPROBE  the playprobe binary with the N0 verbs (default: playprobe on PATH); EQ_GAME_DIR as for live_smoke.sh
#   QUEST_RUNNER_LUA  the quest runner's Lua host for lua2data.py (default: build/bin/quest_runner_lua)
#   Q10_LOGS   where the probe logs are copied (default /tmp)
# CHAR is a GM (status 255) on the servers of this build. Never commit an address, an account or a password.
set -u
[ $# -eq 4 ] || { sed -n '2,26p' "$0"; exit 2; }
[ -n "${QUESTS:-}" ] && [ -d "$QUESTS" ] || { echo "FAIL set QUESTS to the quests folder"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
TILLIN=qeynos/Captain_Tillin

pass() { echo "PASS $1"; }
bad() { fail=1; echo "FAIL $1"; }
# sql: SQL on stdin into the content database
sql() { $mariadb > "$work/sql.out" 2>&1; }
# value QUERY: the first line of the output that starts with "v:" (the query selects CONCAT('v:', ...))
value() { echo "$1" | $mariadb 2>/dev/null | sed -n 's/^v://p' | head -1; }
# probe_sql STAGE: data_probe.py STAGE into the content database
probe_sql() {
	python3 "$here/data_probe.py" "$1" "$QUESTS" > "$work/$1.sql" || { bad "data_probe.py $1"; return 1; }
	sql < "$work/$1.sql" || { bad "data_probe.py $1 | mariadb"; return 1; }
	pass "data_probe.py $1 written"
}
# run NAME SECONDS: plays NAME.quest
run() {
	rc=0
	timeout $(($2 + 60)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$2" --quest "$here/$1.quest" \
		> "$work/$1.log" 2>&1 || rc=$?
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
	cp "$work/$1.log" "${Q10_LOGS:-/tmp}/q10_$1.log" 2>/dev/null || true
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		bad "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
		# a refused apply says why in the GM's chat
		grep -i -e 'Content not applied' -e 'Content check failed' -e 'Content unchanged' "$work/$1.log" |
			sed 's/^/  /' || true
		return 1
	fi
}
# expect WHAT GOT WANT
expect() { [ "$2" = "$3" ] && pass "$1: $2" || bad "$1: got '$2', want '$3'"; }

script_row() {
	value "SELECT CONCAT('v:', IFNULL(handlers, 'NULL'), ' ', IFNULL(data_name, 'NULL')) FROM quest_scripts
		WHERE path = '$TILLIN.lua';"
}
published_row() {
	value "SELECT CONCAT('v:', deleted, ' ', has_say, ' ', has_trade) FROM hs_quest_published WHERE name = '$TILLIN';"
}

check_v1() {
	expect "stub row (handlers, data_name)" "$(script_row)" "0 $TILLIN"
	expect "published row (deleted, has_say, has_trade)" "$(published_row)" "0 1 1"
}
drop_trade() {
	echo "DELETE r FROM hs_quest_rule r JOIN hs_quest x ON x.id = r.quest_id
		WHERE x.name = '$TILLIN' AND r.\`event\` = 'trade';" | sql || { bad "deleting the trade rules"; return 1; }
	pass "the draft's trade rules deleted"
}
disable() {
	echo "UPDATE hs_quest SET enabled = 0 WHERE name = '$TILLIN';" | sql || { bad "disabling the draft"; return 1; }
	pass "the draft disabled"
}

run data_npcs_lua 90 &&
	probe_sql v1 && run data_npcs_v1 120 && check_v1 &&
	drop_trade && run data_npcs_say 90 && expect "published row after the say-only apply" "$(published_row)" "0 1 0" &&
	disable && run data_npcs_off 90 && expect "published row after disabling" "$(published_row)" "0 0 0"
echo "cleanup:"
probe_sql remove && run data_remove 60 && run data_npcs_lua 90
if [ -f "$QUESTS/quest_data/$TILLIN.json" ]; then
	# QUESTS is the quests repository after slice Q8 converted qeynos: its stub and draft are back
	case "$(script_row)" in
	*" $TILLIN") pass "the converted stub is back (data_name $TILLIN)" ;;
	*) bad "Tillin's script row after the cleanup: $(script_row)" ;;
	esac
else
	case "$(script_row)" in
	*" NULL") pass "the stock script is back (data_name NULL)" ;;
	*) bad "Tillin's script row after the cleanup: $(script_row)" ;;
	esac
fi

[ "$fail" = 0 ] && echo "PASS data_npcs.sh" || echo "FAIL data_npcs.sh"
exit "$fail"
