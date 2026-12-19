#!/bin/sh
# Slice D5-13's throwaway content replica (docs/server/hot-patch-ops.md 12.7): a MariaDB container replicating the
# primary's game schema by GTID, on the primary's Docker network, for the live test of content reads from a replica
# (d5_13_content_reads.sh). Nothing of the running server reads from it unless a zone is started with
# HS_CONTENT_READS (or hailstorm.json's database.content_reads) pointing at it. Run on the host.
#
#   d5_13_replica.sh up        make it: needs the primary's binary log (D5-9's db-main.cnf: log_bin, gtid_strict_mode,
#                              server_id; `SELECT @@log_bin` must be 1). Makes the replication user hs_repl on the
#                              primary, starts container $REPLICA (mariadb:11.8, server_id 2, read_only, replicating
#                              only $SCHEMA.%), loads a --single-transaction --gtid dump of $SCHEMA into it (minutes on
#                              a big player schema; the primary keeps running), starts replication, makes the content
#                              reader (same user and password as d5_13_content_user.sh's file, SELECT on the content
#                              tables only) on the replica and writes $SERVER_DIR/$FILE (host $REPLICA)
#   d5_13_replica.sh status    replication state, the replica's gtid_slave_pos and the primary's gtid_binlog_pos
#   d5_13_replica.sh pause     STOP SLAVE SQL_THREAD: the replica lags from now on (events still arrive)
#   d5_13_replica.sh resume    START SLAVE SQL_THREAD
#   d5_13_replica.sh lag <s>   pause, wait <s> seconds, resume
#   d5_13_replica.sh down      remove the container and its data, drop hs_repl on the primary, delete $FILE
#
#   SERVER_CONTAINER default hailstorm-server   DB_CONTAINER default hailstorm-db   SERVER_DIR default /server
#   REPLICA          default hs-content-replica (container and host name)
#   SCHEMA           default: eqemu_config.json's database db (peq on the test server)
#   FILE             default content-reads-replica.json (relative to SERVER_DIR)
#   PRIMARY_HOST     the primary's address on the network, default db (the compose service name)
#   WORLD_BIN        default $SERVER_DIR/bin/world (for database:content-reader)
#   READER_FILE      d5_13_content_user.sh's file, default content-reads.json: its user and password are reused
set -eu
SERVER_CONTAINER=${SERVER_CONTAINER:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
SERVER_DIR=${SERVER_DIR:-/server}
REPLICA=${REPLICA:-hs-content-replica}
FILE=${FILE:-content-reads-replica.json}
READER_FILE=${READER_FILE:-content-reads.json}
PRIMARY_HOST=${PRIMARY_HOST:-db}
WORLD_BIN=${WORLD_BIN:-$SERVER_DIR/bin/world}
IMAGE=${IMAGE:-mariadb:11.8}

in_server() { docker exec -w "$SERVER_DIR" "$SERVER_CONTAINER" "$@"; }
primary_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}
replica_sql() {
  docker exec -i "$REPLICA" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}
SCHEMA=${SCHEMA:-$(in_server jq -r '.server.database.db' "$SERVER_DIR/eqemu_config.json")}
case "$SCHEMA$REPLICA$FILE$READER_FILE$PRIMARY_HOST" in *[!A-Za-z0-9_.-]*) echo "FAIL unexpected names" >&2; exit 2 ;; esac

case "${1:-}" in
up)
  [ "$(echo 'SELECT @@log_bin;' | primary_sql)" = 1 ] ||
    { echo "FAIL the primary has no binary log (D5-9's db-main.cnf and its restart come first)" >&2; exit 1; }
  sid=$(echo 'SELECT @@server_id;' | primary_sql)
  [ "$sid" != 2 ] || { echo "FAIL the primary's server_id is 2, the replica's; set REPLICA_ID" >&2; exit 1; }
  in_server test -f "$SERVER_DIR/$READER_FILE" ||
    { echo "FAIL $SERVER_DIR/$READER_FILE missing: run d5_13_content_user.sh apply first" >&2; exit 1; }
  reader=$(in_server jq -r '.user' "$SERVER_DIR/$READER_FILE")
  reader_pw=$(in_server jq -r '.password' "$SERVER_DIR/$READER_FILE")
  case "$reader$reader_pw" in *[!A-Za-z0-9_]*) echo "FAIL unexpected reader credentials in $READER_FILE" >&2; exit 1 ;; esac
  network=$(docker inspect "$DB_CONTAINER" -f '{{range $k, $v := .NetworkSettings.Networks}}{{$k}} {{end}}' | awk '{print $1}')
  [ -n "$network" ] || { echo "FAIL no network for $DB_CONTAINER" >&2; exit 1; }
  if docker inspect "$REPLICA" >/dev/null 2>&1; then
    echo "FAIL $REPLICA exists already (d5_13_replica.sh down first)" >&2; exit 1
  fi

  repl_pw=$(openssl rand -hex 24)
  root_pw=$(openssl rand -hex 24)
  {
    echo "CREATE USER IF NOT EXISTS 'hs_repl'@'%' IDENTIFIED BY '$repl_pw';"
    echo "ALTER USER 'hs_repl'@'%' IDENTIFIED BY '$repl_pw';"
    echo "GRANT REPLICATION SLAVE ON *.* TO 'hs_repl'@'%';"
  } | primary_sql
  echo "primary: hs_repl ready (server_id $sid, network $network)"

  docker run -d --name "$REPLICA" --network "$network" --network-alias "$REPLICA" \
    -e MARIADB_ROOT_PASSWORD="$root_pw" "$IMAGE" \
    --server-id=2 --read-only=1 --skip-log-bin --replicate-wild-do-table="$SCHEMA.%" \
    --relay-log=relay --log-slave-updates=0 >/dev/null
  unset root_pw
  i=0
  until echo 'SELECT 1;' | replica_sql >/dev/null 2>&1; do
    i=$((i + 1)); [ $i -lt 60 ] || { echo "FAIL $REPLICA did not start" >&2; exit 1; }; sleep 1
  done
  echo "replica: $REPLICA up; loading $SCHEMA (a --single-transaction --gtid dump of the primary)"
  echo "CREATE DATABASE IF NOT EXISTS \`$SCHEMA\`;" | replica_sql
  docker exec "$DB_CONTAINER" sh -c "MYSQL_PWD=\"\$MARIADB_ROOT_PASSWORD\" exec mariadb-dump -uroot --single-transaction \
      --gtid --master-data=1 --routines --triggers --databases '$SCHEMA'" | replica_sql
  echo "replica: loaded; gtid_slave_pos $(echo 'SELECT @@global.gtid_slave_pos;' | replica_sql)"
  {
    echo "CHANGE MASTER TO MASTER_HOST='$PRIMARY_HOST', MASTER_PORT=3306, MASTER_USER='hs_repl', MASTER_PASSWORD='$repl_pw', MASTER_USE_GTID=slave_pos;"
    echo "START SLAVE;"
  } | replica_sql
  unset repl_pw

  grants=$(in_server "$WORLD_BIN" database:content-reader --account "$reader@%" | grep -E '^GRANT SELECT ON ' || true)
  [ -n "$grants" ] || { echo "FAIL world database:content-reader printed no grant" >&2; exit 1; }
  {
    echo "CREATE USER IF NOT EXISTS '$reader'@'%' IDENTIFIED BY '$reader_pw';"
    echo "$grants"
  } | replica_sql
  printf '{"user": "%s", "password": "%s", "host": "%s", "port": 3306, "database": "%s"}\n' \
    "$reader" "$reader_pw" "$REPLICA" "$SCHEMA" |
    docker exec -i "$SERVER_CONTAINER" sh -c "umask 077; cat > '$SERVER_DIR/$FILE'"
  unset reader_pw
  echo "replica: reader $reader made; $SERVER_DIR/$FILE written (0600)"
  sleep 2
  exec "$0" status
  ;;
status)
  echo "SHOW SLAVE STATUS\G" | docker exec -i "$REPLICA" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot' |
    grep -E 'Slave_IO_Running|Slave_SQL_Running:|Seconds_Behind_Master|Last_.*Error:|Gtid_IO_Pos'
  echo "replica gtid_slave_pos:  $(echo 'SELECT @@global.gtid_slave_pos;' | replica_sql)"
  echo "primary gtid_binlog_pos: $(echo 'SELECT @@global.gtid_binlog_pos;' | primary_sql)"
  ;;
pause)
  echo "STOP SLAVE SQL_THREAD;" | replica_sql
  echo "replica: SQL thread stopped (lagging)"
  ;;
resume)
  echo "START SLAVE SQL_THREAD;" | replica_sql
  echo "replica: SQL thread running"
  ;;
lag)
  s=${2:-3}
  case "$s" in *[!0-9]*|"") echo "lag <seconds>" >&2; exit 2 ;; esac
  "$0" pause
  sleep "$s"
  "$0" resume
  ;;
down)
  docker rm -f -v "$REPLICA" >/dev/null 2>&1 || true
  echo "DROP USER IF EXISTS 'hs_repl'@'%';" | primary_sql
  in_server rm -f "$SERVER_DIR/$FILE"
  echo "removed $REPLICA, hs_repl and $SERVER_DIR/$FILE"
  ;;
*)
  sed -n '2,29p' "$0" >&2
  exit 2
  ;;
esac
