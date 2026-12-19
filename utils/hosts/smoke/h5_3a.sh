#!/bin/sh
# Slice H5-3a, live checks (docs/server/zone-hosts.md H5-3a): the class Z core globals are thread_local, the
# zone's port is per zone (hs::zone_thread::Port), and the /find path culling gets the zone's map from the zone
# thread. On today's single-zone processes nothing may change, so these check that nothing moved:
#   1. logs (ZONE_LOGS set): every zone process that opened its network server logged a non-zero port
#      ("Starting EQ Network server on port [N]") and the same port in its "Zone server [..] listening on port [N]"
#      line, and no zone log changed in the window holds a crash ("[Crash]" lines).
#   2. h5_3a_zones.quest: zone through five zones, then a path packet through the off-thread task
#      ("Too few points").
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the quest test suite (qtest.py)
#   and `zone tests:zone-threads` (in the server container, see zone-hosts.md H5-3a "Live") run beside this one.
#
# Usage: h5_3a.sh HOST[:PORT] USER PASS CHAR
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   ZONE_LOGS  the zone log folder to check in step 1 (default: skip step 1), e.g. /server/logs/zone when run inside
#              the server container, or a copy of it. SINCE: only files changed in the last SINCE minutes (default 120).
#   H5_3A_LOGS where the quest's log is copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,20p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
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
    # each process (the pid ends its file names): the network server's port and the zone's listening port
    pids=$(echo "$files" | sed -n 's/.*_\([0-9][0-9]*\)\.log$/\1/p' | sort -u)
    n=0 bad_port="" mismatch=""
    for pid in $pids; do
      net=$(find "$ZONE_LOGS" -name "*_$pid.log" -exec grep -h -o 'Starting EQ Network server on port \[[0-9]*\]' {} + \
        2>/dev/null | sed 's/.*\[\([0-9]*\)\]/\1/' | sort -u)
      [ -n "$net" ] || continue # a sleeping process that never got a port
      n=$((n + 1))
      case "$net" in
        0|*"
"*) bad_port="$bad_port $pid($net)" ;;
      esac
      listen=$(find "$ZONE_LOGS" -name "*_$pid.log" -exec grep -h -o 'listening on port \[[0-9]*\]' {} + 2>/dev/null \
        | sed 's/.*\[\([0-9]*\)\]/\1/' | sort -u)
      if [ -n "$listen" ] && [ "$listen" != "$net" ]; then
        mismatch="$mismatch $pid(net $net, zone $listen)"
      fi
    done
    crashed=$(echo "$files" | xargs grep -l '\[Crash\]' 2>/dev/null || true)
    if [ "$n" -eq 0 ]; then
      echo "FAIL logs: no zone process logged 'Starting EQ Network server on port' (Info must log to file)"; fail=1
    elif [ -n "$bad_port" ]; then
      echo "FAIL logs: zone processes with a zero or changing network port:$bad_port"; fail=1
    elif [ -n "$mismatch" ]; then
      echo "FAIL logs: zone processes whose zone port is not their network port:$mismatch"; fail=1
    else
      echo "PASS logs: $n zone processes, each on its own non-zero port, the same in both lines"
    fi
    if [ -n "$crashed" ]; then
      echo "FAIL logs: crash lines in:"; echo "$crashed" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no crash line in the zone logs of the window"
    fi
  fi
fi

rc=0
timeout 300 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 240 --quest "$here/h5_3a_zones.quest" \
  > "$work/h5_3a_zones.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/h5_3a_zones.log" | tail -1)
if [ "$rc" = 0 ]; then
  echo "PASS h5_3a_zones: ${summary#QUEST SUMMARY: }"
else
  fail=1
  echo "FAIL h5_3a_zones: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/h5_3a_zones.log" | sed 's/^/  /'
fi
cp "$work/h5_3a_zones.log" "${H5_3A_LOGS:-/tmp}/h5_3a_zones.log" 2>/dev/null || true
exit $fail
