#!/bin/sh
# Slice D5-9, the audit grants (docs/server/hot-patch-ops.md 12.6): makes hs_audit_log append-only for the game
# user and gives hs-control's sealer its own user. Online: no MariaDB restart, nothing else changes. Run on the host
# (it uses `docker exec`), after hs-control of this build (it reads control.sealer_credentials_file) is installed.
#
#   d5_9_grants.sh [--dry-run]
# In an unsplit database (no database.logs_schema), only the result enum is expanded in the configured Player schema;
# no grants or sealer account are changed there.
#
#   1. finds the logs schema (hailstorm.json database.logs_schema) and the game accounts: the accounts of the
#      configured game user names (`world database:grants --list-users`: eqemu_config.json's database user, and the
#      content database's when it differs) that hold a grant on the logs schema (mysql.db, mysql.tables_priv), e.g.
#      '<game-user>'@'<game-host>'; or exactly ACCOUNTS (user@host,...) when it is set. Any other account with a grant there (a backup
#      or read-only user) is named and left alone;
#   2. asks `world database:grants` for the SQL (from db_roles.cpp's kLogs): the privileged CREATE of hs_audit_log,
#      the schema REVOKE, per-table grants, SELECT and INSERT of the unsealed columns only on hs_audit_log, the
#      sealer's column grant. As root, it also expands hs_audit_log.result to include `requested` and `unknown` for durable action
#      intent rows;
#   3. checks, as root, before changing anything (also in --dry-run): no game account holds global privileges (the
#      schema REVOKE could not narrow them), and the logs schema holds no table the SQL does not grant (the game user
#      would lose it). Either stops the script;
#   4. makes the sealer user hs_sealer@'%' with a random password, or keeps the one in the sealer file
#      (hailstorm.json control.sealer_credentials_file, default hs-control/sealer.json, under SERVER_DIR, as hs-control
#      reads it; written mode 0600 inside the server container; the password is never printed);
#   5. runs it all as root in the database container, then `world database:grants --check` as the game user and, with
#      the credentials file, as the sealer. Exit 0 only when both pass.
#   --dry-run prints the accounts, the checks and the grant SQL (no password) and changes nothing.
#
# Running it again is safe (every statement can repeat). Run it after releases that change the audit table shape or
# add a logs table to kLogs.
# hs-control picks up the sealer file when it restarts; until then its sealer (the game user) is refused and rows wait
# unsealed, which is harmless: they are sealed in order once it runs as hs_sealer.
#
#   SERVER_CONTAINER  default hailstorm-server     DB_CONTAINER  default hailstorm-db
#   SERVER_DIR        default /server (inside the server container)
#   WORLD_BIN         default $SERVER_DIR/bin/world; a worktree's build works, e.g.
#                     /src/.worktrees/s5-d5-9/build/bin/world
#   SEALER_HOST       the sealer account's host part (default %)
#   ACCOUNTS          the game accounts, user@host comma separated (default: from the configured user names)
set -eu
SERVER_CONTAINER=${SERVER_CONTAINER:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
SERVER_DIR=${SERVER_DIR:-/server}
WORLD_BIN=${WORLD_BIN:-$SERVER_DIR/bin/world}
SEALER_HOST=${SEALER_HOST:-%}
ACCOUNTS=${ACCOUNTS:-}
dry=0
case "${1:-}" in
  --dry-run) dry=1 ;;
  "") ;;
  *) sed -n '2,41p' "$0" >&2; exit 2 ;;
esac

root_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}
in_server() { docker exec -w "$SERVER_DIR" "$SERVER_CONTAINER" "$@"; }

logs=$(in_server jq -r '.database.logs_schema // empty' "$SERVER_DIR/hailstorm.json")
if [ -z "$logs" ]; then
  player_schema=$(in_server jq -r '.server.database.db // empty' "$SERVER_DIR/eqemu_config.json")
  case "$player_schema" in
    "") echo "FAIL no Player database name in $SERVER_DIR/eqemu_config.json" >&2; exit 1 ;;
    *[!A-Za-z0-9_]*) echo "FAIL unexpected Player database name" >&2; exit 1 ;;
  esac
  current=$(root_sql <<EOF
SELECT COLUMN_TYPE FROM information_schema.COLUMNS
WHERE TABLE_SCHEMA = '$player_schema' AND TABLE_NAME = 'hs_audit_log' AND COLUMN_NAME = 'result';
EOF
)
  case "$current" in
    *"'requested'"*"'unknown'"*) echo "PASS unsplit audit result enum already supports requested and unknown"; exit 0 ;;
    "") echo "FAIL hs_audit_log.result is missing in the configured Player database" >&2; exit 1 ;;
  esac
  if [ "$dry" = 1 ]; then
    echo "would expand the audit result enum in the unsplit Player database"
    exit 0
  fi
  root_sql <<EOF
ALTER TABLE \`$player_schema\`.\`hs_audit_log\` MODIFY COLUMN \`result\` ENUM('ok','denied','failed','requested','unknown') NOT NULL;
EOF
  actual=$(root_sql <<EOF
SELECT COLUMN_TYPE FROM information_schema.COLUMNS
WHERE TABLE_SCHEMA = '$player_schema' AND TABLE_NAME = 'hs_audit_log' AND COLUMN_NAME = 'result';
EOF
)
  case "$actual" in
    *"'requested'"*"'unknown'"*) echo "PASS expanded audit result enum in unsplit Player database" ;;
    *) echo "FAIL audit result enum expansion did not verify" >&2; exit 1 ;;
  esac
  exit 0
fi
case "$logs" in *[!A-Za-z0-9_]*) echo "FAIL unexpected logs schema name [$logs]" >&2; exit 1 ;; esac

# the sealer's file, where hs-control looks for it (control_config.cpp ResolveUnder)
sealer_rel=$(in_server jq -r '.control.sealer_credentials_file // "hs-control/sealer.json"' "$SERVER_DIR/hailstorm.json")
case "$sealer_rel" in
  /*) SEALER_FILE=$sealer_rel ;;
  *) SEALER_FILE=$SERVER_DIR/$sealer_rel ;;
esac
case "$SEALER_FILE" in *[!A-Za-z0-9_./-]*) echo "FAIL unexpected sealer file name [$SEALER_FILE]" >&2; exit 1 ;; esac

# every account with a grant on the logs schema (root, the sealer and mariadb.sys left out)
holders=$(root_sql <<EOF
SELECT DISTINCT CONCAT(User, '@', Host) FROM (
  SELECT User, Host FROM mysql.db WHERE Db = '$logs'
  UNION SELECT User, Host FROM mysql.tables_priv WHERE Db = '$logs'
) a WHERE User NOT IN ('root', 'hs_sealer', 'mariadb.sys', '') ORDER BY 1;
EOF
)
if [ -n "$ACCOUNTS" ]; then
  accounts=$(echo "$ACCOUNTS" | tr ',' '\n' | sed '/^$/d')
else
  users=$(in_server "$WORLD_BIN" database:grants --list-users | sed -n 's/^game-user //p')
  [ -n "$users" ] || { echo "FAIL world database:grants --list-users named no user (is $WORLD_BIN this slice's build?)" >&2; exit 1; }
  accounts=$(echo "$holders" | while read -r a; do
    [ -n "$a" ] || continue
    if echo "$users" | grep -qxF -- "${a%@*}"; then echo "$a"; fi
  done)
fi
[ -n "$accounts" ] || { echo "FAIL no game account holds a grant on [$logs] (set ACCOUNTS=user@host to name it)" >&2; exit 1; }
for a in $accounts; do
  case "$a" in *@*) ;; *) echo "FAIL [$a] is not user@host" >&2; exit 1 ;; esac
  case "$a" in *[!A-Za-z0-9_.%@-]*) echo "FAIL unexpected account name [$a]" >&2; exit 1 ;; esac
done
list=$(echo "$accounts" | paste -sd, -)
others=$(echo "$holders" | grep -vxF -e "$accounts" || true)
echo "logs schema [$logs]; game accounts: $list; sealer hs_sealer@$SEALER_HOST; sealer file $SEALER_FILE"
[ -z "$others" ] || echo "WARN other accounts hold grants on [$logs] and are left alone: $(echo "$others" | paste -sd, -)"

grants=$(in_server "$WORLD_BIN" database:grants --accounts "$list" --sealer "hs_sealer@$SEALER_HOST" \
  | grep -E '^(CREATE TABLE IF NOT EXISTS|GRANT|REVOKE) ' || true)
[ -n "$grants" ] || { echo "FAIL world database:grants printed no SQL (is $WORLD_BIN this slice's build?)" >&2; exit 1; }
echo "$(echo "$grants" | wc -l) statements"

# the checks before any change: global privileges of the game accounts, and tables the SQL does not grant
pre=0
for a in $accounts; do
  global=$(echo "SELECT IFNULL(GROUP_CONCAT(PRIVILEGE_TYPE ORDER BY PRIVILEGE_TYPE), '') FROM information_schema.USER_PRIVILEGES WHERE GRANTEE = CONCAT(CHAR(39), '${a%@*}', CHAR(39), '@', CHAR(39), '${a##*@}', CHAR(39)) AND PRIVILEGE_TYPE <> 'USAGE';" | root_sql)
  if [ -n "$global" ]; then
    echo "FAIL $a holds global privileges ($global): a REVOKE on [$logs] cannot narrow them; remove them first" >&2
    pre=1
  fi
done
granted=$(echo "$grants" | sed -n "s/^GRANT .* ON \`$logs\`\.\`\([A-Za-z0-9_]*\)\` TO .*/\1/p" | sort -u)
present=$(echo "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = '$logs' ORDER BY 1;" | root_sql)
stray=$(echo "$present" | while read -r t; do
  [ -n "$t" ] || continue
  echo "$granted" | grep -qxF -- "$t" || echo "$t"
done)
if [ -n "$stray" ]; then
  echo "FAIL [$logs] holds tables outside kLogs, which the game user would lose: $(echo "$stray" | paste -sd, -); move or drop them, or grant them by hand after this script" >&2
  pre=1
fi
[ "$pre" = 0 ] || { echo "FAIL checks before applying: nothing changed" >&2; exit 1; }
echo "checks before applying: ok (no global privileges; every table in [$logs] is granted)"

if [ "$dry" = 1 ]; then
  echo "$grants"
  echo "(dry run: nothing applied)"
  exit 0
fi

# the sealer's password: the one already in the file, else a new one
if in_server test -f "$SEALER_FILE"; then
  pw=$(in_server jq -r '.password // empty' "$SEALER_FILE")
  [ -n "$pw" ] || { echo "FAIL $SEALER_FILE has no password" >&2; exit 1; }
  echo "sealer password: kept from $SEALER_FILE"
else
  pw=$(openssl rand -hex 24)
  printf '{"user": "hs_sealer", "password": "%s"}\n' "$pw" |
    docker exec -i "$SERVER_CONTAINER" sh -c "umask 077; mkdir -p '$SERVER_DIR/hs-control'; cat > '$SEALER_FILE'"
  echo "sealer password: new, written to $SEALER_FILE (0600)"
fi
case "$pw" in *[!A-Za-z0-9]*) echo "FAIL the sealer password in $SEALER_FILE must be letters and digits" >&2; exit 1 ;; esac

{
  echo "CREATE USER IF NOT EXISTS 'hs_sealer'@'$SEALER_HOST' IDENTIFIED BY '$pw';"
  echo "ALTER USER 'hs_sealer'@'$SEALER_HOST' IDENTIFIED BY '$pw';"
  echo "$grants"
  echo "ALTER TABLE \`$logs\`.\`hs_audit_log\` MODIFY COLUMN \`result\` ENUM('ok','denied','failed','requested','unknown') NOT NULL;"
} | root_sql
unset pw
echo "applied"

rc=0
out=$(in_server "$WORLD_BIN" database:grants --check --sealer-credentials "$SEALER_FILE" 2>&1) || rc=$?
echo "$out" | grep -E '^(game user|sealer) |database:grants' || true
if [ "$rc" = 0 ]; then
  echo "PASS grants (restart hs-control so its sealer connects as hs_sealer)"
else
  echo "FAIL grants check (exit $rc)"
  exit 1
fi
