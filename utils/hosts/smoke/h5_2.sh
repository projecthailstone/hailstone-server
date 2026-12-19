#!/bin/sh
# Slice H5-2, live checks (docs/server/zone-hosts.md H5-2): thread-safe common, on the single-zone processes the
# test server runs today. Nothing here changes behaviour, so these check that nothing moved:
#   1. logs: every zone process whose log changed since the install logged "Patch [RoF2] opcodes from [" (the
#      load under call_once) and none logged "Error loading opcodes" (LogError). Needs the Info and
#      Error categories logged to file (logsys_categories log_to_file >= 1).
#   2. two zones: cap_edit.sql, h5_2_two_zones.quest (an item edit applied while qeynos2 and qeytoqrg are both up is
#      seen by both; the ack line must count 2 or more zones, all taking it), cap_restore.sql,
#      h5_2_two_zones_restore.quest.
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the quest test suite
#   (qtest.py) and the memory check (h5_2_mem.sh) are run beside this one: see zone-hosts.md H5-2 "Live".
#
# Usage: h5_2.sh HOST[:PORT] USER PASS CHAR
#   MARIADB    the client command for the content database, as one string (default: mariadb), as for
#              utils/content_registry/smoke/items.sh. Its password is the caller's business: never printed here.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   ZONE_LOGS  the zone log folder to check in step 1 (default: skip step 1), e.g. /server/logs/zone when run inside
#              the server container, or a copy of it. SINCE: only files changed in the last SINCE minutes (default 120).
#   CHAR is a GM (status 255). No other content edit may be pending (the quests apply).
set -eu
[ $# -eq 4 ] || { sed -n '2,23p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
registry=$(cd "$here/../../content_registry/smoke" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

if [ -n "${ZONE_LOGS:-}" ]; then
  files=$(find "$ZONE_LOGS" -name '*.log' -mmin "-${SINCE:-120}" 2>/dev/null || true)
  if [ -z "$files" ]; then
    echo "FAIL logs: no zone log in $ZONE_LOGS changed in the last ${SINCE:-120} minutes"
    fail=1
  else
    # Each zone process (the pid ends every one of its file names) must have logged the positive line
    # "Patch [RoF2] opcodes from [...]" in any of its files (the start-up file zone_<pid>.log normally, which
    # may be older than SINCE), and none may hold the load error (LogError since H5-2).
    pids=$(echo "$files" | sed -n 's/.*_\([0-9][0-9]*\)\.log$/\1/p' | sort -u)
    n=0 missing=""
    for pid in $pids; do
      n=$((n + 1))
      loaded=$(find "$ZONE_LOGS" -name "*_$pid.log" -exec grep -h -F 'Patch [RoF2] opcodes from [' {} + 2>/dev/null | wc -l)
      [ "$loaded" -ge 1 ] || missing="$missing $pid"
    done
    bad=$(echo "$files" | xargs grep -l 'Error loading opcodes' 2>/dev/null || true)
    if [ -n "$bad" ]; then
      echo "FAIL logs: opcode load error in:"; echo "$bad" | sed 's/^/  /'; fail=1
    elif [ "$n" -eq 0 ]; then
      echo "FAIL logs: no zone log file name ends in _<pid>.log"; fail=1
    elif [ -n "$missing" ]; then
      echo "FAIL logs: zone processes without a 'Patch [RoF2] opcodes from' line:$missing"
      echo "  (the Info category must log to file: logsys_categories Info log_to_file >= 1)"
      fail=1
    else
      echo "PASS logs: $n zone processes, each loaded the RoF2 opcodes; no opcode load error"
    fi
  fi
fi

run() {
  rc=0
  timeout 240 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 180 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
  cp "$work/$1.log" "${H5_2_LOGS:-/tmp}/h5_2_$1.log" 2>/dev/null || true
}

sql() {
  if ! $mariadb < "$registry/$1.sql" > "$work/$1.out" 2>&1; then
    echo "FAIL $1.sql:"; sed 's/^/  /' "$work/$1.out"; exit 1
  fi
}

sql cap_edit
run h5_2_two_zones
# "Content version N: X of Y zones took it": every zone took it, and there were at least two
ack=$(grep -o 'Content version [0-9]*: [0-9]* of [0-9]* zones took it' "$work/h5_2_two_zones.log" | head -1 || true)
took=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\1/p')
count=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\2/p')
if [ -n "$count" ] && [ "$count" -ge 2 ] && [ "$took" = "$count" ]; then
  echo "PASS two zones: $ack"
else
  fail=1
  echo "FAIL two zones: ${ack:-no ack line in the log} (want X of Y with X = Y >= 2)"
fi
sql cap_restore
run h5_2_two_zones_restore
exit $fail
