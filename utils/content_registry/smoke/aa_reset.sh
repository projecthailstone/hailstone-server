#!/bin/sh
# Content registry slice R5b, live (docs/server/content-registry.md slice 5b): capability bit 2 and
# OP_HailstoneContent kind 5. A disabled AA leaves the client's AA window without a relog, and comes back when enabled.
#   1. aa_setup.sql: the test AA (ability 49990, ranks 49990 -> 49991), after checking that ids 49990 and 49991 hold
#      nothing else; aa_setup.quest applies it.
#   2. aa_restore.sql (the ability disabled), aa_reset.quest: logs in, sees rank 49990, applies, the rank is gone.
#   3. aa_setup.sql (enabled again), aa_reset_back.quest: logs in without the rank, applies, the rank is back.
#   4. aa_restore.sql, aa_reset.quest again: the second reset, and the test AA is left disabled as aa.sh leaves it.
# Step 4 runs even when 2 or 3 failed. The character is not given the rank (aa.sh covers owned ranks and bonuses).
#
# Usage: aa_reset.sh HOST[:PORT] USER PASS CHAR
#   MARIADB          the client command for the content database, as one string (default: mariadb). For example
#                    MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Passwords are the
#                    caller's business: this script never prints them.
#   PLAYPROBE        the playprobe binary with slice N0's verbs (expect-aa-cost, expect-no-aa) and slice R5bC's
#                    capability bit 2 (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   REGISTRY_LOGS    where the probe logs are copied (default /tmp).
#   CHAR is a GM (status 255). No other content edit may be pending (the quests apply).
set -eu
[ $# -eq 4 ] || { sed -n '2,20p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

# one statement; prints the first column of the first row (batch output: a header line, then the rows)
q() { printf '%s\n' "$1" | $mariadb | sed -n 2p | cut -f1; }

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

# 1. the test AA, applied and enabled
sql aa_setup
run aa_setup
[ "$fail" = 0 ] || { echo "FAIL the test AA could not be applied: nothing else runs"; exit 1; }

# 2. disabled while the character plays: gone from its window
sql aa_restore
run aa_reset

# 3. enabled again: back in its window
sql aa_setup
run aa_reset_back

# 4. disabled again, as aa.sh leaves it
sql aa_restore
run aa_reset
exit $fail
