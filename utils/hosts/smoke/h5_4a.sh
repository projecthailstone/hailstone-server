#!/bin/sh
# Slice H5-4a, live checks (docs/server/zone-hosts.md H5-4a, 4.2, 4.4): main() is split into the host part (the
# process's main thread) and the zone part, which runs on a zone thread the host started (8 MB stack, named
# "z:<zone>"), with an inbox the zone drains at its tick boundary (Exec). Spire's launcher starts the binary unchanged
# (single-zone mode), so every zone process of the test server runs this way once the build is installed:
#   1. the zone binary's own checks, inside the container (CONTAINER, ZONE_BIN): `zone tests:zone-thread-start` (the
#      zone part runs on a Runner thread that is not the main thread, marked, alone, 8 MB stack; its own DB session,
#      not the host's; the unit options on it follow Hailstorm:UnitMode; its own rules on the host's rule set; the
#      registry version the host opened; an Exec from another thread runs on it at its boundary), `zone
#      tests:zone-threads` (H5-3a-d's checks, now on that zone thread) and `zone tests:zone-teardown` (ZX's clean end);
#   2. h5_4a.quest: login, five zonings (each zone booted on its zone thread), #reload quest, rules, a spawned NPC;
#   3. the threaded path: each zone process running in the container has a thread named z:<zone> besides its main
#      thread, and the player's zone (qeynos2) and the visited qcat are each on one;
#   4. h5_4a_shutdown.quest: `#zoneshutdown zone qcat` (empty) ends that zone thread and its process within EXIT_WAIT
#      seconds, as before (Zone:KillProcessOnDynamicShutdown on, the default);
#   5. logs (ZONE_LOGS set, a folder inside the container): no zone log changed in the window holds a crash ("[Crash]")
#      or "[host] The zone thread did not start".
#   The live smoke set (the client's tools/live_smoke.sh, every tests/live/*.quest), the add-on smoke, the quest test
#   suite (qtest.py), zx_exit.sh (SIGTERM and #shutdown on the threaded path), the scanners
#   (utils/scripts/hs_globals.py --check --build BUILD, utils/scripts/hs_offthread.py --check) and the TSan gate
#   (utils/scripts/hs_tsan_tests.sh) run beside this one.
#
# Usage: h5_4a.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CONTAINER  the server container (default hailstorm-server)
#   ZONE_BIN   the zone binary inside the container for step 1 (default /server/bin/zone; NO_BIN_TESTS=1 skips step 1)
#   ZONE_LOGS  the zone log folder inside the container for step 5 (default: skip), e.g. /server/logs/zone.
#              SINCE: only files changed in the last SINCE minutes (default 120).
#   EXIT_WAIT  seconds for step 4 (default 30); PLAYPROBE default playprobe on PATH (EQ_GAME_DIR set as for
#              live_smoke.sh); H5_4A_LOGS where the quests' logs are copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,32p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
bin=${ZONE_BIN:-/server/bin/zone}
wait_s=${EXIT_WAIT:-30}
logs=${H5_4A_LOGS:-/tmp}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

# 1. the binary's own checks
if [ -z "${NO_BIN_TESTS:-}" ]; then
  for t in zone-thread-start zone-threads zone-teardown; do
    if docker exec "$ct" sh -c "cd /server && $bin tests:$t" > "$work/$t.log" 2>&1; then
      echo "PASS zone tests:$t: $(grep -v '^=*$' "$work/$t.log" | tail -1)"
    else
      fail=1
      echo "FAIL zone tests:$t:"; tail -25 "$work/$t.log" | sed 's/^/  /'
    fi
  done
fi

# the pid of the zone process whose zone thread runs zone $1 (thread name z:<zone>), empty when none
zone_pid() {
  docker exec "$ct" sh -c "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}

run_quest() { # $1 quest name
  rc=0
  timeout 360 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 300 --quest "$here/$1.quest" \
    > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  cp "$work/$1.log" "$logs/$1.log" 2>/dev/null || true
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
    return 0
  fi
  fail=1
  echo "FAIL $1: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  return 1
}

# 2. the player's path
run_quest h5_4a || true

# 3. the threaded path on the running zone processes
pids=$(docker exec "$ct" pgrep -x zone 2>/dev/null || true)
if [ -z "$pids" ]; then
  echo "FAIL threads: no zone process in $ct"; fail=1
else
  total=0 threaded=0
  for p in $pids; do
    total=$((total + 1))
    names=$(docker exec "$ct" sh -c "cat /proc/$p/task/*/comm 2>/dev/null" | tr '\n' ' ')
    case " $names" in
      *" z:"*) threaded=$((threaded + 1)) ;;
      *) echo "  zone process $p has no z:<zone> thread (threads: $names): an older binary?" ;;
    esac
  done
  if [ "$threaded" = "$total" ]; then
    echo "PASS threads: all $total zone processes run their zone on a zone thread"
  else
    echo "FAIL threads: $threaded of $total zone processes run their zone on a zone thread"; fail=1
  fi
fi
for z in qeynos2 qcat; do
  p=$(zone_pid "$z")
  if [ -n "$p" ]; then
    echo "PASS threads: $z runs on thread z:$z of zone process $p"
  else
    echo "FAIL threads: no thread z:$z (is $z up?)"; fail=1
  fi
done

# 4. #zoneshutdown of the empty qcat ends its process
qcat_pid=$(zone_pid qcat)
if run_quest h5_4a_shutdown && [ -n "$qcat_pid" ]; then
  i=0
  while [ $i -lt "$wait_s" ] && docker exec "$ct" kill -0 "$qcat_pid" 2>/dev/null; do
    i=$((i + 1)); sleep 1
  done
  if docker exec "$ct" kill -0 "$qcat_pid" 2>/dev/null; then
    names=$(docker exec "$ct" sh -c "cat /proc/$qcat_pid/task/*/comm 2>/dev/null" | tr '\n' ' ')
    echo "FAIL zoneshutdown: zone process $qcat_pid still runs after ${wait_s} s (threads: $names; is" \
      "Zone:KillProcessOnDynamicShutdown off?)"
    fail=1
  else
    echo "PASS zoneshutdown: the empty qcat's zone process $qcat_pid ended"
  fi
elif [ -z "$qcat_pid" ]; then
  echo "FAIL zoneshutdown: no qcat zone process to shut down"; fail=1
fi

# 5. logs
if [ -n "${ZONE_LOGS:-}" ]; then
  files=$(docker exec "$ct" find "$ZONE_LOGS" -name '*.log' -mmin "-${SINCE:-120}" 2>/dev/null || true)
  if [ -z "$files" ]; then
    echo "FAIL logs: no zone log in $ZONE_LOGS changed in the last ${SINCE:-120} minutes"; fail=1
  else
    crashed=$(echo "$files" | xargs docker exec "$ct" grep -l -e '\[Crash\]' 2>/dev/null || true)
    if [ -n "$crashed" ]; then
      echo "FAIL logs: crash lines in:"; echo "$crashed" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: no crash line in the zone logs of the window"
    fi
    refused=$(echo "$files" | xargs docker exec "$ct" grep -l 'The zone thread did not start' 2>/dev/null || true)
    if [ -n "$refused" ]; then
      echo "FAIL logs: a zone thread did not start:"; echo "$refused" | sed 's/^/  /'; fail=1
    else
      echo "PASS logs: every zone thread started"
    fi
  fi
fi
exit $fail
