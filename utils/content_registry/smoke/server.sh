#!/bin/sh
# Content registry slice R3c, live (docs/server/content-registry.md slice 3c): item and spell edits applied while
# the server runs. Runs items_edit.sql, plays server_edit.quest (the apply, every zone took it, the new item and
# spell, the renamed item), then items_restore.sql and server_restore.quest (the deleted item and spell are retired).
#
# Usage: server.sh HOST[:PORT] USER PASS CHAR
#   MARIADB    the client command for the content database, as one string (default: mariadb). For example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   CHAR is a GM (status 255). Item 1040000 and spell 44994 must not be in their tables (retired is fine), and no content
#   row may name spell 44994 (else its retirement is refused). The restore runs even when the edit quest fails.
set -eu
[ $# -eq 4 ] || { sed -n '6,13p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

run() {
  rc=0
  timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 60 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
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
run server_edit
if ! $mariadb < "$here/items_restore.sql" > "$work/restore.out" 2>&1; then
  echo "FAIL items_restore.sql:"; sed 's/^/  /' "$work/restore.out"; exit 1
fi
run server_restore
exit $fail
