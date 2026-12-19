#!/bin/sh
# Client policy with C1, live (docs/server/hailstone-native.md section 1 and 4, slice N8c): plays
# policy_c1{,_restore}.quest with a Hailstone playprobe built with C1 (capability bit 1); prints PASS or FAIL per step.
#
# Usage: SQL='mariadb -h <host> -u <user> -p<password> <content db>' policy_c1.sh HOST[:PORT] USER PASS CHAR
#   SQL        runs the SQL on its stdin against the content database (needs CREATE and DROP for the backup table)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHAR is a GM (status 255) in qeynos2. World:ContentFeed must be on. Step 1 (policy_edit.sql, N8a's): the edits
#   are not seen until #content apply, then the client plays by them without zoning; the status is still 255
#   after 90 s idle and after a zone. Step 2 (policy_restore.sql): the policy as it was. Needs the N0 verbs
#   expect-rule, expect-policy, expect-no-policy and expect-account-status.
#   The file fallback (C1 with World:ContentFeed off: the hailstone.cfg in client_files is played) needs a world
#   restart and is checked by hand: playprobe's log shows "no fed policy; using the server's files".
set -u
[ $# -eq 4 ] && [ -n "${SQL:-}" ] || { sed -n '4,15p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
logs=${POLICY_LOGS:-/tmp}
# an empty server-files folder: map.vanilla is a saved profile's rule, read only with --server-files (a transient
# login reads commands, TLOs, fast camp and [qol] only)
files=$(mktemp -d)
trap 'rmdir "$files"' EXIT
fail=0
step() { # step SQLFILE QUEST
  if ! sh -c "$SQL" <"$here/$1" >"$logs/policy_c1_sql.log" 2>&1; then
    echo "FAIL $1: the SQL failed"; cat "$logs/policy_c1_sql.log"; fail=1; return
  fi
  name=${2%.quest}
  rc=0
  timeout 330 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 300 --server-files "$files" --quest "$here/$2" >"$logs/$name.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$logs/$name.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $name: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $name: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$logs/$name.log" | sed 's/^/  /'
  fi
}
step policy_edit.sql policy_c1.quest
step policy_restore.sql policy_c1_restore.quest
exit $fail
