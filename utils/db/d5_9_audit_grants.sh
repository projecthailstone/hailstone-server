#!/bin/sh
# Slice D5-9, the audit log's grants tried as the restricted users themselves (docs/server/hot-patch-ops.md 12.6;
# the live half of tests/db_grants_test.h). Run inside the server container after utils/db/d5_9_grants.sh:
#
#   docker exec hailstorm-server sh /src/.worktrees/<worktree>/utils/db/d5_9_audit_grants.sh
#
# As the game user (DB_USER / DB_PASSWORD from the container's environment, host DB_HOST, default db):
#   INSERT works (one row, action d5_9.grant_test, source system: a real audit entry, sealed like any other);
#   INSERT naming seal_seq or hash, UPDATE, DELETE, ALTER and DROP are refused. Every probe is harmless had it been allowed: WHERE 1 = 0, the table's
#   comment set to what it is, and a RENAME to a new name and straight back in one statement.
# As the sealer (hailstorm.json control.sealer_credentials_file, default hs-control/sealer.json): UPDATE of seal_seq and hash allowed (WHERE 1 = 0); UPDATE of another column,
#   DELETE and INSERT refused.
# Prints PASS/FAIL per check; exit 1 when any fails. Passwords are passed in MYSQL_PWD, never printed.
#
#   SERVER_DIR  default /server     DB_HOST  default db
set -u
SERVER_DIR=${SERVER_DIR:-/server}
DB_HOST=${DB_HOST:-db}
fail=0
pass() { echo "PASS $*"; }
bad() { echo "FAIL $*"; fail=1; }

logs=$(jq -r '.database.logs_schema // empty' "$SERVER_DIR/hailstorm.json")
[ -n "$logs" ] || { echo "FAIL no database.logs_schema in $SERVER_DIR/hailstorm.json"; exit 1; }
: "${DB_USER:?DB_USER is not set (run inside the server container)}"
: "${DB_PASSWORD:?DB_PASSWORD is not set}"

game() { MYSQL_PWD="$DB_PASSWORD" mariadb -h "$DB_HOST" -u"$DB_USER" --batch --skip-column-names "$logs" -e "$1" 2>&1; }
sealer_file=$(jq -r '.control.sealer_credentials_file // "hs-control/sealer.json"' "$SERVER_DIR/hailstorm.json")
case "$sealer_file" in /*) ;; *) sealer_file=$SERVER_DIR/$sealer_file ;; esac
sealer_user=$(jq -r '.user // empty' "$sealer_file" 2>/dev/null || true)
sealer_pw=$(jq -r '.password // empty' "$sealer_file" 2>/dev/null || true)
sealer() { MYSQL_PWD="$sealer_pw" mariadb -h "$DB_HOST" -u"$sealer_user" --batch --skip-column-names "$logs" -e "$1" 2>&1; }

# allowed WHO WHAT SQL / refused WHO WHAT SQL
allowed() {
  out=$($1 "$3") && pass "$1 may $2" || bad "$1 may $2: $out"
}
refused() {
  if out=$($1 "$3"); then
    bad "$1 must not $2, but it could"
  else
    case "$out" in
      *"denied"*) pass "$1 cannot $2" ;;
      *) bad "$1 $2 failed for another reason: $out" ;;
    esac
  fi
}

comment=$(game "SELECT TABLE_COMMENT FROM information_schema.TABLES WHERE TABLE_SCHEMA = '$logs' AND TABLE_NAME = 'hs_audit_log'")

allowed game "insert" "INSERT INTO hs_audit_log (at, source, action, result, target_type, message) VALUES (NOW(6), 'system', 'd5_9.grant_test', 'ok', 'db', 'D5-9 live grant check: the game user may add a row')"
allowed game "insert requested audit result" "INSERT INTO hs_audit_log (at, source, action, result, target_type, message) VALUES (NOW(6), 'system', 'd5_9.requested_result_test', 'requested', 'db', 'D5-9 live grant check: request intent result')"
allowed game "insert unknown audit result" "INSERT INTO hs_audit_log (at, source, action, result, target_type, message) VALUES (NOW(6), 'system', 'd5_9.unknown_result_test', 'unknown', 'db', 'D5-9 live grant check: uncertain operation result')"
allowed game "select" "SELECT COUNT(*) FROM hs_audit_log"
# a row with its own seal: a forged entry, or a seal_seq the sealer could never take (the privilege check comes first)
refused game "insert seal_seq" "INSERT INTO hs_audit_log (at, source, action, result, message, seal_seq) SELECT at, source, action, result, message, seal_seq FROM hs_audit_log WHERE 1 = 0"
refused game "insert hash" "INSERT INTO hs_audit_log (at, source, action, result, message, hash) SELECT at, source, action, result, message, hash FROM hs_audit_log WHERE 1 = 0"
refused game "update" "UPDATE hs_audit_log SET message = message WHERE 1 = 0"
refused game "delete" "DELETE FROM hs_audit_log WHERE 1 = 0"
refused game "alter" "ALTER TABLE hs_audit_log COMMENT = '$comment'"
refused game "drop (rename away)" "RENAME TABLE hs_audit_log TO hs_audit_log_d5_9, hs_audit_log_d5_9 TO hs_audit_log"
# another kLogs table keeps full rights
allowed game "update player_event_logs" "UPDATE player_event_logs SET id = id WHERE 1 = 0"

if [ -z "$sealer_user" ] || [ -z "$sealer_pw" ]; then
  bad "no $sealer_file (run utils/db/d5_9_grants.sh first)"
else
  allowed sealer "select" "SELECT COUNT(*) FROM hs_audit_log"
  allowed sealer "update seal_seq and hash" "UPDATE hs_audit_log SET seal_seq = seal_seq, hash = hash WHERE 1 = 0"
  refused sealer "update message" "UPDATE hs_audit_log SET message = message WHERE 1 = 0"
  refused sealer "delete" "DELETE FROM hs_audit_log WHERE 1 = 0"
  refused sealer "insert" "INSERT INTO hs_audit_log SELECT * FROM hs_audit_log WHERE 1 = 0"
fi
unset sealer_pw
[ "$fail" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit "$fail"
