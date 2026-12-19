#!/bin/sh
# Client policy, live (docs/server/hailstone-native.md section 1, slice N8a): edits hs_client_policy with SQL and
# plays policy{,_bad,_unknown,_restore}.quest in turn with Hailstone's playprobe; prints PASS or FAIL for each step.
#
# Usage: SQL='mariadb -h <host> -u <user> -p<password> <content db>' policy.sh HOST[:PORT] USER PASS CHAR
#   SQL        runs the SQL on its stdin against the content database (needs CREATE and DROP for the backup table)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHAR is a GM (status 255). The steps: unapplied edits unseen, then applied live; a bad value refused with the
#   policy kept; an unknown key applied with a warning; the policy put back as it was (policy_restore.sql restores
#   the copy policy_edit.sql took). The last step's expect-no-policy lines assume the policy held neither key before.
#   Needs the N0 verbs expect-policy and expect-no-policy.
set -u
[ $# -eq 4 ] && [ -n "${SQL:-}" ] || { sed -n '4,13p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
logs=${POLICY_LOGS:-/tmp}
fail=0
step() { # step SQLFILE QUEST
  if ! sh -c "$SQL" <"$here/$1" >"$logs/policy_sql.log" 2>&1; then
    echo "FAIL $1: the SQL failed"; cat "$logs/policy_sql.log"; fail=1; return
  fi
  name=${2%.quest}
  rc=0
  timeout 200 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 --quest "$here/$2" >"$logs/$name.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$logs/$name.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $name: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $name: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$logs/$name.log" | sed 's/^/  /'
  fi
}
step policy_edit.sql policy.quest
step policy_bad.sql policy_bad.quest
step policy_unknown.sql policy_unknown.quest
step policy_restore.sql policy_restore.quest
exit $fail
