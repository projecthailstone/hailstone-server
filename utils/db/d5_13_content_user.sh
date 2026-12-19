#!/bin/sh
# Slice D5-13, the content reader (docs/server/hot-patch-ops.md 12.7): a database user that may only SELECT the
# content tables, for content_db's reads (database.content_reads, mode check or replica). Online: no restart, no other
# user or grant changes. Run on the host (it uses `docker exec`), after world of this build is installed (or WORLD_BIN
# names a build that has `database:content-reader`).
#
#   d5_13_content_user.sh apply [--dry-run]   make (or refresh) the user on the primary and its credentials file
#   d5_13_content_user.sh check               world database:content-reader --check with the file
#   d5_13_content_user.sh remove              drop the user and delete the file
#
#   apply: 1. asks `world database:content-reader --account $READER@$READER_HOST` for the SQL: SELECT on each content
#             table (hs::db::content_reads::ReaderTables()) that exists in the content schema, nothing else;
#          2. makes the user with a random password, or keeps the one in the credentials file;
#          3. runs it as root in the database container (REVOKE ALL first, so a table taken off the list loses its
#             grant), writes the file (mode 0600 inside the server container; the password is never printed);
#          4. runs the check: a content table is readable, account and character_data are refused.
#          --dry-run prints the SQL (no password) and changes nothing. Running it again is safe.
#
#   The file is $SERVER_DIR/$FILE: {"user", "password"} (host, port and database default to the content database's),
#   the file database.content_reads.credentials_file names (default content-reads.json). d5_13_replica.sh writes its
#   own file for the replica (host hs-content-replica).
#
#   SERVER_CONTAINER  default hailstorm-server     DB_CONTAINER  default hailstorm-db
#   SERVER_DIR        default /server (inside the server container)
#   WORLD_BIN         default $SERVER_DIR/bin/world, e.g. /src/.worktrees/s5-d5-13/build/bin/world
#   READER            default hs_content_ro        READER_HOST   default %
#   FILE              default content-reads.json (relative to SERVER_DIR)
set -eu
SERVER_CONTAINER=${SERVER_CONTAINER:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
SERVER_DIR=${SERVER_DIR:-/server}
WORLD_BIN=${WORLD_BIN:-$SERVER_DIR/bin/world}
READER=${READER:-hs_content_ro}
READER_HOST=${READER_HOST:-%}
FILE=${FILE:-content-reads.json}
case "$READER$READER_HOST" in *[!A-Za-z0-9_.%-]*) echo "FAIL unexpected reader account [$READER@$READER_HOST]" >&2; exit 2 ;; esac
case "$FILE" in /*|*..*|*[!A-Za-z0-9_./-]*) echo "FAIL FILE must be a plain name under SERVER_DIR [$FILE]" >&2; exit 2 ;; esac
CREDS=$SERVER_DIR/$FILE

root_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}
in_server() { docker exec -w "$SERVER_DIR" "$SERVER_CONTAINER" "$@"; }

cmd=${1:-}
dry=0
[ "${2:-}" = "--dry-run" ] && dry=1

case "$cmd" in
apply)
  grants=$(in_server "$WORLD_BIN" database:content-reader --account "$READER@$READER_HOST" | grep -E '^GRANT SELECT ON ' || true)
  [ -n "$grants" ] || { echo "FAIL world database:content-reader printed no grant (is $WORLD_BIN this slice's build?)" >&2; exit 1; }
  missing=$(in_server "$WORLD_BIN" database:content-reader --account "$READER@$READER_HOST" | sed -n 's/^-- not granted (missing): //p' | paste -sd, -)
  echo "reader $READER@$READER_HOST: $(echo "$grants" | wc -l) content tables"
  [ -z "$missing" ] || echo "note: not in this schema, not granted: $missing"
  if [ "$dry" = 1 ]; then
    echo "$grants"
    echo "(dry run: nothing applied)"
    exit 0
  fi
  if in_server test -f "$CREDS"; then
    pw=$(in_server jq -r '.password // empty' "$CREDS")
    [ -n "$pw" ] || { echo "FAIL $CREDS has no password" >&2; exit 1; }
    echo "password: kept from $CREDS"
  else
    pw=$(openssl rand -hex 24)
    printf '{"user": "%s", "password": "%s"}\n' "$READER" "$pw" |
      docker exec -i "$SERVER_CONTAINER" sh -c "umask 077; cat > '$CREDS'"
    echo "password: new, written to $CREDS (0600)"
  fi
  case "$pw" in *[!A-Za-z0-9]*) echo "FAIL the password in $CREDS must be letters and digits" >&2; exit 1 ;; esac
  {
    echo "CREATE USER IF NOT EXISTS '$READER'@'$READER_HOST' IDENTIFIED BY '$pw';"
    echo "ALTER USER '$READER'@'$READER_HOST' IDENTIFIED BY '$pw';"
    echo "REVOKE ALL PRIVILEGES, GRANT OPTION FROM '$READER'@'$READER_HOST';"
    echo "$grants"
  } | root_sql
  unset pw
  echo "applied"
  exec "$0" check
  ;;
check)
  in_server "$WORLD_BIN" database:content-reader --check --credentials "$CREDS"
  ;;
remove)
  echo "DROP USER IF EXISTS '$READER'@'$READER_HOST';" | root_sql
  in_server rm -f "$CREDS"
  echo "removed $READER@$READER_HOST and $CREDS"
  ;;
*)
  sed -n '2,30p' "$0" >&2
  exit 2
  ;;
esac
