#!/bin/sh
# Content registry slice R5, live (docs/server/content-registry.md slice 5): AAs follow an apply.
#   1. aa_setup.sql: the test AA (ability 49990, ranks 49990 -> 49991, +50 max HP each), after checking that ids
#      49990 and 49991 hold nothing else; aa_setup.quest applies it.
#   2. The character is given rank 49990 in the player database (character_alternate_abilities; it must be offline,
#      which it is between quests).
#   3. aa_edit.sql (rank 49991 costs 4, rank 49990 gives +150), aa_live.quest: logs in, marks max HP, sees 49991 at
#      cost 3, applies, sees cost 4 and +100 max HP without zoning.
#   4. aa_restore.sql (values back, the ability disabled), aa_live_restore.quest: applies, -150 max HP (a disabled
#      ability's rank gives no bonus). Then the character's rank row is removed again.
# Steps 4 runs even when 3 failed.
#
# Usage: aa.sh HOST[:PORT] USER PASS CHAR
#   MARIADB          the client command for the content database, as one string (default: mariadb). For example
#                    MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'.
#   MARIADB_PLAYER   the same for the player database (character_data, character_alternate_abilities). Passwords are
#                    the caller's business: this script never prints them.
#   PLAYPROBE        the playprobe binary with slice N0's verbs (expect-aa-cost, mark-stat, expect-stat-delta;
#                    default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   REGISTRY_LOGS    where the probe logs are copied (default /tmp).
#   CHAR is a GM (status 255). No other content edit may be pending (the quests apply).
set -eu
[ $# -eq 4 ] || { sed -n '2,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
player=${MARIADB_PLAYER:?set MARIADB_PLAYER to the player database client command}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

# one statement; prints the first column of the first row (batch output: a header line, then the rows)
q()  { printf '%s\n' "$1" | $mariadb | sed -n 2p | cut -f1; }
qp() { printf '%s\n' "$1" | $player | sed -n 2p | cut -f1; }

run() {
  rc=0
  timeout 180 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
  fi
  cp "$work/$1.log" "${REGISTRY_LOGS:-/tmp}/registry_$1.log" 2>/dev/null || true
}

sql() {
  if ! $mariadb < "$here/$1.sql" > "$work/$1.out" 2>&1; then
    echo "FAIL $1.sql:"; sed 's/^/  /' "$work/$1.out"; exit 1
  fi
}

# the ids the test AA takes must be free (or the test AA's own, from an earlier run)
other=$(q "SELECT COUNT(*) FROM aa_ability WHERE (id = 49990 AND name <> 'Registry Test AA') OR (first_rank_id IN (49990, 49991) AND id <> 49990);")
taken=$(q "SELECT COUNT(*) FROM aa_ranks r WHERE r.id IN (49990, 49991) AND NOT EXISTS (SELECT 1 FROM aa_ability a WHERE a.id = 49990 AND a.name = 'Registry Test AA');")
if [ "$other" != 0 ] || [ "$taken" != 0 ]; then
  echo "FAIL AA ability or rank ids 49990/49991 hold other data: pick free ids and change the aa_*.sql and quests"; exit 1
fi
char_id=$(qp "SELECT id FROM character_data WHERE name = '$char' AND deleted_at IS NULL;")
[ -n "$char_id" ] || { echo "FAIL no character named $char in the player database"; exit 1; }

# 1. the test AA, applied
sql aa_setup
run aa_setup

# 2. the character owns its first rank (aa_id is the ability's first rank id, aa_value the points spent in it)
printf '%s\n' "DELETE FROM character_alternate_abilities WHERE id = $char_id AND aa_id = 49990;
INSERT INTO character_alternate_abilities (id, aa_id, aa_value, charges) VALUES ($char_id, 49990, 1, 0);" | $player \
  || { echo "FAIL the rank could not be granted in the player database"; exit 1; }

# 3. the edit, applied while the character plays
sql aa_edit
run aa_live

# 4. back, and the ability disabled
sql aa_restore
run aa_live_restore
sleep 5 # the zone saves the character's AAs when it leaves: remove the row after that
printf '%s\n' "DELETE FROM character_alternate_abilities WHERE id = $char_id AND aa_id = 49990;" | $player \
  || echo "WARN the test rank could not be removed from character $char_id: DELETE FROM character_alternate_abilities WHERE id = $char_id AND aa_id = 49990"
exit $fail
