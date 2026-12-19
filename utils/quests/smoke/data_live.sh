#!/bin/sh
# Quest data slices Q6 and Q7, live (docs/server/quest-data.md 11, "Live test (slice 6)"): drafts are not seen
# until applied; applied data runs through quest.data stubs; edits reach players at #content apply without #rq or
# zoning; a bad edit is refused whole; #content undo and #content rollback put earlier quest data back live. Then
# everything is put back.
#   1. data_warm.quest: both NPCs answer with their Lua (zones up, scripts loaded), the probe items gone;
#   2. data_probe.py v1 (drafts and stubs), data_v1.quest;
#   3. data_probe.py v2, data_v2.quest;
#   4. data_probe.py bad, data_bad.quest; then data_probe.py v2 again (the drafts as applied);
#   5. (Q7) data_undo.quest (written from data_undo.quest.in): #content undo, Tillin's v1 back from content history;
#      then data_redo.quest (from data_redo.quest.in): #content rollback to the version that applied v2, v2 again;
#      then this run's history rows of Tillin are checked in SQL. Every version is checked in hs_content_meta: v2's
#      must come right after v1's and still be the current one before the undo (else another version came between
#      and the undo would not go back to v1, or would revert someone else's change: the step is failed, not run);
#   6. (Q7) a refused undo changes nothing: data_probe.py refuse (scratch faction 99901 and a quest whose say rule
#      changes it), data_apply.quest; data_probe.py refuse_drop (the quest's draft and the faction deleted),
#      data_apply.quest; data_refuse.quest: #content undo writes the quest back in the rollback's transaction and is
#      refused ("faction 99901 does not exist"); SQL: no draft of the quest, no new version, version or history row;
#   7. data_probe.py remove, data_remove.quest: drafts deleted (tombstones at the apply), original scripts back,
#      the scratch quest and faction gone.
# Step 7 runs whatever happened before (the cleanup); a failed step stops the steps after it. Steps 5 and 6 need
# content history (an R6 server that has applied at least once before step 2) and no unapplied edit in any content
# table (undo refuses them; #content check lists any). The version checks leave a few seconds between the check and
# the command: another operator's apply in that window is not caught.
#
# Usage: data_live.sh HOST[:PORT] USER PASS CHAR
#   QUESTS     the quests folder quest_scripts came from (the test server's runtime/quests; after slice Q8
#              converted qeynos and qeynos2, its quests repository runtime/quests-git); required
#   MARIADB    the client command for the content database, as one string (default: mariadb), for example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Never printed.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh
#   QUEST_RUNNER_LUA  the quest runner's Lua host for lua2data.py (default: build/bin/quest_runner_lua)
#   Q6_LOGS    where the probe logs are copied (default /tmp)
# CHAR is a GM (status 255) on the servers of this build.
set -u
[ $# -eq 4 ] || { sed -n '2,35p' "$0"; exit 2; }
[ -n "${QUESTS:-}" ] && [ -d "$QUESTS" ] || { echo "FAIL set QUESTS to the quests folder"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

pass() { echo "PASS $1"; }
bad() { fail=1; echo "FAIL $1"; }
# probe STAGE: data_probe.py STAGE into the content database
probe_sql() {
	python3 "$here/data_probe.py" "$1" "$QUESTS" > "$work/$1.sql" || { bad "data_probe.py $1"; return 1; }
	$mariadb < "$work/$1.sql" > /dev/null || { bad "data_probe.py $1 | mariadb"; return 1; }
	pass "data_probe.py $1 written"
}
# run NAME SECONDS [FILE]: plays NAME.quest (or FILE)
run() {
	rc=0
	timeout $(($2 + 60)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$2" --quest "${3:-$here/$1.quest}" \
		> "$work/$1.log" 2>&1 || rc=$?
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
	cp "$work/$1.log" "${Q6_LOGS:-/tmp}/q6_$1.log" 2>/dev/null || true
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		bad "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
		return 1
	fi
}

# sql QUERY: one value from the content database
sql() { printf '%s\n' "$1" | $mariadb 2>&1 | tail -1; }
# version_of NAME: the current content version into $NAME
version_of() {
	_v=$(sql "SELECT version FROM hs_content_meta WHERE id = 1")
	case "$_v" in '' | *[!0-9]*) bad "content version: '$_v'"; return 1 ;; esac
	eval "$1=\$_v"
}
# expect_version WANT WHAT: the current content version is WANT
expect_version() {
	version_of _now || return 1
	[ "$_now" = "$1" ] && return 0
	bad "$2: the content version is $_now, expected $1 (another version came between)"
	return 1
}
# undo_redo: step 5 (slice Q7). v1 and v2 are the versions that applied them.
undo_redo() {
	[ "$v2" = $((v1 + 1)) ] || {
		bad "undo not run: v1 was applied as version $v1 and v2 as $v2; #content undo would not go back to v1"
		return 1
	}
	expect_version "$v2" "undo not run" || return 1
	vu=$((v2 + 1)) vr=$((v2 + 2))
	sed -e "s/@V1@/$v1/g" -e "s/@VU@/$vu/g" "$here/data_undo.quest.in" > "$work/data_undo.quest"
	run data_undo 90 "$work/data_undo.quest" || return 1
	expect_version "$vu" "rollback not run" || return 1
	sed -e "s/@V2@/$v2/g" -e "s/@VR@/$vr/g" "$here/data_redo.quest.in" > "$work/data_redo.quest"
	run data_redo 90 "$work/data_redo.quest" || return 1
	# Tillin's history in SQL, this run's only: the undo's version holds v1's JSON, the rollback's (his newest) v2's
	t="h.domain = 22 AND h.row_key = 'qeynos/Captain_Tillin'"
	n=$(sql "SELECT COUNT(*) FROM hs_content_history h JOIN hs_content_versions v ON v.version = h.version AND v.set_id = (SELECT set_id FROM hs_content_meta WHERE id = 1) WHERE $t AND h.version = $vu AND v.kind = 3 AND v.rollback_to = $v1 AND UNCOMPRESS(h.row_data) LIKE '%(data v1)%' AND UNCOMPRESS(h.row_data) NOT LIKE '%Data probe v2%'")
	[ "$n" = 1 ] && pass "history: the undo's entry (version $vu) holds Tillin's v1 JSON" ||
		bad "history: no undo entry at version $vu with Tillin's v1 JSON ($n)"
	n=$(sql "SELECT CONCAT(h.version, ' ', UNCOMPRESS(h.row_data) LIKE '%Data probe v2%') FROM hs_content_history h WHERE $t ORDER BY h.version DESC LIMIT 1")
	[ "$n" = "$vr 1" ] && pass "history: Tillin's newest entry is the rollback's (version $vr), v2's JSON" ||
		bad "history: Tillin's newest entry is not v2's JSON at version $vr ($n)"
}
# refuse: step 6 (slice Q7), a refused undo on the SQL store leaves no draft, version or history behind
refuse() {
	s="qeynos/Data_Probe_Refuse"
	version_of before || return 1
	probe_sql refuse && run refuse_apply 60 "$here/data_apply.quest" || return 1
	vs1=$((before + 1))
	expect_version "$vs1" "refused undo not run" || return 1
	probe_sql refuse_drop && run refuse_remove 60 "$here/data_apply.quest" || return 1
	vs2=$((vs1 + 1))
	expect_version "$vs2" "refused undo not run" || return 1
	n=$(sql "SELECT COUNT(*) FROM hs_content_history WHERE domain = 22 AND row_key = '$s' AND version = $vs1 AND row_data IS NOT NULL")
	[ "$n" = 1 ] || { bad "refused undo not run: no history of $s at version $vs1 ($n)"; return 1; }
	run data_refuse 60 || return 1
	n=$(sql "SELECT CONCAT((SELECT version FROM hs_content_meta WHERE id = 1), ' ', (SELECT COUNT(*) FROM hs_quest WHERE name = '$s'), ' ', (SELECT COUNT(*) FROM hs_content_versions WHERE version > $vs2), ' ', (SELECT COUNT(*) FROM hs_content_history WHERE version > $vs2))")
	[ "$n" = "$vs2 0 0 0" ] && pass "refused undo: no draft of $s, version $vs2 still current, no version or history row after it" ||
		bad "refused undo left something behind (version, drafts of $s, versions and history rows after $vs2: $n)"
}

v1='' v2=''
run data_warm 90 &&
	probe_sql v1 && run data_v1 150 && version_of v1 &&
	probe_sql v2 && run data_v2 90 && version_of v2 &&
	probe_sql bad && run data_bad 90 &&
	probe_sql v2 &&
	undo_redo &&
	refuse
echo "cleanup:"
probe_sql remove && run data_remove 60

[ "$fail" = 0 ] && echo "PASS data_live.sh" || echo "FAIL data_live.sh"
exit "$fail"
