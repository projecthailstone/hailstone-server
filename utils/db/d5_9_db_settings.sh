#!/bin/sh
# Slice D5-9, db-main's settings on the test server (docs/server/hot-patch-ops.md 12.2; owner answer 4.27, strict
# durability now). Run on the host.
#
#   d5_9_db_settings.sh install TEST_SERVER_DIR
#       copies db-main.cnf to TEST_SERVER_DIR/db/db-main.cnf and docker-compose.db-main.yml to
#       TEST_SERVER_DIR/docker-compose.override.yml (refuses to overwrite a different override). Changes nothing that
#       runs: the settings wait for the restart. `docker compose config` in TEST_SERVER_DIR shows the result.
#   d5_9_db_settings.sh restart TEST_SERVER_DIR
#       THE OWNER'S WINDOW: recreates the db container with the settings (`docker compose up -d db`), which restarts
#       MariaDB: world, zones, login and hs-control lose their connections for the restart (about 30-60 s with a 1G
#       buffer pool) and reconnect. Players in zones see the "world server connection lost" message at worst; run it
#       with nobody on, or announced. Waits for the container to be healthy, then runs `verify`.
#   d5_9_db_settings.sh verify
#       reads the live values and compares them with db-main.cnf's; exit 1 on a difference. Before the restart only
#       the dynamic ones can already match.
#   d5_9_db_settings.sh rollback TEST_SERVER_DIR
#       removes the override (only when it is still the one install copied; a hand-edited one stops it) and the
#       cnf and recreates db as before (flush 2, no binary log); the hst-db-binlog
#       volume is kept (`docker volume rm hailstorm-test_hst-db-binlog` removes it).
#
#   DB_CONTAINER  default hailstorm-db
set -eu
here=$(cd "$(dirname "$0")" && pwd)
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}

usage() { sed -n '2,23p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
cmd=$1; shift

root_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}

# name=value per line, from db-main.cnf, with the units MariaDB reports (256M -> bytes, 0/1 -> OFF/ON for booleans)
expected() {
  sed -n 's/^\([a-z_]*\)[ \t]*=[ \t]*\([^ \t#]*\).*/\1 \2/p' "$here/db-main.cnf" | while read -r k v; do
    case "$k" in log_bin_index) continue ;; esac
    case "$v" in *M) v=$(( ${v%M} * 1048576 )) ;; esac
    echo "$k $v"
  done
}

verify() {
  fail=0
  while read -r k want; do
    case "$k" in
      log_bin) have=$(echo "SELECT @@GLOBAL.log_bin_basename;" | root_sql); want_cmp=$want ;;
      *) have=$(echo "SELECT @@GLOBAL.$k;" | root_sql); want_cmp=$want ;;
    esac
    # booleans read back as 0/1 or OFF/ON
    case "$have:$want_cmp" in
      ON:1|OFF:0|1:ON|0:OFF) have=$want_cmp ;;
    esac
    if [ "$have" = "$want_cmp" ]; then
      echo "ok   $k = $have"
    else
      echo "DIFF $k = $have (db-main.cnf: $want_cmp)"
      fail=1
    fi
  done <<EOF
$(expected)
EOF
  flush=$(echo "SELECT @@GLOBAL.innodb_flush_log_at_trx_commit;" | root_sql)
  if [ "$(echo "SELECT @@GLOBAL.log_bin;" | root_sql)" = 1 ]; then
    echo "binary logs: $(echo "SHOW BINARY LOGS;" | root_sql | wc -l) file(s); gtid_binlog_pos=$(echo "SELECT @@GLOBAL.gtid_binlog_pos;" | root_sql)"
  else
    echo "binary log: off"
  fi
  [ "$fail" = 0 ] && echo "PASS db-main settings (innodb_flush_log_at_trx_commit=$flush)" || echo "FAIL db-main settings differ"
  return "$fail"
}

case "$cmd" in
  install)
    [ $# -eq 1 ] || usage
    dir=$1
    [ -f "$dir/docker-compose.yml" ] || { echo "no $dir/docker-compose.yml" >&2; exit 1; }
    if [ -f "$dir/docker-compose.override.yml" ] && ! cmp -s "$dir/docker-compose.override.yml" "$here/docker-compose.db-main.yml"; then
      echo "$dir/docker-compose.override.yml exists and differs: merge $here/docker-compose.db-main.yml into it by hand" >&2
      exit 1
    fi
    mkdir -p "$dir/db"
    cp "$here/db-main.cnf" "$dir/db/db-main.cnf"
    chmod 644 "$dir/db/db-main.cnf" # MariaDB ignores a world-writable config file
    cp "$here/docker-compose.db-main.yml" "$dir/docker-compose.override.yml"
    (cd "$dir" && docker compose config --quiet) && echo "installed; nothing restarted. The owner runs: $0 restart $dir"
    ;;
  restart)
    [ $# -eq 1 ] || usage
    dir=$1
    [ -f "$dir/docker-compose.override.yml" ] || { echo "run install first" >&2; exit 1; }
    (cd "$dir" && docker compose up -d db)
    i=0
    while [ "$(docker inspect -f '{{.State.Health.Status}}' "$DB_CONTAINER")" != healthy ]; do
      i=$((i + 1)); [ "$i" -le 120 ] || { echo "FAIL $DB_CONTAINER not healthy after 240 s: docker logs $DB_CONTAINER" >&2; exit 1; }
      sleep 2
    done
    verify
    ;;
  verify)
    verify
    ;;
  rollback)
    [ $# -eq 1 ] || usage
    dir=$1
    # only the override install copied: one edited by hand (other services merged in) is the operator's to change
    if [ -f "$dir/docker-compose.override.yml" ] && ! cmp -s "$dir/docker-compose.override.yml" "$here/docker-compose.db-main.yml"; then
      echo "$dir/docker-compose.override.yml differs from $here/docker-compose.db-main.yml (edited by hand?): take the" >&2
      echo "db-main parts out of it by hand, remove $dir/db/db-main.cnf, then: cd $dir && docker compose up -d db" >&2
      exit 1
    fi
    rm -f "$dir/docker-compose.override.yml" "$dir/db/db-main.cnf"
    (cd "$dir" && docker compose up -d db)
    echo "rolled back; the binary log volume is kept"
    ;;
  *) usage ;;
esac
