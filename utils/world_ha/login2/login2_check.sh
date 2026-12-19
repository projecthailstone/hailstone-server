#!/bin/sh
# The second loginserver and [login] addresses, live (docs/server/world-ha.md section 9, slice W5-8). Runs on the
# host after login2.sh setup and run (README.md here); prints PASS or FAIL per step.
#
# Usage: SQL='mariadb -h <host> -u <user> -p<password> <content db>' login2_check.sh HOST USER PASS CHAR
#   SQL        runs the SQL on its stdin against the content database (needs CREATE and DROP for the backup table)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   LOGIN2_PORT / LOGIN1_PORT  the client ports (default 5997 / 5999).
#   CHAR is a GM (status 255) of USER. Steps:
#   1. login2      logs in through HOST:5997 (only the second loginserver listens there) and enters the world;
#   2. login1      the same through HOST:5999: the first loginserver still works beside it;
#   3. policy      [login] addresses = "HOST:5999, HOST:5997" set by SQL, applied by the GM (logged in through the
#                  second loginserver) and seen in the fed policy (domain 6) without zoning;
#   4. policy_bad  the list with an entry twice: #content apply refuses it and names login.addresses; the fed policy
#                  keeps step 3's list;
#   5. restore     the policy as it was (the step-3 backup) applied; the list is gone (assumes it was not set before).
# Steps 3 and 4 change the live hs_client_policy table, and step 4 leaves a list every #content apply refuses. The
# table is copied to hs_client_policy_login2_backup first (step 3 stops if that table exists: an earlier run did not
# restore) and is put back from it on every way out after that, a failure or an interrupt too. The restore
# ($restore_sql below) runs in one transaction, so a missing backup changes nothing. If it fails, the script says so
# and keeps the backup table: run that SQL by hand, then #content apply.
set -u
[ $# -eq 4 ] && [ -n "${SQL:-}" ] || { sed -n '4,21p' "$0"; exit 2; }
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
p1=${LOGIN1_PORT:-5999} p2=${LOGIN2_PORT:-5997}
work=$(mktemp -d)
logs=${LOGIN2_LOGS:-/tmp}
fail=0 backed_up=0 restored=0
list="$host:$p1, $host:$p2"
restore_sql='START TRANSACTION;
DELETE FROM hs_client_policy;
INSERT INTO hs_client_policy SELECT * FROM hs_client_policy_login2_backup;
COMMIT;
DROP TABLE hs_client_policy_login2_backup;'
on_exit() {
  if [ "$backed_up" = 1 ] && [ "$restored" = 0 ]; then
    if printf '%s\n' "$restore_sql" | sh -c "$SQL" >"$work/sql_restore_on_exit.log" 2>&1; then
      echo "NOTE hs_client_policy restored from the backup on exit; run #content apply to feed it"
    else
      echo "FAIL restore on exit: hs_client_policy may still hold the test list and hs_client_policy_login2_backup is"
      echo "     kept: restore by hand (see the script's header), then #content apply"
      sed 's/^/  /' "$work/sql_restore_on_exit.log"
    fi
  fi
  cp "$work"/*.log "$logs"/ 2>/dev/null
  rm -rf "$work"
}
trap on_exit EXIT
trap 'exit 130' INT TERM HUP

sql() { # sql NAME: the SQL on stdin
  if ! sh -c "$SQL" >"$work/sql_$1.log" 2>&1; then
    echo "FAIL $1: the SQL failed"; cat "$work/sql_$1.log"; fail=1; return 1
  fi
}
enter() { # enter NAME PORT: log in through HOST:PORT and enter the world as CHAR
  rc=0
  timeout 90 stdbuf -oL "$probe" "$host:$2" "$user" "$pass" --char "$char" --seconds 10 >"$work/$1.log" 2>&1 || rc=$?
  ok=$(grep -m1 '^login ok' "$work/$1.log")
  in=$(grep -m1 '^  in ' "$work/$1.log")
  if [ -n "$ok" ] && [ -n "$in" ]; then echo "PASS $1 ($host:$2): $ok;$in"; else
    fail=1; echo "FAIL $1 ($host:$2): ${ok:-no login} / ${in:-not in the world} (exit $rc)"; tail -5 "$work/$1.log" | sed 's/^/  /'; fi
}
quest() { # quest NAME: plays $work/NAME.quest through the second loginserver
  rc=0
  timeout 200 stdbuf -oL "$probe" "$host:$p2" "$user" "$pass" --char "$char" --seconds 120 --quest "$work/$1.quest" >"$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then echo "PASS $1: ${summary#QUEST SUMMARY: }"; else
    fail=1; echo "FAIL $1: ${summary:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'; fi
}
q() { printf "%s" "$1" | sed "s/'/''/g"; } # an SQL string's inside

enter login2 "$p2"
enter login1 "$p1"

sql backup <<SQL || { echo "  (if hs_client_policy_login2_backup exists, an earlier run did not restore: see the header)"; exit 1; }
-- keep the policy as it is (no IF NOT EXISTS: a backup left by an earlier run is the policy before that run)
CREATE TABLE hs_client_policy_login2_backup AS SELECT * FROM hs_client_policy;
SQL
backed_up=1
sql policy <<SQL || exit 1
-- set [login] addresses (not applied: the quest applies it)
REPLACE INTO hs_client_policy (section, name, value, updated_by) VALUES ('login', 'addresses', '$(q "$list")', 'login2 smoke');
SQL
cat >"$work/policy.quest" <<QUEST
# W5-8 step 3: the list applied and fed live
wait 3
say #content apply
wait 5
expect-chat Content applied
wait 10
expect-policy [login] addresses = $list
QUEST
quest policy

sql policy_bad <<SQL || exit 1
UPDATE hs_client_policy SET value = '$(q "$list, $host:$p2")', updated_by = 'login2 smoke' WHERE section = 'login' AND name = 'addresses';
SQL
cat >"$work/policy_bad.quest" <<QUEST
# W5-8 step 4: an entry twice is refused, by key; the fed list stays
wait 3
say #content apply
wait 5
expect-chat not applied: client policy: login.addresses
expect-policy [login] addresses = $list
QUEST
quest policy_bad

printf '%s\n' "$restore_sql" | sql restore || exit 1
restored=1
cat >"$work/restore.quest" <<QUEST
# W5-8 step 5: the policy as it was, applied
wait 3
say #content apply
wait 5
expect-chat Content applied
wait 10
expect-no-policy [login] addresses = $list
QUEST
quest restore
exit $fail
