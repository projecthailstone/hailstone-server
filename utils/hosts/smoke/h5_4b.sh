#!/bin/sh
# Slice H5-4b, live checks (docs/server/zone-hosts.md H5-4b, 4.3, 4.4): Pause, Hold, Resume, Abort and Stop on the
# zone thread; frozen time. Spire's launcher starts the zone binary unchanged (single-zone mode), so every zone process
# of the test server has the freeze once the build is installed. Nothing sends Pause from outside before the host links
# (H5-5), so the test drives it from inside with `#zonestate pause` (ZoneState:AllowFaultCommands, on on the test
# server), which posts Pause to the zone's own runner:
#   1. h5_4b.quest: a pause during combat in qeynos2 (4 s, then 1.5 s): each resumes at its deadline and the zone says
#      "zonestate pause: PASS" (no game tick while frozen, the zone clock stopped, a 1 s Timer kept its time, no HP
#      changed); the fight goes on after (melee lands and kills);
#   2. the zone log of qeynos2 (ZONE_LOGS): "[host] Zone resumed (timeout)" twice in the window;
#   3. h5_4b_hold.quest: `#zonestate pause 1000 moved` in qcat: at the deadline the owner check sees a higher epoch, so
#      the pause becomes a hold: "[host] Zone held at epoch [1] (deadline)"; HOLD_WAIT seconds later (default 15) the
#      qcat process still runs, has no "Zone resumed" line and its zone thread is still there;
#   4. kill -TERM of the held qcat process: it ends within EXIT_WAIT seconds, abandoned ("Zone thread ending: stop
#      [abandon]", "no client saved or kicked; the players were handed off" (an abandoned hold tells world nothing of
#      its players leaving), "[host] Zone thread ended (exit code [0], stop [abandon]"), with no crash line.
#   The live smoke set (the client's tools/live_smoke.sh), h5_4a.sh and zx_exit.sh (the unpaused paths: SIGTERM saves,
#   #shutdown, an empty zone's end) run beside this one.
#
# Usage: h5_4b.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CONTAINER  the server container (default hailstorm-server)
#   ZONE_LOGS  the zone log folder inside the container (default /server/logs/zone); SINCE minutes for the window
#              (default 30)
#   HOLD_WAIT  seconds the held zone is watched (default 15); EXIT_WAIT seconds for its end after SIGTERM (default 30)
#   PLAYPROBE  default playprobe on PATH (EQ_GAME_DIR set as for live_smoke.sh); H5_4B_LOGS where the quests' logs are
#              copied (default /tmp). CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,30p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
zlogs=${ZONE_LOGS:-/server/logs/zone}
since=${SINCE:-30}
hold_s=${HOLD_WAIT:-15}
wait_s=${EXIT_WAIT:-30}
logs=${H5_4B_LOGS:-/tmp}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

zone_pid() { # the pid of the zone process whose zone thread runs zone $1, empty when none
  docker exec "$ct" sh -c "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}

# the zone log lines of the window that match $1 (grep -E), from every log file changed in the window
log_lines() {
  docker exec "$ct" sh -c "find '$zlogs' -name '*.log' -mmin -$since -print0 | xargs -0 -r grep -h -E '$1'" 2>/dev/null || true
}

run_quest() { # $1 quest name: @CHAR@ becomes the character's name
  rc=0
  sed "s/@CHAR@/$char/g" "$here/$1.quest" > "$work/$1.quest"
  timeout 240 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 180 --quest "$work/$1.quest" \
    > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  cp "$work/$1.log" "$logs/$1.log" 2>/dev/null || true
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
    return 0
  fi
  fail=1
  echo "FAIL $1: ${summary:-no summary (exit $rc)}"
  grep -E 'QUEST FAIL|zonestate pause' "$work/$1.log" | sed 's/^/  /'
  return 1
}

# 1. a pause during combat
before=$(log_lines '\[host\] Zone resumed \(timeout\)' | wc -l)
run_quest h5_4b || true

# 2. the host's resumed reports
after=$(log_lines '\[host\] Zone resumed \(timeout\)' | wc -l)
if [ $((after - before)) -ge 2 ]; then
  echo "PASS resumed: $((after - before)) \"[host] Zone resumed (timeout)\" lines (the two pauses)"
else
  echo "FAIL resumed: $((after - before)) \"[host] Zone resumed (timeout)\" lines, expected 2 (ZONE_LOGS=$zlogs right?)"
  fail=1
fi

# 3. a pause that finds a higher epoch at its deadline holds, and never resumes
held_before=$(log_lines '\[host\] Zone held at epoch \[1\] \(deadline\)' | wc -l)
run_quest h5_4b_hold || true
qcat_pid=$(zone_pid qcat)
if [ -z "$qcat_pid" ]; then
  echo "FAIL hold: no qcat zone process (thread z:qcat)"; fail=1
else
  i=0
  while [ $i -lt 10 ] && [ "$(log_lines '\[host\] Zone held at epoch \[1\] \(deadline\)' | wc -l)" -le "$held_before" ]; do
    i=$((i + 1)); sleep 1
  done
  if [ "$(log_lines '\[host\] Zone held at epoch \[1\] \(deadline\)' | wc -l)" -gt "$held_before" ]; then
    echo "PASS hold: qcat (process $qcat_pid) turned its pause into a hold at the deadline"
  else
    echo "FAIL hold: no \"[host] Zone held at epoch [1] (deadline)\" line"; fail=1
  fi
  resumed_before=$(docker exec "$ct" sh -c "grep -h 'Zone resumed' $zlogs/zone_$qcat_pid.log 2>/dev/null | wc -l" || echo 0)
  sleep "$hold_s"
  resumed_now=$(docker exec "$ct" sh -c "grep -h 'Zone resumed' $zlogs/zone_$qcat_pid.log 2>/dev/null | wc -l" || echo 0)
  if docker exec "$ct" kill -0 "$qcat_pid" 2>/dev/null && [ -n "$(zone_pid qcat)" ] && [ "$resumed_now" = "$resumed_before" ]; then
    echo "PASS hold: ${hold_s} s later qcat still runs, held (no resume)"
  else
    echo "FAIL hold: after ${hold_s} s qcat ended or resumed (resumed lines $resumed_before -> $resumed_now)"; fail=1
  fi

  # 4. SIGTERM ends the held zone abandoned
  docker exec "$ct" kill -TERM "$qcat_pid" 2>/dev/null || true
  i=0
  while [ $i -lt "$wait_s" ] && docker exec "$ct" kill -0 "$qcat_pid" 2>/dev/null; do
    i=$((i + 1)); sleep 1
  done
  if docker exec "$ct" kill -0 "$qcat_pid" 2>/dev/null; then
    echo "FAIL abandon: the held qcat process $qcat_pid still runs ${wait_s} s after SIGTERM"; fail=1
  else
    ok=1
    for pat in 'Zone thread ending: stop \[abandon\]' \
               'Zone shutdown \[abandon\]: no client saved or kicked; the players were handed off' \
               '\[host\] Zone thread ended \(exit code \[0\], stop \[abandon\]'; do
      if [ -z "$(log_lines "$pat")" ]; then
        echo "FAIL abandon: no line matching \"$pat\""; ok=0; fail=1
      fi
    done
    [ "$ok" = 1 ] && echo "PASS abandon: SIGTERM ended the held qcat abandoned (nothing saved, no client kicked, players handed off)"
  fi
fi

# no crash in the window
crashed=$(log_lines '\[Crash\]')
if [ -n "$crashed" ]; then
  echo "FAIL logs: crash lines:"; echo "$crashed" | head -5 | sed 's/^/  /'; fail=1
else
  echo "PASS logs: no crash line in the zone logs of the window"
fi
exit $fail
