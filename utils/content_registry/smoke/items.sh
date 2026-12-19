#!/bin/sh
# Content registry slice R4, live (docs/server/content-registry.md slice 4): items in play follow an apply.
# cap_edit.sql, items_live.quest (a worn cap renamed and its hp up by 50, in the client's copy),
# cap_restore.sql, items_live_restore.quest (the reverse), then the same with two caps on the cursor:
# cap_edit.sql, cursor_live.quest (one packet, for the front; the queued one promoted with its new data),
# cap_restore.sql, cursor_live_restore.quest.
#
# Usage: items.sh HOST[:PORT] USER PASS CHAR
#   MARIADB    the client command for the content database, as one string (default: mariadb). For example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   PLAYPROBE  the playprobe binary with slice N0's verbs (default: playprobe on PATH); EQ_GAME_DIR set as for
#              live_smoke.sh.
#   CHAR is a GM (status 255) with an empty cursor whose head slot does not hold item 1001. No other content edit may be
#   pending (the quests apply). The restore SQL and the restore quest's apply run even when an edit quest fails (each
#   restore quest applies before any check that stops it).
set -eu
[ $# -eq 4 ] || { sed -n '8,16p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

run() {
  rc=0
  timeout 180 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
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

sql() {
  if ! $mariadb < "$here/$1.sql" > "$work/$1.out" 2>&1; then
    echo "FAIL $1.sql:"; sed 's/^/  /' "$work/$1.out"; exit 1
  fi
}

sql cap_edit
run items_live
sql cap_restore
run items_live_restore
sql cap_edit
run cursor_live
sql cap_restore
run cursor_live_restore
exit $fail
