#!/bin/sh
# Slice H5-3d, live checks (docs/server/zone-hosts.md H5-3d, 3.10): class V data thread_local (one copy per zone
# thread) and the zone side of 3.10 (the quest store, log settings and profanity list reloaded once per host; command
# and opcode handler tables per zone thread; the RoF2 opcode tables reloaded only with one zone thread). On today's
# single-zone processes the zone thread is the main thread, so these check that every reload still works:
#   1. ZONE_BIN set (inside the server container): `zone tests:zone-threads` passes (H5-3a/b/c's checks and H5-3d's:
#      two zone threads each with their own class V data, command and opcode tables and saylink connection; the
#      host-shared reloads asked by both at once served, the store on the host's content connection; an opcode reload
#      refused while a second zone thread runs, and run with one; a quest reload pins the store for its zone; a
#      silent saylink resolved to its phrase on a zone thread, as a click does; a profanity edit on one zone thread,
#      a word with a quote, redacted by another and no longer after the delete).
#   2. h5_3d.quest: the #reload saylinks and the command one would send (playprobe cannot click a saylink), #reload
#      commands/quest/logs (global), skill caps, tasks, zone data and opcodes, a profanity edit (added, then deleted
#      in another zone), zoning, a spawned NPC.
#   3. logs (ZONE_LOGS set): no zone log changed in the window holds a crash ("[Crash]") or "Reload of opcodes
#      refused" (single-zone processes never refuse); with Info lines in the file logs, other zone processes logged
#      "Loaded [N] profanity entries" after the edit (world's refresh; reported, not required: the test server's file
#      logs may not carry Info lines).
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the add-on smoke and the quest test
#   suite (qtest.py) run beside this one. The scanners: `utils/scripts/hs_globals.py --check --build BUILD` (class V
#   not yet thread_local 0) and `utils/scripts/hs_offthread.py --check`; the TSan gate: utils/scripts/hs_tsan_tests.sh.
#
# Usage: h5_3d.sh HOST[:PORT] USER PASS CHAR
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   ZONE_BIN   the zone binary for step 1 (default: skip), run from /server, e.g. /server/bin/zone.
#   ZONE_LOGS  the zone log folder for step 3 (default: skip), e.g. /server/logs/zone inside the server container.
#              SINCE: only files changed in the last SINCE minutes (default 120).
#   H5_3D_LOGS where the quest's log is copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,29p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

if [ -n "${ZONE_BIN:-}" ]; then
  if (cd /server && "$ZONE_BIN" tests:zone-threads) > "$work/zone_threads.log" 2>&1; then
    echo "PASS zone tests:zone-threads: $(tail -1 "$work/zone_threads.log")"
  else
    fail=1
    echo "FAIL zone tests:zone-threads:"; tail -25 "$work/zone_threads.log" | sed 's/^/  /'
  fi
fi

rc=0
timeout 360 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 300 --quest "$here/h5_3d.quest" \
  > "$work/h5_3d.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/h5_3d.log" | tail -1)
if [ "$rc" = 0 ]; then
  echo "PASS h5_3d: ${summary#QUEST SUMMARY: }"
else
  fail=1
  echo "FAIL h5_3d: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/h5_3d.log" | sed 's/^/  /'
fi
cp "$work/h5_3d.log" "${H5_3D_LOGS:-/tmp}/h5_3d.log" 2>/dev/null || true

if [ -n "${ZONE_LOGS:-}" ]; then
  files=$(find "$ZONE_LOGS" -name '*.log' -mmin "-${SINCE:-120}" 2>/dev/null || true)
  if [ -z "$files" ]; then
    echo "FAIL logs: no zone log in $ZONE_LOGS changed in the last ${SINCE:-120} minutes"
    fail=1
  else
    crashed=$(echo "$files" | xargs grep -l -e '\[Crash\]' 2>/dev/null || true)
    if [ -n "$crashed" ]; then
      echo "FAIL logs: crash lines in:"; echo "$crashed" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no crash line in the zone logs of the window"
    fi
    refused=$(echo "$files" | xargs grep -l 'Reload of opcodes refused' 2>/dev/null || true)
    if [ -n "$refused" ]; then
      echo "FAIL logs: a single-zone process refused the opcode reload:"; echo "$refused" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no zone refused the opcode reload"
    fi
    loaded=$(echo "$files" | xargs grep -l 'Loaded \[[0-9,]*\] profanity entries' 2>/dev/null | wc -l)
    if [ "$loaded" -gt 0 ]; then
      echo "PASS logs: $loaded zone logs show a profanity list load (world's refresh after the edit)"
    else
      echo "INFO logs: no 'Loaded [N] profanity entries' line (Info lines not in the file logs?)"
    fi
  fi
fi
exit $fail
