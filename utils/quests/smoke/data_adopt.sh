#!/bin/sh
# Quest data published through hs-control, live (quest-data.md 11, slice Q6; the zone side of slice Q5's adopt):
# `hs-control content:publish` journals a quest draft edit (world is not told), `hsctl content published` makes world
# adopt it; the zone prepares and swaps the new rules at the adopted version, without a quest reload.
#   1. data_probe.py adopt: Tillin's 1-fang reply becomes "Data probe adopt" (the rest as v2);
#   2. hs-control content:publish --note q6_adopt: version N, world still on the old one;
#   3. data_adopt.quest: the old reply ("Data probe v2"); at its marker `hsctl content published --version N` (no
#      --quests); then the new reply and item 13305; the zone log says "Quest data: 1 quests changed at content
#      version N";
#   4. data_probe.py v2, content:publish and content published put v2 back.
# Run after data_live.sh steps 1-3 (v2 applied: run data_live.sh with the cleanup step taken out, or run its steps
# by hand), on the M4a build with hs-control running (utils/control/smoke/m3_env.sh settings).
#
#   QUESTS=<runtime/quests> MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>' \
#     PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/quests/smoke/data_adopt.sh HOST[:PORT] USER PASS GMCHAR
set -u
[ $# -eq 4 ] || { sed -n '2,15p' "$0"; exit 2; }
[ -n "${QUESTS:-}" ] && [ -d "$QUESTS" ] || { echo "FAIL set QUESTS to the quests folder"; exit 2; }
. "$(cd "$(dirname "$0")/../../control/smoke" && pwd)/m3_env.sh"
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 passwd=$3 char=$4

# publish NOTE: content:publish in the server container; prints the version
publish() {
	out=$(docker exec "$container" /server/bin/hs-control content:publish --note "$1" 2>&1)
	echo "$out" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p' | head -1
}

before=$(served_version)
[ -n "$before" ] || { fail "world does not answer through hs-control"; exit 1; }
python3 "$here/data_probe.py" adopt "$QUESTS" | sql || { fail "data_probe.py adopt"; exit 1; }
published=$(publish q6_adopt)
if [ -n "$published" ] && [ "$published" -gt "$before" ]; then
	pass "hs-control content:publish: version $published (world served $before)"
else
	fail "hs-control content:publish did not journal a version"
fi

if [ -n "$published" ]; then
	start_probe data_adopt "$here/data_adopt.quest" "$host" "$user" "$passwd" "$char"
	if wait_marker data_adopt 'QUEST PASS \[[0-9]*\]: chat "version"' 180; then
		out=$(hsctl --json content published --version "$published" --summary "Q6 adopt" 2>&1)
		echo "$out" | jq -e '.ok != false' >/dev/null 2>&1 && pass "content published: version $published" ||
			fail "content published: $out"
	else
		fail "data_adopt.quest did not reach its marker"
	fi
	finish_probe data_adopt
	echo "  the zone log of qeynos should hold: Quest data: [1] quests changed at content version [$published]"
fi

# 4. v2 back
python3 "$here/data_probe.py" v2 "$QUESTS" | sql || fail "data_probe.py v2"
restored=$(publish q6_adopt_restore)
if [ -n "$restored" ]; then
	hsctl --json content published --version "$restored" --summary "Q6 adopt restore" >/dev/null 2>&1 &&
		pass "v2 back at version $restored" || fail "content published (restore)"
else
	fail "content:publish (restore)"
fi
[ "$failed" = 0 ] && echo "PASS data_adopt.sh" || echo "FAIL data_adopt.sh"
exit "$failed"
