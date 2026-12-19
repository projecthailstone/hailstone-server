#!/bin/sh
# Slice H5-3b, live checks (docs/server/zone-hosts.md H5-3b): the function-local singletons are thread_local, one
# per zone thread (the quest Lua parser, which now owns its encounters; RuleManager and WorldContentService through
# common/zone_thread_flag.h; the movement manager, petitions, event scheduler, quest data, achievements and the
# Hailstorm feature caches). On today's single-zone processes the zone thread is the main thread, so these check
# that nothing moved:
#   1. logs (ZONE_LOGS set): no zone log changed in the window holds a crash ("[Crash]" lines) or a Lua panic, and
#      the zones of the window logged "Loading quests".
#   2. ZONE_BIN set (inside the server container): `zone tests:zone-threads` passes (H5-3a's checks and H5-3b's:
#      own singletons per zone thread, the process's rules on other threads, a quest Lua state torn down cleanly).
#   3. h5_3b.quest: rules, `#reload rules`, `#reload quest`, a spawned NPC, in two zone processes.
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the add-on smoke
#   (utils/addons/smoke/addons.quest), the quest test suite (qtest.py) and the tick time comparison (h5_3a_ticks.sh)
#   run beside this one.
#
# Usage: h5_3b.sh HOST[:PORT] USER PASS CHAR
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   ZONE_LOGS  the zone log folder to check in step 1 (default: skip), e.g. /server/logs/zone inside the server
#              container. SINCE: only files changed in the last SINCE minutes (default 120).
#   ZONE_BIN   the zone binary for step 2 (default: skip), run from /server, e.g. /server/bin/zone.
#   H5_3B_LOGS where the quest's log is copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,23p' "$0"; exit 2; }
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
    crashed=$(echo "$files" | xargs grep -l '\[Crash\]' 2>/dev/null || true)
    if [ -n "$crashed" ]; then
      echo "FAIL logs: crash lines in:"; echo "$crashed" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no crash line in the zone logs of the window"
    fi
    loaded=$(echo "$files" | xargs grep -l 'Loading quests' 2>/dev/null | wc -l)
    lua_bad=$(echo "$files" | xargs grep -l 'PANIC: unprotected error' 2>/dev/null || true)
    if [ "$loaded" -eq 0 ]; then
      echo "FAIL logs: no zone log says 'Loading quests' (Info must log to file)"; fail=1
    elif [ -n "$lua_bad" ]; then
      echo "FAIL logs: Lua state errors in:"; echo "$lua_bad" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: $loaded zone logs loaded quests, no Lua state error"
    fi
  fi
fi

if [ -n "${ZONE_BIN:-}" ]; then
  if (cd /server && "$ZONE_BIN" tests:zone-threads) > "$work/zone_threads.log" 2>&1; then
    echo "PASS zone tests:zone-threads: $(tail -1 "$work/zone_threads.log")"
  else
    fail=1
    echo "FAIL zone tests:zone-threads:"; tail -20 "$work/zone_threads.log" | sed 's/^/  /'
  fi
fi

rc=0
timeout 300 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 240 --quest "$here/h5_3b.quest" \
  > "$work/h5_3b.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/h5_3b.log" | tail -1)
if [ "$rc" = 0 ]; then
  echo "PASS h5_3b: ${summary#QUEST SUMMARY: }"
else
  fail=1
  echo "FAIL h5_3b: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/h5_3b.log" | sed 's/^/  /'
fi
cp "$work/h5_3b.log" "${H5_3B_LOGS:-/tmp}/h5_3b.log" 2>/dev/null || true
exit $fail
