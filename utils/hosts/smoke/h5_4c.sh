#!/bin/sh
# Slice H5-4c, live checks (docs/server/zone-hosts.md H5-4c, 4.7; zone-state.md 9.1, 11.1; step5-plan.md 4.3): the
# zone watchdog, the crash record and the tick page, and signals taken on the host thread. Every zone process of the
# test server runs this way once the build is installed (single-zone mode, Spire's launcher unchanged).
#   1. h5_4c_rules.quest: ZoneState:AllowFaultCommands true, for this run only (it is set back to false at the end,
#      also when a step fails: the trap);
#   2. h5_4c_hang.quest: `#zonestate hang` in ZONE spins its zone thread in game code. The process has a tick page
#      (TICK_DIR/zone-<pid>.page, magic HSTP, a slot naming ZONE) while it hangs; its log has "[watchdog] zone.stuck"
#      (at 10 s); the process ends 60 s after the hang began (HANG_MIN-HANG_MAX s, the gdb dump included), with the
#      crash record LOG_DIR/crash/zone-<pid>.rec naming ZONE, reason watchdog:game, thread kind zone, signal 6, and
#      its crash log LOG_DIR/crashes/crash_ZONE_<pid>.log;
#   3. h5_4c_db.quest: `#zonestate hang db 75` in ZONE (a new process: the launcher started one) holds its zone thread
#      in DB calls for 75 s: "[watchdog] zone.db_stall" is logged, the process is NOT aborted at 60 s, the command
#      returns ("zonestate hang db over after 75 s" in the zone log: the client's link does not live through the
#      stall) and the zone answers a new login after it (h5_4c_db_after.quest), with no crash record for that process;
#   4. SIGTERM to that zone process (now empty): the host thread takes it ("[host] Signal [15]"), the zone shuts down
#      ("Proper zone shutdown complete."), the process ends within EXIT_WAIT s and writes no crash record;
#   5. h5_4c_crash.quest: `#zonestate crash` (a SIGSEGV on the zone thread) in ZONE: the crash record names ZONE,
#      reason signal, thread kind zone, signal 11;
#   6. h5_4c_rules.quest: ZoneState:AllowFaultCommands false again.
#   zx_exit.sh (SIGTERM with a player in the zone, #shutdown), h5_4a.sh, the live smoke set and the quest test suite
#   (qtest.py) run beside this one.
#
# Usage: h5_4c.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CHAR is a GM (status 255). ZONE (default qcat) must be a zone nobody else is in: it is aborted and crashed.
#   CONTAINER  the server container (default hailstorm-server); LOG_DIR the server's log folder inside it (default
#              /server/logs); TICK_DIR the tick pages (default /server/state/tick: zones not started by hs-node)
#   HANG_MIN, HANG_MAX  seconds from the hang to the process's end (default 55 and 130: 60 s, up to 1 s for the check,
#              and the crash handler's gdb dump, which its alarm ends at 60 s)
#   EXIT_WAIT  seconds for step 4 (default 30); PLAYPROBE default playprobe on PATH (EQ_GAME_DIR set as for
#              live_smoke.sh); H5_4C_LOGS where the quests' logs and the records are copied (default /tmp)
set -eu
[ $# -eq 4 ] || { sed -n '2,36p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
zone=${ZONE:-qcat}
logdir=${LOG_DIR:-/server/logs}
tickdir=${TICK_DIR:-/server/state/tick}
hang_min=${HANG_MIN:-55}
hang_max=${HANG_MAX:-130}
wait_s=${EXIT_WAIT:-30}
logs=${H5_4C_LOGS:-/tmp}
work=$(mktemp -d)
fail=0

pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }

play() { # $1 name, $2 quest file (after the @ZONE@/@FAULT@ fill-in); returns the probe's status
  rc=0
  timeout 400 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 320 --quest "$2" > "$work/$1.log" 2>&1 || rc=$?
  cp "$work/$1.log" "$logs/h5_4c_$1.log" 2>/dev/null || true
  return $rc
}

fill() { # $1 quest base name, $2 FAULT value: the filled quest's path
  sed -e "s/@ZONE@/$zone/g" -e "s/@FAULT@/${2:-false}/g" "$here/$1.quest" > "$work/$1.quest"
  echo "$work/$1.quest"
}

rules() { # $1 true|false
  if play "rules_$1" "$(fill h5_4c_rules "$1")"; then
    pass "ZoneState:AllowFaultCommands $1"
  else
    failed "setting ZoneState:AllowFaultCommands $1 (see $logs/h5_4c_rules_$1.log); set it by hand:" \
      "#rules setdb ZoneState:AllowFaultCommands $1, then #reload rules global"
  fi
}

cleanup() {
  rules false || true
  rm -rf "$work"
}
trap cleanup EXIT

# the pid of the zone process whose zone thread runs zone $1 (thread name z:<zone>), empty when none
zone_pid() {
  docker exec "$ct" sh -c "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}
alive() { docker exec "$ct" kill -0 "$1" 2>/dev/null; }
# the zone logs of process $1 (the host's file and the zone's own), joined
pid_logs() { docker exec "$ct" sh -c "cat $logdir/zone/*_$1.log 2>/dev/null" || true; }
record() { docker exec "$ct" cat "$logdir/crash/zone-$1.rec" 2>/dev/null || true; }
# waits up to $2 s for a zone thread z:$1; prints its pid
wait_zone_pid() {
  i=0
  while [ $i -lt "$2" ]; do
    p=$(zone_pid "$1")
    if [ -n "$p" ]; then echo "$p"; return 0; fi
    i=$((i + 1)); sleep 1
  done
  return 1
}
# waits up to $3 s for "$2" in the logs of process $1
wait_log() {
  i=0
  while [ $i -lt "$3" ]; do
    pid_logs "$1" | grep -q -- "$2" && return 0
    i=$((i + 1)); sleep 1
  done
  return 1
}
# checks the crash record of $1: zone $2, reason $3, thread kind $4, signal $5
check_record() {
  rec=$(record "$1")
  echo "$rec" > "$logs/h5_4c_zone-$1.rec" 2>/dev/null || true
  if [ -z "$rec" ]; then
    failed "$6: no crash record $logdir/crash/zone-$1.rec"; return
  fi
  ok=1
  for want in "\"pid\":$1," "\"zone\":\"$2\"" "\"reason\":\"$3\"" "\"thread_kind\":\"$4\"" "\"signal\":$5,"; do
    case "$rec" in *"$want"*) ;; *) ok=0; echo "  missing $want" ;; esac
  done
  if [ "$ok" = 1 ]; then pass "$6: crash record $rec"; else failed "$6: crash record $rec"; fi
}

# 1. the fault commands on, for this run
rules true

# 2. a hang in game code: aborted at 60 s, with the record naming the zone
play hang "$(fill h5_4c_hang)" &
probe_pid=$!
if pid=$(wait_zone_pid "$zone" 90); then
  if wait_log "$pid" "zonestate hang by" 60; then
    t0=$(date +%s)
    pass "hang: $zone (process $pid) spins its zone thread"
    sleep 3
    page="$tickdir/zone-$pid.page"
    if [ "$(docker exec "$ct" head -c 4 "$page" 2>/dev/null)" = "HSTP" ] &&
      docker exec "$ct" sh -c "tr -c '[:print:]' '\n' < $page" | grep -qx "$zone"; then
      pass "tick page: $page has a slot for $zone"
    else
      failed "tick page: no $page with a slot for $zone"
    fi
    if wait_log "$pid" "\[watchdog\] zone.stuck" 20; then
      pass "hang: zone.stuck logged ($(pid_logs "$pid" | grep -m1 -o 'zone.stuck.*'))"
    else
      failed "hang: no '[watchdog] zone.stuck' line in $logdir/zone/*_$pid.log 20 s into the hang"
    fi
    i=0
    while alive "$pid" && [ $i -lt "$hang_max" ]; do i=$((i + 1)); sleep 1; done
    t1=$(date +%s)
    took=$((t1 - t0 + 3))
    if alive "$pid"; then
      failed "hang: process $pid still runs $took s after the hang (no abort)"
      docker exec "$ct" kill -KILL "$pid" 2>/dev/null || true
    elif [ "$took" -lt "$hang_min" ]; then
      failed "hang: process $pid ended after $took s, before the 60 s abort"
    else
      pass "hang: process $pid ended $took s after the hang began"
    fi
    check_record "$pid" "$zone" "watchdog:game" zone 6 hang
    if pid_logs "$pid" | grep -q "\[watchdog\] abort .*$zone"; then
      pass "hang: the abort is logged"
    else
      failed "hang: no '[watchdog] abort' line naming $zone"
    fi
    if docker exec "$ct" test -s "$logdir/crashes/crash_${zone}_$pid.log"; then
      pass "hang: crash log $logdir/crashes/crash_${zone}_$pid.log"
    else
      failed "hang: no crash log $logdir/crashes/crash_${zone}_$pid.log"
    fi
  else
    failed "hang: '#zonestate hang' never ran in process $pid (rule off? see $logs/h5_4c_hang.log)"
  fi
else
  failed "hang: no zone thread z:$zone came up"
fi
kill "$probe_pid" 2>/dev/null || true
wait "$probe_pid" 2>/dev/null || true

# 3. a stall in DB calls: reported, never aborted at 60 s
sleep 10 # the launcher's replacement process
play db "$(fill h5_4c_db)" &
probe_pid=$!
if pid=$(wait_zone_pid "$zone" 90); then
  rc=0
  wait "$probe_pid" || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/db.log" | tail -1 || true)
  if [ "$rc" = 0 ]; then
    pass "db stall: $summary"
  else
    failed "db stall: the quest failed (${summary:-exit $rc}; see $logs/h5_4c_db.log)"
  fi
  # the client's link does not live through the stall: the command's end is read from the zone log
  i=0
  while ! pid_logs "$pid" | grep -q "zonestate hang db over after" && [ $i -lt 110 ]; do i=$((i + 1)); sleep 1; done
  over=$(pid_logs "$pid" | grep -o "zonestate hang db over after.*" | tail -1)
  if [ -n "$over" ]; then pass "db stall: $over"; else failed "db stall: no 'zonestate hang db over after' line"; fi
  if alive "$pid"; then pass "db stall: process $pid still runs"; else failed "db stall: process $pid ended"; fi
  sleep 10 # the stalled session's link death
  if play db_after "$(fill h5_4c_db_after)"; then
    pass "db stall: the zone runs on ($(grep -o 'QUEST SUMMARY: .*' "$work/db_after.log" | tail -1))"
  else
    failed "db stall: the zone did not answer after the stall (see $logs/h5_4c_db_after.log)"
  fi
  if pid_logs "$pid" | grep -q "\[watchdog\] zone.db_stall"; then
    pass "db stall: zone.db_stall logged"
  else
    failed "db stall: no '[watchdog] zone.db_stall' line"
  fi
  if pid_logs "$pid" | grep -q "\[watchdog\] abort"; then failed "db stall: an abort was logged"; fi
  # the tick's tail in game code after the 75 s wait is not the zone's own code stuck (review fix)
  if pid_logs "$pid" | grep -q "\[watchdog\] zone.stuck"; then
    failed "db stall: zone.stuck logged after the DB wait"
  else
    pass "db stall: no zone.stuck after the DB wait"
  fi
  if [ -n "$(record "$pid")" ]; then failed "db stall: a crash record for $pid"; fi

  # 4. SIGTERM, taken by the host thread
  docker exec "$ct" kill -TERM "$pid" 2>/dev/null || true
  i=0
  while alive "$pid" && [ $i -lt "$wait_s" ]; do i=$((i + 1)); sleep 1; done
  if alive "$pid"; then
    failed "sigterm: process $pid still runs after $wait_s s"
  else
    out=$(pid_logs "$pid")
    if echo "$out" | grep -q "\[host\] Signal \[15\]" && echo "$out" | grep -q "Proper zone shutdown complete"; then
      pass "sigterm: the host thread took the signal and the zone shut down (process $pid ended in $i s)"
    else
      failed "sigterm: no '[host] Signal [15]' or no 'Proper zone shutdown complete.' in $logdir/zone/*_$pid.log"
    fi
    if [ -n "$(record "$pid")" ]; then failed "sigterm: a crash record for $pid"; fi
  fi
else
  kill "$probe_pid" 2>/dev/null || true
  failed "db stall: no zone thread z:$zone came up"
fi

# 5. a fault on the zone thread
sleep 10
play crash "$(fill h5_4c_crash)" &
probe_pid=$!
if pid=$(wait_zone_pid "$zone" 90); then
  i=0
  while alive "$pid" && [ $i -lt 120 ]; do i=$((i + 1)); sleep 1; done
  if alive "$pid"; then
    failed "crash: process $pid still runs (rule off?)"
  else
    check_record "$pid" "$zone" signal zone 11 crash
  fi
else
  failed "crash: no zone thread z:$zone came up"
fi
kill "$probe_pid" 2>/dev/null || true
wait "$probe_pid" 2>/dev/null || true

# 6. the trap sets ZoneState:AllowFaultCommands back to false
exit $fail
