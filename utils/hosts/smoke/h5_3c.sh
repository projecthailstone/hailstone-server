#!/bin/sh
# Slice H5-3c, live checks (docs/server/zone-hosts.md H5-3c): DB connections per thread. `database` and
# `content_db` are thread_local (one set per zone thread), and the host part has its own connections for the log
# settings, player event settings, the migration check, the profanity list and the quest script store
# (zone/zone_db.h). On today's single-zone processes the zone thread is the main thread, so these check that
# nothing changed and that each process now holds its host connection beside its zone connection:
#   1. logs (ZONE_LOGS set): no zone log changed in the window holds a crash ("[Crash]" lines) or "Cannot continue
#      without", and the zones of the window logged both connections ("Connected to database [host]" and
#      "Connected to database [default]"; when the file logs lack them, as they do where the file log starts with the
#      DB's log settings, each running zone process must hold 2 or more TCP sessions to the DB port, counted with
#      `docker exec HSC_CONTAINER`, default hailstorm-server), and none warned that the DB server is near max_connections ("[host] The
#      DB server has").
#   2. ZONE_BIN set (inside the server container): `zone tests:zone-threads` passes (H5-3a's and H5-3b's checks
#      and H5-3c's: two zone threads connect their own sessions at once, content_db on its thread's session, one
#      host connection, mysql_thread_init/end per thread, the unit options on a zone thread's own session, and a
#      zone thread's QuestParserCollection::ReloadQuests loading the script store through the host's content
#      connection).
#   3. h5_3c.quest: login, zone through 5 zones (and back), #reload quest, #reload logs, rules, a spawned NPC.
#   4. SQL set: player events were written for CHAR during the quest (GM_COMMAND or ZONING rows in the logs
#      schema's player_event_logs, when either event is enabled), and the DB user's sessions stay under 80 % of
#      max_connections (each zone process now holds 2 sessions, 3 with a separate content server).
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the content feed smoke
#   (utils/content_feed/smoke: feed_edit.quest and feed_restore.quest with their SQL) and the quest test suite
#   (qtest.py) run beside this one; DbcoreThreadLiveTest is h5_3c_db_threads.sh.
#
# Usage: h5_3c.sh HOST[:PORT] USER PASS CHAR
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   ZONE_LOGS  the zone log folder to check in step 1 (default: skip), e.g. /server/logs/zone inside the server
#              container. SINCE: only files changed in the last SINCE minutes (default 120).
#   ZONE_BIN   the zone binary for step 2 (default: skip), run from /server, e.g. /server/bin/zone.
#   SQL        step 4 (default: skip): runs SQL from its stdin with read access to every schema (never printed),
#              e.g. 'docker exec -i <db-container> mariadb -uroot -p<pass>'. PLAYER_SCHEMA (default peq),
#              LOGS_SCHEMA (default peq_logs), DB_USER (the server's DB user, required with SQL).
#   H5_3C_LOGS where the quest's log is copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,33p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }

if [ -n "${ZONE_LOGS:-}" ]; then
  files=$(find "$ZONE_LOGS" -name '*.log' -mmin "-${SINCE:-120}" 2>/dev/null || true)
  if [ -z "$files" ]; then
    echo "FAIL logs: no zone log in $ZONE_LOGS changed in the last ${SINCE:-120} minutes"
    fail=1
  else
    crashed=$(echo "$files" | xargs grep -l -e '\[Crash\]' -e 'Cannot continue without' 2>/dev/null || true)
    if [ -n "$crashed" ]; then
      echo "FAIL logs: crash or connection failure lines in:"; echo "$crashed" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no crash or connection failure line in the zone logs of the window"
    fi
    hosts=$(echo "$files" | xargs grep -l 'Connected to database \[host\]' 2>/dev/null | wc -l)
    zones=$(echo "$files" | xargs grep -l 'Connected to database \[default\]' 2>/dev/null | wc -l)
    if [ "$hosts" -gt 0 ] && [ "$zones" -gt 0 ]; then
      echo "PASS logs: $hosts zone logs show the host connection, $zones the zone connection"
    else
      # Both connections open before the log settings are read from the DB, so a zone whose file log starts with
      # those settings (the test server's) never writes these lines, and its stdout is /dev/null. Then each running
      # zone process's own TCP sessions to the DB port are counted in the server container instead: 2 or more each.
      counts=$(docker exec "${HSC_CONTAINER:-hailstorm-server}" sh -c '
        for p in $(pgrep -x zone); do
          n=0
          for i in $(ls -l /proc/$p/fd 2>/dev/null | grep -o "socket:\[[0-9]*\]" | grep -o "[0-9]*"); do
            awk -v i="$i" -v port="$(printf %04X "${DB_PORT:-3306}")" \
              "\$10==i && substr(\$3, index(\$3, \":\")+1)==port {f=1} END {exit !f}" /proc/net/tcp /proc/net/tcp6 \
              && n=$((n+1))
          done
          echo "$p $n"
        done' 2>/dev/null || true)
      total=$(printf '%s\n' "$counts" | grep -c . || true)
      short=$(printf '%s\n' "$counts" | awk 'NF==2 && $2<2' | wc -l)
      if [ "$total" -gt 0 ] && [ "$short" -eq 0 ]; then
        echo "PASS connections: no connection lines in the file logs (they come before the log settings); each of" \
          "$total zone processes holds 2 or more DB sessions"
      else
        echo "FAIL logs: host connection lines $hosts, zone connection lines $zones; zone processes $total, with fewer" \
          "than 2 DB sessions $short"; fail=1
      fi
    fi
    near=$(echo "$files" | xargs grep -l 'The DB server has .* sessions of max_connections' 2>/dev/null || true)
    if [ -n "$near" ]; then
      echo "FAIL logs: a zone warned that the DB is near max_connections (D5-9's 500 applied?):"
      echo "$near" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no zone warned about max_connections"
    fi
  fi
fi

if [ -n "${ZONE_BIN:-}" ]; then
  if (cd /server && "$ZONE_BIN" tests:zone-threads) > "$work/zone_threads.log" 2>&1; then
    echo "PASS zone tests:zone-threads: $(tail -1 "$work/zone_threads.log")"
  else
    fail=1
    echo "FAIL zone tests:zone-threads:"; tail -25 "$work/zone_threads.log" | sed 's/^/  /'
  fi
fi

player=${PLAYER_SCHEMA:-peq} logs=${LOGS_SCHEMA:-peq_logs} db_user=${DB_USER:-}
start=""
if [ -n "${SQL:-}" ]; then
  : "${db_user:?set DB_USER when SQL is configured}"
  for s in "$player" "$logs" "$db_user"; do
    case $s in *[!A-Za-z0-9_]*) echo "PLAYER_SCHEMA, LOGS_SCHEMA and DB_USER must be letters, digits and _"; exit 2;; esac
  done
  start=$(sql "SELECT NOW()")
fi

rc=0
timeout 300 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 240 --quest "$here/h5_3c.quest" \
  > "$work/h5_3c.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/h5_3c.log" | tail -1)
if [ "$rc" = 0 ]; then
  echo "PASS h5_3c: ${summary#QUEST SUMMARY: }"
else
  fail=1
  echo "FAIL h5_3c: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/h5_3c.log" | sed 's/^/  /'
fi
cp "$work/h5_3c.log" "${H5_3C_LOGS:-/tmp}/h5_3c.log" 2>/dev/null || true

if [ -n "${SQL:-}" ]; then
  esc=$(printf '%s' "$char" | sed "s/'/''/g")
  enabled=$(sql "SELECT COUNT(*) FROM \`$logs\`.player_event_log_settings WHERE id IN (1, 2) AND event_enabled = 1")
  if [ "${enabled:-0}" -eq 0 ]; then
    echo "SKIP player events: neither GM_COMMAND (1) nor ZONING (2) is enabled in player_event_log_settings"
  else
    sleep 15 # world writes its batch on a timer
    rows=$(sql "SELECT COUNT(*) FROM \`$logs\`.player_event_logs e JOIN \`$player\`.character_data c ON c.id = e.character_id WHERE c.name = '$esc' AND e.event_type_id IN (1, 2) AND e.created_at >= '$start'")
    if [ "${rows:-0}" -gt 0 ]; then
      echo "PASS player events: $rows GM_COMMAND/ZONING rows for $char since $start"
    else
      echo "FAIL player events: no GM_COMMAND/ZONING row for $char since $start"; fail=1
    fi
  fi
  sessions=$(sql "SELECT COUNT(*) FROM information_schema.processlist WHERE user = '$db_user'")
  max=$(sql "SELECT @@max_connections")
  if [ "$((sessions * 100))" -lt "$((max * 80))" ]; then
    echo "PASS connections: $sessions sessions of $db_user, max_connections $max"
  else
    echo "FAIL connections: $sessions sessions of $db_user, max_connections $max (over 80 %: D5-9's 500 applied?)"
    fail=1
  fi
fi
exit $fail
