#!/bin/sh
# Slice D5-9, the fsync measurement (docs/server/hot-patch-ops.md 12.2): what strict durability costs on this
# machine, as commit latency and as zone tick time. Run on the host (it uses `docker exec`), not in a container.
#
#   d5_9_fsync.sh commit [N]       N single-row autocommit INSERTs (default 2000) in a scratch schema, timed one by one
#                                  inside MariaDB: prints the settings, then avg, p50, p99 and max per commit in us. The
#                                  scratch schema is dropped afterwards
#   d5_9_fsync.sh compare [N]      `commit` with today's settings, then with innodb_flush_log_at_trx_commit=1 (dynamic,
#                                  no restart), and when the binary log is on also with sync_binlog 0 and 1; then puts
#                                  every setting back as it was (also on Ctrl-C). Before the owner's restart this is the
#                                  live measurement of =1; after it, the binary log's share
#   d5_9_fsync.sh set-flush 1|2    sets innodb_flush_log_at_trx_commit for a tick-time window (prints the old value;
#                                  SET GLOBAL lasts until the next restart, and after the restart db-main.cnf says 1)
#   d5_9_fsync.sh ticks [--from 'MM-DD-YYYY HH:MM:SS'] [--to ...] FILE|DIR...
#                                  per zone, from the HS_TICK lines of zone logs (zone/tick_stats.h; the zone runs with
#                                  HS_TICK_STATS=<seconds>): periods, ticks, avg_us weighted by ticks, the median and
#                                  the largest period p99_us, and max_us. --from/--to keep the lines of a window (the
#                                  log's own timestamps)
#
#   DB_CONTAINER   the MariaDB container (default hailstorm-db); its MARIADB_ROOT_PASSWORD is used inside it, never
#                  printed
#   PROBE_SCHEMA   the scratch schema (default hs_fsync_probe)
#
# A tick window, for example: start a static zone with HS_TICK_STATS=60 and run the live smoke set against it for 10
# minutes with today's setting; `set-flush 1`; 10 more minutes; `set-flush 2` (or leave it at 1 when the owner keeps
# it); then `ticks --from ... --to ...` for each window. The record goes in hot-patch-ops.md 12.2.1.
set -eu
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
PROBE_SCHEMA=${PROBE_SCHEMA:-hs_fsync_probe}

usage() { sed -n '2,29p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
cmd=$1; shift

root_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}

var() { echo "SELECT @@GLOBAL.$1;" | root_sql; }

settings() {
  echo "SELECT CONCAT('innodb_flush_log_at_trx_commit=', @@GLOBAL.innodb_flush_log_at_trx_commit, ' sync_binlog=',
    @@GLOBAL.sync_binlog, ' log_bin=', @@GLOBAL.log_bin, ' binlog_format=', @@GLOBAL.binlog_format,
    ' max_connections=', @@GLOBAL.max_connections);" | root_sql
}

commit_probe() {
  n=${1:-2000}
  case "$n" in ''|*[!0-9]*) echo "N must be a number" >&2; exit 2 ;; esac
  # The timings go to a TEMPORARY MEMORY table: no fsync, and with binlog_format ROW not in the binary log, so only
  # the probe's own INSERTs pay. SYSDATE(6) is the real time (NOW() is the statement's start).
  root_sql <<EOF
CREATE DATABASE IF NOT EXISTS \`$PROBE_SCHEMA\`;
USE \`$PROBE_SCHEMA\`;
CREATE OR REPLACE TABLE probe (id int unsigned NOT NULL AUTO_INCREMENT PRIMARY KEY, v int NOT NULL) ENGINE=InnoDB;
CREATE TEMPORARY TABLE timings (us int unsigned NOT NULL) ENGINE=MEMORY;
DELIMITER //
CREATE OR REPLACE PROCEDURE run_probe(n INT)
BEGIN
  DECLARE i INT DEFAULT 0;
  DECLARE t0 DATETIME(6);
  WHILE i < n DO
    SET t0 = SYSDATE(6);
    INSERT INTO probe (v) VALUES (i);
    INSERT INTO timings VALUES (TIMESTAMPDIFF(MICROSECOND, t0, SYSDATE(6)));
    SET i = i + 1;
  END WHILE;
END//
DELIMITER ;
SET autocommit = 1;
CALL run_probe($n);
SELECT CONCAT('commits=', COUNT(*), ' avg_us=', ROUND(AVG(us), 1), ' max_us=', MAX(us)) FROM timings;
SELECT CONCAT('p50_us=', MAX(IF(rn = CEIL(0.50 * c), us, NULL)), ' p99_us=', MAX(IF(rn = CEIL(0.99 * c), us, NULL)))
  FROM (SELECT us, ROW_NUMBER() OVER (ORDER BY us) AS rn, COUNT(*) OVER () AS c FROM timings) x;
DROP DATABASE \`$PROBE_SCHEMA\`;
EOF
}

measure() {
  label=$1 n=$2
  s=$(settings)
  r=$(commit_probe "$n" | tr '\n' ' ')
  echo "$label: $s: $r"
}

case "$cmd" in
  commit)
    measure "now" "${1:-2000}"
    ;;
  compare)
    n=${1:-2000}
    old_flush=$(var innodb_flush_log_at_trx_commit)
    old_sync=$(var sync_binlog)
    log_bin=$(var log_bin)
    restore() {
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = $old_flush; SET GLOBAL sync_binlog = $old_sync;" | root_sql
      echo "restored: $(settings)"
    }
    trap restore EXIT
    trap 'exit 130' INT TERM
    measure "as today" "$n"
    if [ "$log_bin" = 1 ]; then
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = 1; SET GLOBAL sync_binlog = 0;" | root_sql
      measure "flush=1 sync_binlog=0" "$n"
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = 1; SET GLOBAL sync_binlog = 1;" | root_sql
      measure "flush=1 sync_binlog=1" "$n"
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = 2; SET GLOBAL sync_binlog = 0;" | root_sql
      measure "flush=2 sync_binlog=0" "$n"
    else
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = 1;" | root_sql
      measure "flush=1 (no binary log yet)" "$n"
      echo "SET GLOBAL innodb_flush_log_at_trx_commit = 2;" | root_sql
      measure "flush=2 (no binary log yet)" "$n"
    fi
    ;;
  set-flush)
    [ $# -eq 1 ] && { [ "$1" = 1 ] || [ "$1" = 2 ]; } || usage
    echo "was: $(settings)"
    echo "SET GLOBAL innodb_flush_log_at_trx_commit = $1;" | root_sql
    echo "now: $(settings) at $(date '+%m-%d-%Y %H:%M:%S')"
    ;;
  ticks)
    from="" to=""
    while [ $# -gt 0 ]; do
      case "$1" in
        --from) from=$2; shift 2 ;;
        --to) to=$2; shift 2 ;;
        *) break ;;
      esac
    done
    [ $# -ge 1 ] || usage
    for f in "$@"; do
      if [ -d "$f" ]; then cat "$f"/*.log 2>/dev/null || true; else cat "$f"; fi
    done | grep -h 'HS_TICK zone=' | awk -v from="$from" -v to="$to" '
      # [MM-DD-YYYY HH:MM:SS] -> YYYYMMDDHHMMSS
      function key(t,   d) { d = t; gsub(/[^0-9]/, "", d); return substr(d, 5, 4) substr(d, 1, 4) substr(d, 9) }
      BEGIN { kf = from == "" ? "" : key(from); kt = to == "" ? "" : key(to) }
      {
        ts = substr($0, 2, 19); k = key(ts)
        if (kf != "" && k < kf) next
        if (kt != "" && k > kt) next
        z = ""; t = 0; a = 0; m = 0; p = -1
        for (i = 1; i <= NF; i++) {
          split($i, kv, "=")
          if (kv[1] == "zone") z = kv[2]
          else if (kv[1] == "ticks") t = kv[2]
          else if (kv[1] == "avg_us") a = kv[2]
          else if (kv[1] == "max_us") m = kv[2]
          else if (kv[1] == "p99_us") p = kv[2]
        }
        if (z == "" || z == "-" || t == 0) next
        zones[z] = 1; n[z]++; ticks[z] += t; sum[z] += t * a
        if (m > mx[z]) mx[z] = m
        if (p >= 0) { np[z]++; ps[z, np[z]] = p; if (p > pmax[z]) pmax[z] = p }
      }
      END {
        found = 0
        for (z in zones) {
          found = 1
          med = "-"
          if (np[z] > 0) {
            # insertion sort of the period p99s
            for (i = 2; i <= np[z]; i++) { v = ps[z, i]; j = i - 1; while (j > 0 && ps[z, j] > v) { ps[z, j + 1] = ps[z, j]; j-- } ps[z, j + 1] = v }
            med = ps[z, int((np[z] + 1) / 2)]
          }
          printf "%s periods=%d ticks=%d avg_us=%.1f p99_us_median=%s p99_us_max=%s max_us=%d\n", z, n[z], ticks[z],
            sum[z] / ticks[z], med, (np[z] > 0 ? pmax[z] : "-"), mx[z]
        }
        if (!found) { print "no HS_TICK lines (run the zone with HS_TICK_STATS=60)"; exit 2 }
      }'
    ;;
  *) usage ;;
esac
