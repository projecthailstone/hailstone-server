#!/bin/sh
# Quest data slice Q8, live (docs/server/quest-data.md 11.7): one prepared batch goes live, checked in game.
#   1. the batch's smoke.quest (hails of NPCs whose say became data) with the Lua still running: q8_before.log,
#      which must be a baseline (it finished, and at least MIN_PASS hails were answered), else nothing is imported;
#   2. q8_batch.sh import N on the server: quests:import, the commit in the quests repository, quest-data:check;
#   3. q8_apply.quest: #content apply ("Content applied"), #reload quest global;
#   4. smoke.quest again, now answered by the data: q8_after.log; batches.py compare: every check that passed in 1
#      passes in 4 (an NPC that is not up fails on both sides, which is no difference).
# With REVERT=1 it reverts the batch instead: q8_batch.sh revert N, q8_apply.quest, smoke.quest (the Lua answers
# again), compared with the batch's q8_after.log.
# Afterwards run the wave's smoke checks as usual (utils/content_feed/smoke, utils/quests/smoke store_v1/v2 and,
# with QUESTS set to the quests repository, data_live.sh and data_npcs.sh; utils/addons/smoke).
#
# Usage: q8_live.sh HOST[:PORT] USER PASS CHAR N
#   Q8_DIR     the batches' folder as this machine sees it (required; the server's Q8_DIR, default /server/q8 in
#              the test server's container, is test-server/runtime/q8 on the host)
#   SERVER     the command that runs a command on the server, as one string
#              (default: docker exec -i hailstorm-server)
#   SERVER_Q8  the batches' folder as the server sees it (default /server/q8)
#   Q8_TOOLS   utils/quests/convert as the server sees it (default /src/.worktrees/step4/utils/quests/convert)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh
#   MIN_PASS   hails the before run must have answered, or nothing is imported (default: 1, and a quarter of the
#              batch's hails; batches.py baseline)
# CHAR is a GM (status 255).
set -u
[ $# -eq 5 ] || { sed -n '2,24p' "$0"; exit 2; }
[ -n "${Q8_DIR:-}" ] && [ -d "$Q8_DIR" ] || { echo "FAIL set Q8_DIR to the batches' folder"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
batches="python3 $here/../convert/batches.py"
probe=${PLAYPROBE:-playprobe}
server=${SERVER:-docker exec -i hailstorm-server}
server_q8=${SERVER_Q8:-/server/q8}
tools=${Q8_TOOLS:-/src/.worktrees/step4/utils/quests/convert}
host=$1 user=$2 pass=$3 char=$4 n=$5
W=$Q8_DIR/batch-$n
[ -f "$W/smoke.quest" ] || { echo "FAIL batch $n is not prepared ($W/smoke.quest)"; exit 2; }

# play NAME QUESTFILE SECONDS: the log goes to $W/q8_NAME.log; the exit status is playprobe's
play() {
	timeout $(($3 + 60)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$3" --quest "$2" \
		> "$W/q8_$1.log" 2>&1
	rc=$?
	echo "     $1: $(grep -o 'QUEST SUMMARY: .*' "$W/q8_$1.log" | tail -1)"
	return $rc
}
hails=$(grep -c '^hail ' "$W/smoke.quest")
zones=$(grep -c '^zone ' "$W/smoke.quest")
secs=$((hails * 8 + zones * 70 + 30))

if [ "${REVERT:-0}" = 1 ]; then
	[ -f "$W/q8_after.log" ] || { echo "FAIL no q8_after.log of batch $n to compare with"; exit 1; }
	$server env "Q8_DIR=$server_q8" sh "$tools/q8_batch.sh" revert "$n" || { echo "FAIL q8_batch.sh revert $n"; exit 1; }
	play revert_apply "$here/q8_apply.quest" 120 || { echo "FAIL q8_apply.quest"; exit 1; }
	[ "$hails" -gt 0 ] && play reverted "$W/smoke.quest" "$secs"
	if [ "$hails" -gt 0 ] && ! $batches compare "$W/q8_after.log" "$W/q8_reverted.log"; then
		echo "FAIL batch $n reverted, but the Lua does not answer as the data did"
		exit 1
	fi
	echo "PASS batch $n reverted"
	exit 0
fi

if [ "$hails" -gt 0 ]; then
	play before "$W/smoke.quest" "$secs"
	# the before run must be evidence: finished, and enough hails answered by the Lua (else nothing can regress)
	$batches baseline "$W/q8_before.log" "$hails" ${MIN_PASS:+"--min=$MIN_PASS"} || {
		echo "FAIL batch $n: the before run is no baseline; nothing was imported (see $W/q8_before.log)"
		exit 1
	}
else
	echo "note: batch $n has no hails to compare (no say rule a hail is sure to reach, or only non-zone folders);"
	echo "      it is checked offline only (qtest.py diff and check in prepare)"
fi
$server env "Q8_DIR=$server_q8" sh "$tools/q8_batch.sh" import "$n" || { echo "FAIL q8_batch.sh import $n"; exit 1; }
play apply "$here/q8_apply.quest" 120 || { echo "FAIL q8_apply.quest: the batch is imported but not applied"; exit 1; }
if [ "$hails" -gt 0 ]; then
	play after "$W/smoke.quest" "$secs"
	$batches compare "$W/q8_before.log" "$W/q8_after.log" || {
		echo "FAIL batch $n: hails that passed with the Lua fail with the data (revert: REVERT=1 $0 $*)"
		exit 1
	}
fi
echo "PASS batch $n live"
