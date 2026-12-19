#!/bin/sh
# Slice H5-5b, live (docs/server/zone-hosts.md H5-5b, 3.9, 3.10, 9): the TSan host run. A zone host built with
# ThreadSanitizer (`-DEQEMU_SANITIZE=thread`, build-tsan) runs its zones while the things that cross zone threads
# happen; ThreadSanitizer must report nothing. This run gates every live multi-zone test (H5-5c on).
#   0. the TSan zone is built (BUILD=1: utils/scripts/hs_tsan_tests.sh with HS_TSAN_TARGETS=zone HS_TSAN_RUN=0 in the
#      container, in SRC/build-tsan) and is a TSan binary; preflight as h5_5a.sh (zones not running, block free).
#   Run 1 (RUNS has 3): three zones (HOST_ZONES) in one TSan host with a control FIFO.
#   1. the host boots them, each on a thread z:<zone> of the one process;
#   2. h5_5b_tour.quest: the player zones through the three;
#   3. h5_5b_reloads.quest from Z1: the reload broadcasts (quest, logs, commands, rules, variables, content flags,
#      data buckets, titles, zone points, emotes, blocked spells, tasks, maps, opcodes) and `#profanity reload`; each
#      zone's log gets its "Reloading [" lines (RELOADS_MIN or more) and "Failed to reload [Opcodes]";
#   4. (MARIADB set) a `#content apply` with all three zones up: cap_edit.sql, h5_5b_content.quest (the ack counts
#      every zone, all taking it), cap_restore.sql, h5_5b_content_restore.quest;
#   5. /find in Z1 and Z2 (h5_5b_find.quest): with USER2/PASS2/CHAR2 two players at once, one in each zone; else one
#      after the other, Z2 first, so the player ends in Z1;
#   6. WebSocket API subscribers (utils/scripts/hs_ws_log.py, inside the container) on Z1 and Z2; the player stays in
#      Z1 making it log (h5_5b_busy.quest; it logs in to Z1, where step 5 left it); once Z1's log has the busy quest's
#      first "Reloading [Logs]" (the player is in Z1, not on its way out of Z2), `stop Z2` on the FIFO ends Z2's
#      thread: Z2's subscriber is closed, Z1's stays connected and gets log events after Z2 stopped;
#   7. `start Z2` on the FIFO: Z2 runs again on the port it gave back; h5_5b_find.quest runs there, then
#      h5_5b_back.quest zones into it again and ends in Z1; with run 2 to follow, h5_5b_park.quest takes the player
#      to RELOAD_ZONE (outside both hosts) before the SIGTERM;
#   8. SIGTERM: every zone ends "stop [shutdown]", the host ends, no "[Crash]" line;
#   9. no TSan report: utils/scripts/hs_tsan_report.py on the run's TSAN_OPTIONS log_path folder.
#   Run 2 (RUNS has 20): ZONES20 (20 zones) in one TSan host, no client on it.
#  10. the GM is in RELOAD_ZONE, a zone outside the host (world's legacy pool boots it): run 1 left it there, or
#      (run 2 alone) h5_5b_park.quest takes it there before the preflight, which then fails if that login booted one
#      of ZONES20 (the character's last zone): stop that zone and run again. The host boots all 20;
#      h5_5b_reloads.quest (and the content apply with MARIADB: the ack must count every host zone and RELOAD_ZONE)
#      from RELOAD_ZONE; each of the 20 zone logs has its "Reloading [" lines and the opcode refusal; SIGTERM: every
#      zone ends "stop [shutdown]"; no TSan report.
#
# Before it: as h5_5a.sh, world's zone pool must end below the block (7000-7049 on the test server) and nothing may
# run on HOST_ZONES, ZONES20 or the block. The TSan host is slow (5-15x) and large (run 2: plan on 10-20 GB).
#
# Usage: h5_5b.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CONTAINER    the server container (default hailstorm-server)
#   SRC          the source tree inside the container whose build-tsan is used (default /src; a worktree:
#                /src/.worktrees/<name>). BUILD (default 1; 0 uses the build-tsan there as it is), BUILD_JOBS (4)
#   RUNS         which runs (default "3 20")
#   HOST_NAME    the host's name (default t5b); HOST_PORTS its block (default 7050-7074)
#   HOST_ZONES   run 1's three zones (default qeynos2,qeynos,freporte); ZONES20 run 2's (default: 20 classic zones)
#   RELOAD_ZONE  run 2's GM zone, outside the host (default qeytoqrg)
#   CTL          the control FIFO inside the container (default /tmp/hs_h5_5b.ctl)
#   BOOT_WAIT    seconds for run 1's zones to boot (default 900); BOOT_WAIT20 for run 2's (default 2400)
#   BUSY_WAIT    seconds for h5_5b_busy.quest's first "Reloading [Logs]" in Z1 before the stop (default 600)
#   RELOADS_MIN  "Reloading [" lines each zone must log for h5_5b_reloads.quest (default 10 of its 14)
#   MARIADB      the client command for the content database, one string (as for h5_2.sh); unset: step 4 skipped
#   USER2 PASS2 CHAR2  a second GM account: /find in two zones at the same moment (else one after the other)
#   WS_PASS      the WebSocket API password (default: a placeholder; "admin" from 127.0.0.1 needs none)
#   TSAN_EXTRA   more TSAN_OPTIONS for the host (each addition needs its reason in zone-hosts.md H5-5b)
#   PLAYPROBE    default playprobe on PATH (EQ_GAME_DIR set as for live_smoke.sh; `find` needs branch zone-resume)
#   H5_5B_LOGS   where the quests', host's and TSan logs are copied (default /tmp/h5_5b)
#   CHAR is a GM (status 255).
set -u
[ $# -eq 4 ] || { sed -n '2,56p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
registry=$(cd "$here/../../content_registry/smoke" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
src=${SRC:-/src}
bin=$src/build-tsan/bin/zonehost
runs=${RUNS:-3 20}
hname=${HOST_NAME:-t5b}
ports=${HOST_PORTS:-7050-7074}
zones=${HOST_ZONES:-qeynos2,qeynos,freporte}
zones20=${ZONES20:-qeynos2,qeynos,freporte,freportn,freportw,qcat,qrg,erudnext,erudnint,halas,everfrost,blackburrow,rivervale,misty,kithicor,commons,ecommons,nektulos,lavastorm,akanon}
reload_zone=${RELOAD_ZONE:-qeytoqrg}
ctl=${CTL:-/tmp/hs_h5_5b.ctl}
boot_wait=${BOOT_WAIT:-900}
boot_wait20=${BOOT_WAIT20:-2400}
busy_wait=${BUSY_WAIT:-600}
reloads_min=${RELOADS_MIN:-10}
logs=${H5_5B_LOGS:-/tmp/h5_5b}
tsan_root=/tmp/h5_5b_tsan
z1=$(echo "$zones" | cut -d, -f1) z2=$(echo "$zones" | cut -d, -f2) z3=$(echo "$zones" | cut -d, -f3)
low=${ports%-*} hi=${ports#*-}
mkdir -p "$logs"
work=$(mktemp -d)
hpid=
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
inct() { docker exec "$ct" sh -c "$1"; }
cleanup() {
  if [ -n "$hpid" ] && docker exec "$ct" kill -0 "$hpid" 2>/dev/null; then
    echo "  (stopping the host $hpid)"
    docker exec "$ct" kill -TERM "$hpid" 2>/dev/null
  fi
  inct "pkill -f 'hs_ws_log.py --port' 2>/dev/null" 2>/dev/null
  cp "$work"/*.log "$logs"/ 2>/dev/null
  docker cp "$ct:$tsan_root" "$logs/" >/dev/null 2>&1
  rm -rf "$work"
}
trap cleanup EXIT

zone_pid() { # the pid of the process with a thread named z:$1 (empty when none)
  inct "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}
status() { inct "cat '$ctl.status' 2>/dev/null" | tail -n +2; }
state_of() { status | awk -v z="$1" '$1 == z { print $4 }'; }
port_of() { status | awk -v z="$1" '$1 == z { print $3 }'; }
wait_state() { # zone state seconds: until the status file says so ("gone": not listed)
  ws=0
  while [ "$ws" -lt "$3" ]; do
    s=$(state_of "$1")
    [ "$2" = gone ] && [ -z "$s" ] && return 0
    [ "$s" = "$2" ] && return 0
    sleep 1; ws=$((ws + 1))
  done
  return 1
}
ctl_send() { inct "printf '%s\n' '$1' > '$ctl'"; }
rss_mb() { inct "awk '/^VmRSS:/ { print int(\$2 / 1024) }' /proc/$hpid/status"; }
zone_log() { inct "ls -t /server/logs/zone/$1_version_*_port_$2_$hpid.log 2>/dev/null | head -1"; }

quest() { # quest FILE [ZR] [ZF] [FN] -> $work/FILE with the zones and names filled in
  out="$work/${5:-$1}"
  sed -e "s/@Z1@/$z1/g" -e "s/@Z2@/$z2/g" -e "s/@Z3@/$z3/g" -e "s/@ZR@/${2:-$z1}/g" -e "s/@ZF@/${3:-$z1}/g" \
    -e "s/@FN@/${4:-Tsan_Find}/g" "$here/$1" > "$out"
  echo "$out"
}
run_q() { # run_q LABEL QUESTFILE [user pass char]: one playprobe session
  rc=0
  timeout 900 "$probe" "$host" "${3:-$user}" "${4:-$pass}" --char "${5:-$char}" --seconds 840 --quest "$2" \
    > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    pass "$1: ${summary#QUEST SUMMARY: }"
    return 0
  fi
  failed "$1: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  return 1
}
sql() {
  if ! $MARIADB < "$registry/$1.sql" > "$work/$1.out" 2>&1; then
    failed "$1.sql:"; sed 's/^/  /' "$work/$1.out"; return 1
  fi
}
block_free() {
  busy=
  for h in $(inct "cat /proc/net/udp /proc/net/udp6 2>/dev/null" | awk 'NR > 1 && $2 ~ /:/ { n = split($2, a, ":"); print a[n] }' | sort -u); do
    p=$((0x$h))
    [ "$p" -ge "$low" ] && [ "$p" -le "$hi" ] && busy="$busy $p"
  done
  [ -z "$busy" ] || { failed "UDP ports in use in the block $ports:$busy (world's pool must end below $low)"; return 1; }
}
no_zone_running() { # comma list: none may run anywhere
  for z in $(echo "$1" | tr , ' '); do
    p=$(zone_pid "$z")
    [ -z "$p" ] || { failed "zone $z already runs in process $p: stop it first"; return 1; }
  done
}
start_host() { # start_host ZONES RUN: the TSan host; its console in $tsan_root/run<RUN>/host.out, TSan's reports
  # (log_path) in $tsan_root/run<RUN>/tsan/report.<pid>
  tdir=$tsan_root/run$2
  inct "rm -rf '$tdir' '$ctl.status'; mkdir -p '$tdir/tsan'; cd /server && \
    TSAN_OPTIONS='log_path=$tdir/tsan/report halt_on_error=0 second_deadlock_stack=1 history_size=4 \
suppressions=$src/utils/scripts/tsan.supp ${TSAN_EXTRA:-}' \
    nohup '$bin' --host '$hname' --ports '$ports' --zones '$1' --control '$ctl' > '$tdir/host.out' 2>&1 &"
}
host_pid() { inct "pgrep -n -f -- '^$bin --host $hname '"; }
count_reloads() { # count_reloads ZONE PORT FROM_LINE -> "<Reloading lines> <opcode refusals>"
  f=$(zone_log "$1" "$2")
  [ -n "$f" ] || { echo "- -"; return; }
  inct "tail -n +$(($3 + 1)) '$f' | grep -c 'Reloading \\[' ; tail -n +$(($3 + 1)) '$f' | grep -c 'Failed to reload \\[Opcodes\\]'" |
    tr '\n' ' '
}
count_in_log() { # count_in_log ZONE PORT PATTERN: lines of the zone's log matching (grep) PATTERN
  f=$(zone_log "$1" "$2")
  [ -n "$f" ] && inct "grep -c '$3' '$f'" || echo 0
}
log_lines() { f=$(zone_log "$1" "$2"); [ -n "$f" ] && inct "wc -l < '$f'" || echo 0; }
sigterm_host() { # sigterm_host ZONES: every zone ends with stop [shutdown], the host ends, no crash line
  docker exec "$ct" kill -TERM "$hpid"
  i=0
  while [ $i -lt 300 ] && docker exec "$ct" kill -0 "$hpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
  if docker exec "$ct" kill -0 "$hpid" 2>/dev/null; then
    failed "sigterm: the host $hpid still runs after 300 s"; return
  fi
  pass "sigterm: the host $hpid ended after about $i s"
  hlog=$(inct "ls -t /server/logs/zone/zone_$hpid.log 2>/dev/null | head -1")
  n=0 missing=
  for z in $(echo "$1" | tr , ' '); do
    if inct "grep -q 'Zone \[$z\] ended (exit code \[0\], stop \[shutdown\]' $hlog '$tdir/host.out'"; then
      n=$((n + 1))
    else
      missing="$missing $z"
    fi
  done
  [ -z "$missing" ] && pass "sigterm: all $n zones ended with stop [shutdown]" ||
    failed "sigterm: no 'Zone [..] ended (exit code [0], stop [shutdown]' line for:$missing"
  crashed=$(inct "grep -l '\[Crash\]' /server/logs/zone/*_$hpid.log 2>/dev/null")
  [ -z "$crashed" ] && pass "logs: no crash line in the host's logs" || failed "logs: crash lines in: $crashed"
  [ -n "$hlog" ] && inct "cat '$hlog'" > "$work/h5_5b_host_$hpid.log" 2>/dev/null
  hpid=
}
tsan_check() { # tsan_check RUN: the TSan reports of the run (none allowed)
  out=$(inct "python3 '$src/utils/scripts/hs_tsan_report.py' --require-files '$tsan_root/run$1/tsan'")
  rc=$?
  if [ "$rc" = 0 ]; then
    pass "tsan run $1: no ThreadSanitizer report ($(echo "$out" | head -1))"
  else
    failed "tsan run $1: ThreadSanitizer reported (logs in $logs/h5_5b_tsan/run$1/tsan):"
    echo "$out" | sed 's/^/  /'
  fi
  # the runtime was there: an instrumented process says nothing unless it reports; a FATAL line goes to host.out
  if inct "grep -q 'ThreadSanitizer' '$tsan_root/run$1/host.out'"; then
    failed "tsan run $1: the host's console mentions ThreadSanitizer:"
    inct "grep 'ThreadSanitizer' '$tsan_root/run$1/host.out' | head -5" | sed 's/^/  /'
  fi
}
reload_window() { # reload_window ZONES LABEL ZR: h5_5b_reloads.quest from ZR, then each zone's log counts
  for z in $(echo "$1" | tr , ' '); do eval "l0_$z=\$(log_lines $z \$(port_of $z))"; done
  run_q "$2_reloads" "$(quest h5_5b_reloads.quest "$3" "" "" "h5_5b_reloads_$2.quest")"
  short= nzones=0
  for z in $(echo "$1" | tr , ' '); do
    eval "l0=\${l0_$z:-0}"
    counts=$(count_reloads "$z" "$(port_of "$z")" "$l0")
    nrel=$(echo "$counts" | awk '{ print $1 }') nop=$(echo "$counts" | awk '{ print $2 }')
    nzones=$((nzones + 1))
    if [ "$nrel" = - ]; then short="$short $z(no log)"; continue; fi
    [ "${nrel:-0}" -ge "$reloads_min" ] && [ "${nop:-0}" -ge 1 ] || short="$short $z($nrel reloads, $nop opcode refusals)"
  done
  [ -z "$short" ] && pass "reloads: each of the $nzones zones applied $reloads_min or more and refused the opcodes" ||
    failed "reloads: short in:$short"
}
content_window() { # content_window LABEL ZR MIN: the ack must count MIN or more zones, every one taking it
  if [ -z "${MARIADB:-}" ]; then
    echo "SKIP content apply ($1): set MARIADB (the content database client command) for the #content apply step"
    return
  fi
  sql cap_edit || return
  run_q "$1_content" "$(quest h5_5b_content.quest "$2" "" "" "h5_5b_content_$1.quest")"
  ack=$(grep -o 'Content version [0-9]*: [0-9]* of [0-9]* zones took it' "$work/$1_content.log" | head -1)
  took=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\1/p')
  count=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\2/p')
  if [ -n "$count" ] && [ "$count" -ge "$3" ] && [ "$took" = "$count" ]; then
    pass "content apply ($1): $ack"
  else
    failed "content apply ($1): ${ack:-no ack line} (want X of Y with X = Y >= $3)"
  fi
  sql cap_restore || return
  run_q "$1_content_restore" "$(quest h5_5b_content_restore.quest "$2" "" "" "h5_5b_content_restore_$1.quest")"
}
ws_start() { # ws_start ZONE PORT: a log subscriber on the zone's WebSocket API, inside the container
  inct "rm -f /tmp/h5_5b_ws_$1.out; WS_PASS='${WS_PASS:-x}' nohup python3 '$src/utils/scripts/hs_ws_log.py' \
    --port $2 --seconds 1800 > /tmp/h5_5b_ws_$1.out 2>&1 &"
  i=0
  while [ $i -lt 60 ]; do
    inct "grep -q '^SUBSCRIBE Ok' /tmp/h5_5b_ws_$1.out" && { pass "ws: subscribed to $1's log events (port $2)"; return 0; }
    inct "grep -q '^END' /tmp/h5_5b_ws_$1.out" && break
    sleep 1; i=$((i + 1))
  done
  failed "ws: no subscription on $1 (port $2): $(inct "cat /tmp/h5_5b_ws_$1.out" | tr '\n' ' ')"
  return 1
}
ws_end() { inct "grep '^END' /tmp/h5_5b_ws_$1.out 2>/dev/null"; }
field() { echo "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }

# 0. the TSan build
if [ "${BUILD:-1}" = 1 ]; then
  echo "INFO building the TSan zone in $src/build-tsan (this takes a while the first time)"
  if ! docker exec -e BUILD_JOBS="${BUILD_JOBS:-4}" -e HS_TSAN_TARGETS=zone -e HS_TSAN_RUN=0 "$ct" \
      "$src/utils/scripts/hs_tsan_tests.sh" > "$work/h5_5b_build.log" 2>&1; then
    failed "build: the TSan zone did not build ($logs/h5_5b_build.log)"; tail -20 "$work/h5_5b_build.log"; exit 1
  fi
fi
inct "[ -x '$bin' ]" || { failed "no $bin in $ct (BUILD=1 builds it)"; exit 1; }
inct "grep -q __tsan_init '$bin'" || { failed "$bin is not a ThreadSanitizer build"; exit 1; }
pass "build: $bin is a TSan build"

# Run 1: three zones with clients
case " $runs " in *" 3 "*)
  echo "== run 1: $zones in one TSan host"
  no_zone_running "$zones" && block_free || exit 1
  start_host "$zones" 3
  ok=1
  for z in $z1 $z2 $z3; do
    wait_state "$z" running "$boot_wait" || { ok=0; failed "boot: $z not running within ${boot_wait} s"; }
  done
  hpid=$(host_pid)
  if [ "$ok" = 1 ] && [ -n "$hpid" ]; then
    pass "boot: $z1 port $(port_of "$z1"), $z2 port $(port_of "$z2"), $z3 port $(port_of "$z3") in TSan host $hpid ($(rss_mb) MB)"
  else
    inct "tail -30 '$tsan_root/run3/host.out'" | sed 's/^/  /'
    exit 1
  fi
  for z in $z1 $z2 $z3; do
    [ "$(zone_pid "$z")" = "$hpid" ] && pass "threads: z:$z in $hpid" || failed "threads: z:$z not in the host $hpid"
  done

  # 2-3. the tour and the reload broadcasts
  run_q tour "$(quest h5_5b_tour.quest)"
  reload_window "$zones" run3 "$z1"
  # 4. a content apply
  content_window run3 "$z1" 3

  # 5. /find in two zones
  qa=$(quest h5_5b_find.quest "" "$z1" Tsan_FindA h5_5b_find_a.quest)
  qb=$(quest h5_5b_find.quest "" "$z2" Tsan_FindB h5_5b_find_b.quest)
  if [ -n "${USER2:-}" ] && [ -n "${PASS2:-}" ] && [ -n "${CHAR2:-}" ]; then
    run_q find_a "$qa" & pa=$!
    run_q find_b "$qb" "$USER2" "$PASS2" "$CHAR2" & pb=$!
    wait $pa || fail=1
    wait $pb || fail=1
    echo "INFO /find ran in $z1 and $z2 at the same time (two accounts)"
  else
    # Z2 first: the player ends in Z1, where h5_5b_busy.quest logs in (never in Z2, which step 6 stops)
    run_q find_b "$qb"
    run_q find_a "$qa"
    echo "INFO /find ran in $z2, then in $z1 (set USER2, PASS2, CHAR2 for both at once)"
  fi
  n=$(cat "$work/find_a.log" "$work/find_b.log" 2>/dev/null | grep -c 'FIND: ')
  [ "$n" -ge 10 ] && pass "find: $n path requests answered or asked" || failed "find: $n FIND lines in the probe logs (want 10)"

  # 6. WebSocket subscribers; Z2 stopped while Z1 logs
  p1=$(port_of "$z1") p2=$(port_of "$z2")
  ws_start "$z1" "$p1"; ws_start "$z2" "$p2"
  qbusy=$(quest h5_5b_busy.quest)
  logs0=$(count_in_log "$z1" "$p1" 'Reloading \[Logs\]')
  run_q busy "$qbusy" & pbusy=$!
  # stop Z2 only once the busy player is in Z1 and logging there (a fixed sleep is too short for a TSan login)
  i=0
  while [ $i -lt "$busy_wait" ] && kill -0 "$pbusy" 2>/dev/null &&
      [ "$(count_in_log "$z1" "$p1" 'Reloading \[Logs\]')" -le "${logs0:-0}" ]; do
    sleep 1; i=$((i + 1))
  done
  if [ "$(count_in_log "$z1" "$p1" 'Reloading \[Logs\]')" -gt "${logs0:-0}" ]; then
    pass "busy: the player logs in $z1 (after about $i s); stopping $z2"
  else
    failed "busy: no 'Reloading [Logs]' from h5_5b_busy.quest in $z1's log within $i s; stopping $z2 anyway"
  fi
  t_stop=$(date +%s)
  ctl_send "stop $z2"
  wait_state "$z2" gone 120 && pass "stop: $z2 ended (port $p2 free)" || failed "stop: $z2 still listed: $(status | tr '\n' ';')"
  i=0
  while [ $i -lt 30 ] && [ -z "$(ws_end "$z2")" ]; do sleep 1; i=$((i + 1)); done
  e2=$(ws_end "$z2")
  [ "$(field "$e2" reason)" = closed ] && pass "ws: $z2's subscriber was closed with its zone (${e2#END })" ||
    failed "ws: $z2's subscriber not closed 30 s after the stop: ${e2:-still open}"
  [ "$(zone_pid "$z1")" = "$hpid" ] && [ "$(zone_pid "$z3")" = "$hpid" ] && pass "stop: $z1 and $z3 run on" ||
    failed "stop: $z1 or $z3 is gone from the host"
  wait $pbusy || fail=1
  [ -z "$(ws_end "$z1")" ] && pass "ws: $z1's subscriber still connected" || failed "ws: $z1's subscriber ended: $(ws_end "$z1")"
  inct "pkill -TERM -f 'hs_ws_log.py --port $p1 '" 2>/dev/null
  i=0
  while [ $i -lt 10 ] && [ -z "$(ws_end "$z1")" ]; do sleep 1; i=$((i + 1)); done
  e1=$(ws_end "$z1")
  last=$(field "$e1" last)
  if [ -n "$last" ] && [ "${last%.*}" -gt "$t_stop" ]; then
    pass "ws: $z1 logged to its subscriber after $z2 stopped (${e1#END })"
  else
    failed "ws: no log event on $z1 after $z2 stopped (${e1:-no END line}; Info to the console off?)"
  fi
  inct "cat /tmp/h5_5b_ws_$z1.out /tmp/h5_5b_ws_$z2.out" > "$work/h5_5b_ws.log" 2>/dev/null

  # 7. start Z2 again
  ctl_send "start $z2"
  if wait_state "$z2" running "$boot_wait"; then
    [ "$(port_of "$z2")" = "$p2" ] && pass "start: $z2 running again on port $p2" || failed "start: $z2 on $(port_of "$z2"), not $p2"
  else
    failed "start: $z2 not running within ${boot_wait} s"
  fi
  run_q find_back "$(quest h5_5b_find.quest "" "$z2" Tsan_FindC h5_5b_find_c.quest)"
  run_q back "$(quest h5_5b_back.quest)"
  # run 2 has no client on its host: leave the GM outside it (its next login is in RELOAD_ZONE, not in Z1)
  case " $runs " in *" 20 "*) run_q park3 "$(quest h5_5b_park.quest "$reload_zone" "" "" h5_5b_park_3.quest)" ;; esac
  parked=1

  # 8-9. SIGTERM and the TSan reports
  echo "INFO the TSan host before SIGTERM: $(rss_mb) MB"
  sigterm_host "$zones"
  tsan_check 3
;; esac

# Run 2: twenty zones, reload broadcasts from outside the host
case " $runs " in *" 20 "*)
  n20=$(echo "$zones20" | tr , '\n' | grep -c .)
  echo "== run 2: $n20 zones in one TSan host; reloads from $reload_zone"
  case ",$zones20," in *",$reload_zone,"*) failed "RELOAD_ZONE $reload_zone is one of ZONES20"; exit 1 ;; esac
  # the GM's logins must not land on the host: take it to RELOAD_ZONE first (run 1 did when it ran)
  if [ -z "${parked:-}" ]; then
    run_q park20 "$(quest h5_5b_park.quest "$reload_zone" "" "" h5_5b_park_20.quest)" ||
      { failed "park: the GM could not reach $reload_zone"; exit 1; }
  fi
  no_zone_running "$zones20" && block_free || exit 1
  start_host "$zones20" 20
  ok=1
  for z in $(echo "$zones20" | tr , ' '); do
    wait_state "$z" running "$boot_wait20" || { ok=0; failed "boot: $z not running within ${boot_wait20} s"; }
  done
  hpid=$(host_pid)
  if [ "$ok" = 1 ] && [ -n "$hpid" ]; then
    pass "boot: $n20 zones running in TSan host $hpid ($(rss_mb) MB)"
  else
    inct "tail -30 '$tsan_root/run20/host.out'" | sed 's/^/  /'
    [ -n "$hpid" ] && sigterm_host "$zones20"
    exit 1
  fi
  reload_window "$zones20" run20 "$reload_zone"
  content_window run20 "$reload_zone" $((n20 + 1))
  echo "INFO the TSan host before SIGTERM: $(rss_mb) MB"
  sigterm_host "$zones20"
  tsan_check 20
;; esac
exit $fail
