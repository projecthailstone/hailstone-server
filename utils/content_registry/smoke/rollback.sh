#!/bin/sh
# Content registry slice R6, live (docs/server/content-registry.md slice 6): undo. Runs items_edit.sql, plays
# rollback.quest (apply, then #content undo: the tables, the zones and the character's equipped item go back; the
# added item and spell are retired; #content history lists both versions). If the quest fails, items_restore.sql and
# server_restore.quest put the content back to stock by a normal apply.
#
# Usage: rollback.sh HOST[:PORT] USER PASS CHAR
#   MARIADB, PLAYPROBE, EQ_GAME_DIR as for server.sh. CHAR is a GM (status 255) on a Hailstone client build with the
#   step 4 playprobe verbs. Content history must reach back to the current content version: content history starts
#   with the first version applied by an R6 server, so run server.sh once first on a server that has never applied
#   with R6 (its two applies write the baseline and one more version). The tables must hold no unapplied edits (undo
#   refuses them; `#content check` lists any). MARIADB must reach the content database (the history checks after the
#   quest read hs_content_history and hs_content_meta).
set -eu
[ $# -eq 4 ] || { sed -n '7,15p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

run() {
  rc=0
  timeout 150 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 90 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
  cp "$work/$1.log" "${REGISTRY_LOGS:-/tmp}/registry_$1.log" 2>/dev/null || true
}

if ! $mariadb < "$here/items_edit.sql" > "$work/edit.out" 2>&1; then
  echo "FAIL items_edit.sql:"; sed 's/^/  /' "$work/edit.out"; exit 1
fi
run rollback

# The history rows in SQL (the unit tests keep history in memory): every row_data is MariaDB's COMPRESS() format and
# holds JSON, and item 1001 has an entry for the apply and one for the undo.
sql() { printf '%s\n' "$1" | $mariadb 2>&1 | tail -1; }
if [ "$fail" = 0 ]; then
  bad=$(sql "SELECT COUNT(*) FROM hs_content_history WHERE row_data IS NOT NULL AND (UNCOMPRESS(row_data) IS NULL OR NOT JSON_VALID(UNCOMPRESS(row_data)))")
  if [ "$bad" = 0 ]; then echo "PASS history rows: UNCOMPRESS() gives JSON for every row_data"
  else fail=1; echo "FAIL history rows: $bad rows whose row_data UNCOMPRESS() does not read as JSON ($bad)"; fi
  n=$(sql "SELECT COUNT(*) FROM hs_content_history h JOIN hs_content_meta m ON m.id = 1 WHERE h.domain = 16 AND h.row_key = '1001' AND h.version >= m.history_from")
  if [ "${n:-0}" -ge 2 ] 2>/dev/null; then echo "PASS history of item 1001: $n entries"
  else fail=1; echo "FAIL history of item 1001: ${n:-none} entries, expected 2 or more"; fi
  name=$(sql "SELECT JSON_VALUE(UNCOMPRESS(row_data), '\$.Name') FROM hs_content_history WHERE domain = 16 AND row_key = '1001' ORDER BY version DESC LIMIT 1")
  if [ "$name" = "Cloth Cap" ]; then echo "PASS newest history of item 1001 is the undo's Cloth Cap"
  else fail=1; echo "FAIL newest history of item 1001 is '$name', expected 'Cloth Cap'"; fi
fi
if [ "$fail" = 1 ]; then
  echo "rollback.quest failed: putting the content back to stock"
  $mariadb < "$here/items_restore.sql" > "$work/restore.out" 2>&1 || { echo "FAIL items_restore.sql:"; sed 's/^/  /' "$work/restore.out"; }
  run server_restore || true
fi
exit $fail
