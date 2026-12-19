#!/bin/sh
# Slice H5-5a, live checks (docs/server/zone-hosts.md H5-5a, 4.2-4.4, 4.9, 7.2): the zone host process. One
# process started by hand inside the container (`zonehost --host NAME --ports LOW-HIGH --zones Z1,Z2,Z3 --control
# FIFO`) runs three zones, each on a zone thread of its own, on the ports above the block's first (the resume
# endpoint's, H5-5d), each connected to world as a normal "Zone" with launcher name host:NAME. Steps:
#   0. preflight: the binary is there; no zone process already runs Z1-Z3; nothing listens on the block;
#   1. the host boots the three zones (its status file, FIFO.status, lists them "running") in ONE process, each on a
#      thread named z:<zone>, on ports LOW+1.. (one per zone);
#   2. world's log has each zone "started ... by launcher [host:NAME]";
#   3. h5_5a.quest: the player zones through the three, then the reload broadcasts (#reload quest/logs/commands
#      global, #reload opcodes global); each zone's own log has its "Reloading [" lines from the window and "Failed
#      to reload [Opcodes]", and the host's console has "Reload of opcodes refused" once per zone (more than one zone
#      thread in the host; the warning goes to the console only);
#   4. stop and start of one zone while the others run: `stop Z2` on the FIFO ends Z2's thread (the host and the other
#      threads stay, same pid), h5_5a_others.quest zones between Z1 and Z3 meanwhile, `start Z2` boots it again on the
#      port it gave back, and h5_5a_back.quest zones into it;
#   4b. `start BAD_ZONE` (default nosuchzone, a name no zone has): the host logs "did not start" (boot_failed), the
#      status file does not list it and no thread sleeps for it; then BAD_CYCLES (default 20; 0 skips) more failed
#      starts grow the host's RSS by less than 10 MB (each runs the per-zone teardown);
#   5. (USER2, PASS2 and CHAR2 set: a second GM account) two players on two zones of the host: a message by name
#      and a cross-zone group invite (h5_5a_a.quest, h5_5a_b.quest);
#   6. memory: hs_mem.sh on the host (and on the zone processes, for the 3-processes comparison);
#   7. CYCLES (default 50) stops and starts of Z3 (CYCLE_ZONE) while the others run: the host's RSS after the first
#      cycle and after the last differ by less than 20 MB, its heap in use (`mem` on the FIFO, H5-9a) by less than
#      5 MB, its open fds by less than 20, and no port or slot is lost (the status file);
#   8. SIGTERM to the host while a player idles in Z1 (h5_5a_idle.quest): every zone ends "stop [shutdown]" (saves
#      and kicks its players, as a single zone does), the host ends within 60 s, and no zone log of the host has a
#      "[Crash]" line.
#   Beside it: the live smoke set, zx_exit.sh and h5_4a.sh (single-zone mode unchanged), the scanners
#   (utils/scripts/hs_globals.py --check --build BUILD, utils/scripts/hs_offthread.py --check) and the TSan gate
#   (utils/scripts/hs_tsan_tests.sh).
#
# Before it: world's own zone port pool must stay below the block. On the test server set world's zone ports to
# 7000-7049 (eqemu_config.json server.zones.ports high 7049, then restart world) so legacy processes never take a port
# of 7050-7099 (step5-plan.md 1.9), and install bin/zonehost (the build makes it: a link to zone).
#
# Usage: h5_5a.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CONTAINER    the server container (default hailstorm-server)
#   ZONEHOST_BIN the host binary inside the container (default /server/bin/zonehost; /server/bin/zone works too)
#   HOST_NAME    the host's name (default t1); HOST_PORTS its block (default 7050-7074)
#   HOST_ZONES   three zones, comma separated (default qeynos2,qeynos,freporte); none may run elsewhere
#   CTL          the control FIFO inside the container (default /tmp/hs_h5_5a.ctl)
#   BOOT_WAIT    seconds for the three zones to boot (default 180); CYCLES (default 50; 0 skips step 7)
#   BAD_ZONE     a zone name no zone has (default nosuchzone); BAD_CYCLES failed starts for step 4b (default 20)
#   USER2 PASS2 CHAR2  a second GM account and character for step 5 (skipped without them)
#   HS_MEM       hs_mem.sh inside the container (default /src/utils/scripts/hs_mem.sh)
#   PLAYPROBE    default playprobe on PATH (EQ_GAME_DIR set as for live_smoke.sh); H5_5A_LOGS where the quests' and
#                the host's logs are copied (default /tmp)
#   CHAR is a GM (status 255).
set -u
[ $# -eq 4 ] || { sed -n '2,48p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
bin=${ZONEHOST_BIN:-/server/bin/zonehost}
hname=${HOST_NAME:-t1}
ports=${HOST_PORTS:-7050-7074}
zones=${HOST_ZONES:-qeynos2,qeynos,freporte}
ctl=${CTL:-/tmp/hs_h5_5a.ctl}
boot_wait=${BOOT_WAIT:-180}
cycles=${CYCLES:-50}
bad_zone=${BAD_ZONE:-nosuchzone}
bad_cycles=${BAD_CYCLES:-20}
hs_mem=${HS_MEM:-/src/utils/scripts/hs_mem.sh}
logs=${H5_5A_LOGS:-/tmp}
z1=$(echo "$zones" | cut -d, -f1) z2=$(echo "$zones" | cut -d, -f2) z3=$(echo "$zones" | cut -d, -f3)
cycle_zone=${CYCLE_ZONE:-$z3}
low=${ports%-*}
work=$(mktemp -d)
hpid=
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
cleanup() {
  if [ -n "$hpid" ] && docker exec "$ct" kill -0 "$hpid" 2>/dev/null; then
    echo "  (stopping the host $hpid)"
    docker exec "$ct" kill -TERM "$hpid" 2>/dev/null
  fi
  cp "$work"/*.log "$logs"/ 2>/dev/null
  rm -rf "$work"
}
trap cleanup EXIT
inct() { docker exec "$ct" sh -c "$1"; }

# the pid of the process that has a thread named z:$1 (empty when none)
zone_pid() {
  inct "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}
# the host's threads named z:$1 (empty when none); a legacy single-zone process elsewhere sleeps in a thread "z:."
host_thread() {
  inct "for f in /proc/$hpid/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" 2>/dev/null
}
# the zone lines of the host's status file: "<zone> <instance> <port> <state> <short name>"
status() { inct "cat '$ctl.status' 2>/dev/null" | tail -n +2; }
state_of() { status | awk -v z="$1" '$1 == z { print $4 }'; }
port_of() { status | awk -v z="$1" '$1 == z { print $3 }'; }
wait_state() { # zone state seconds: until the status file says so ("gone": not listed)
  ws=0 # not i: the callers count their cycles in i (sh has no locals)
  while [ "$ws" -lt "$3" ]; do
    s=$(state_of "$1")
    [ "$2" = gone ] && [ -z "$s" ] && return 0
    [ "$s" = "$2" ] && return 0
    sleep 1; ws=$((ws + 1))
  done
  return 1
}
ctl_send() { inct "printf '%s\n' '$1' > '$ctl'"; }
rss_kb() { inct "awk '/^VmRSS:/ { print \$2 }' /proc/$hpid/status"; }
fd_count() { inct "ls /proc/$hpid/fd | wc -l"; }
# the host's heap in use, in kB (H5-9a: `mem` on the FIFO writes <FIFO>.mem); empty from a build without it
heap_kb() {
  inct "rm -f '$ctl.mem'"
  ctl_send mem
  hw=0
  while [ "$hw" -lt 10 ] && ! inct "test -s '$ctl.mem'"; do sleep 1; hw=$((hw + 1)); done
  inct "cat '$ctl.mem' 2>/dev/null" | head -1 | tr ' ' '\n' | awk -F= '$1 == "in_use" { print int($2 / 1024) }'
}

quest() { # quest FILE -> $work/FILE with the zones and characters filled in
  sed -e "s/@Z1@/$z1/g" -e "s/@Z2@/$z2/g" -e "s/@Z3@/$z3/g" -e "s/@A@/$char/g" -e "s/@B@/${CHAR2:-}/g" \
    "$here/$1" > "$work/$1"
  echo "$work/$1"
}
run_quest() { # $1 quest name [user pass char]
  q=$(quest "$1.quest")
  rc=0
  timeout 360 "$probe" "$host" "${2:-$user}" "${3:-$pass}" --char "${4:-$char}" --seconds 300 --quest "$q" \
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
# the zone's own log file of this host (logs/zone/<zone>_version_0_inst_id_0_port_<port>_<pid>.log)
zone_log() { inct "ls -t /server/logs/zone/$1_version_*_port_$2_$hpid.log 2>/dev/null | head -1"; }

# 0. preflight
inct "[ -x '$bin' ]" || { failed "no $bin in $ct (install the build's bin/zonehost, a link to zone)"; exit 1; }
for z in $z1 $z2 $z3; do
  p=$(zone_pid "$z")
  [ -z "$p" ] || { failed "zone $z already runs in process $p: stop it first (or set HOST_ZONES)"; exit 1; }
done
hi=${ports#*-}
busy=
for h in $(inct "cat /proc/net/udp /proc/net/udp6 2>/dev/null" | awk 'NR > 1 && $2 ~ /:/ { n = split($2, a, ":"); print a[n] }' | sort -u); do
  p=$((0x$h))
  [ "$p" -ge "$low" ] && [ "$p" -le "$hi" ] && busy="$busy $p"
done
[ -z "$busy" ] || { failed "UDP ports in use in the block $ports: $busy (world's pool must end below $low)"; exit 1; }
pass "preflight: $bin, zones $zones not running, block $ports free"

# 1. the host boots the three zones in one process
since=$(date +%s)
inct "rm -f '$ctl.status'; cd /server && nohup '$bin' --host '$hname' --ports '$ports' --zones '$zones' \
  --control '$ctl' > /tmp/h5_5a_host.out 2>&1 &"
ok=1
for z in $z1 $z2 $z3; do
  wait_state "$z" running "$boot_wait" || { ok=0; failed "boot: $z not running within ${boot_wait} s (status: $(status | tr '\n' ';'))"; }
done
hpid=$(inct "pgrep -n -f -- '^$bin --host $hname '")  # the host itself, not this pgrep's own sh -c (its args hold '--host' too)
if [ "$ok" = 1 ] && [ -n "$hpid" ]; then
  pass "boot: $z1 port $(port_of "$z1"), $z2 port $(port_of "$z2"), $z3 port $(port_of "$z3") in host process $hpid"
else
  inct "tail -30 /tmp/h5_5a_host.out" | sed 's/^/  /'
  exit 1
fi
expected=$((low + 1))
for z in $z1 $z2 $z3; do
  p=$(port_of "$z")
  [ "$p" = "$expected" ] && pass "ports: $z on $p" || failed "ports: $z on $p, expected $expected (lowest free above the resume port)"
  expected=$((expected + 1))
  zp=$(zone_pid "$z")
  [ "$zp" = "$hpid" ] && pass "threads: z:$z in the host process $hpid" || failed "threads: z:$z in process '${zp}', not the host $hpid"
done

# 2. world lists them by the host's launcher name
wlog=$(inct "ls -t /server/logs/world_*.log 2>/dev/null | head -1")
for z in $z1 $z2 $z3; do
  if inct "grep -q 'Zone started with name \[$z\] by launcher \[host:$hname\]' '$wlog'"; then
    pass "world: $z started by launcher host:$hname"
  else
    failed "world: no 'Zone started with name [$z] by launcher [host:$hname]' in $wlog"
  fi
done

# 3. zonings and the reload broadcasts
for z in $z1 $z2 $z3; do # each zone log's length before the quest
  f=$(zone_log "$z" "$(port_of "$z")")
  eval "lines_$z=\$(inct \"wc -l < '$f'\" 2>/dev/null || echo 0)"
done
run_quest h5_5a || true
for z in $z1 $z2 $z3; do
  f=$(zone_log "$z" "$(port_of "$z")")
  if [ -z "$f" ]; then
    failed "reloads: no log file of $z in the host"; continue
  fi
  eval "l0=\${lines_$z:-0}"
  n=$(inct "tail -n +$((l0 + 1)) '$f' | grep -c 'Reloading \['")
  [ "${n:-0}" -ge 3 ] && pass "reloads: $z applied $n reloads" || failed "reloads: $z applied ${n:-0} reloads (expected 3 or more) ($f)"
  # the refusal's warning goes to the console only (the host's output); the zone's log has the failed reload
  if inct "tail -n +$((l0 + 1)) '$f' | grep -q 'Failed to reload \[Opcodes\]'"; then
    pass "reloads: $z refused the opcode reload (more than one zone thread)"
  else
    failed "reloads: $z has no 'Failed to reload [Opcodes]' line"
  fi
done
n=$(inct "grep -c 'Reload of opcodes refused' /tmp/h5_5a_host.out")
[ "${n:-0}" -ge 3 ] && pass "reloads: the host logged 'Reload of opcodes refused' $n times" ||
  failed "reloads: the host logged 'Reload of opcodes refused' ${n:-0} times (expected 3, one per zone)"

# 4. stop and start of one zone while the others run
p2=$(port_of "$z2")
ctl_send "stop $z2"
if wait_state "$z2" gone 60; then
  pass "stop: $z2 ended (port $p2 free)"
else
  failed "stop: $z2 still listed: $(status | tr '\n' ';')"
fi
# the status file drops the zone when its thread reports the end; the thread's thread_locals are destroyed after that
n=0
while [ -n "$(zone_pid "$z2")" ] && [ "$n" -lt 10 ]; do sleep 1; n=$((n + 1)); done
[ -z "$(zone_pid "$z2")" ] && pass "stop: no thread z:$z2 left (after ${n} s)" || failed "stop: thread z:$z2 still there after 10 s"
for z in $z1 $z3; do
  [ "$(zone_pid "$z")" = "$hpid" ] && pass "stop: $z runs on in $hpid" || failed "stop: $z is gone from the host"
done
run_quest h5_5a_others || true
ctl_send "start $z2"
if wait_state "$z2" running "$boot_wait"; then
  [ "$(port_of "$z2")" = "$p2" ] && pass "start: $z2 running again on port $p2" || failed "start: $z2 on $(port_of "$z2"), not $p2"
else
  failed "start: $z2 not running within ${boot_wait} s"
fi
run_quest h5_5a_back || true

# 4b. a start that boots no zone: boot_failed, its port and slot freed, never a sleeping thread world could boot a
#     zone in; repeated, the host's RSS does not grow with the failed starts (each one runs the per-zone teardown)
nfail() { n=$(inct "grep -c 'Zone \\[$bad_zone\\] did not start' /tmp/h5_5a_host.out 2>/dev/null || true"); echo "${n:-0}"; }
before=$(nfail)
ctl_send "start $bad_zone"
i=0
while [ "$i" -lt 60 ] && [ "$(nfail)" -le "$before" ]; do sleep 1; i=$((i + 1)); done
if [ "$(nfail)" -gt "$before" ]; then
  pass "bad start: $bad_zone reported boot_failed"
else
  failed "bad start: no boot_failed for $bad_zone within 60 s"
fi
[ -z "$(state_of "$bad_zone")" ] && pass "bad start: $bad_zone not listed (port and slot freed)" ||
  failed "bad start: $bad_zone listed: $(status | tr '\n' ';')"
[ -z "$(host_thread "$bad_zone")" ] && [ -z "$(host_thread .)" ] && pass "bad start: no sleeping thread left" ||
  failed "bad start: a thread for $bad_zone (or a sleeper) is left"
if [ "$bad_cycles" -gt 0 ]; then
  first=$(rss_kb) i=0
  while [ "$i" -lt "$bad_cycles" ]; do
    before=$(nfail)
    ctl_send "start $bad_zone"
    j=0
    while [ "$j" -lt 60 ] && [ "$(nfail)" -le "$before" ]; do sleep 1; j=$((j + 1)); done
    [ "$(nfail)" -gt "$before" ] || { failed "bad start $i: no boot_failed"; break; }
    i=$((i + 1))
  done
  last=$(rss_kb)
  growth=$((last - first))
  [ "$growth" -lt 10240 ] && pass "bad starts: $bad_cycles failed starts, RSS ${first} kB -> ${last} kB (+${growth} kB, under 10 MB)" ||
    failed "bad starts: RSS grew ${growth} kB over $bad_cycles failed starts (${first} -> ${last} kB)"
  n=$(status | wc -l)
  [ "$n" = 3 ] && pass "bad starts: the host still runs 3 zones" || failed "bad starts: the host runs $n zones: $(status | tr '\n' ';')"
fi

# 5. two players on two zones of the host
if [ -n "${USER2:-}" ] && [ -n "${PASS2:-}" ] && [ -n "${CHAR2:-}" ]; then
  qa=$(quest h5_5a_a.quest) qb=$(quest h5_5a_b.quest)
  timeout 200 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 150 --quest "$qa" > "$work/h5_5a_a.log" 2>&1 &
  pa=$!
  timeout 200 "$probe" "$host" "$USER2" "$PASS2" --char "$CHAR2" --seconds 150 --quest "$qb" > "$work/h5_5a_b.log" 2>&1 &
  pb=$!
  for x in a b; do
    rc=0
    eval "wait \$p$x" || rc=$?
    summary=$(grep -o 'QUEST SUMMARY: .*' "$work/h5_5a_$x.log" | tail -1)
    [ "$rc" = 0 ] && pass "two players, $x: ${summary#QUEST SUMMARY: }" ||
      { failed "two players, $x: ${summary:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/h5_5a_$x.log" | sed 's/^/  /'; }
  done
else
  echo "SKIP two players: set USER2, PASS2 and CHAR2 (a second GM account)"
fi

# 6. memory
echo "INFO memory, the host ($z1, $z2, $z3 in one process):"
inct "'$hs_mem' -p $hpid" 2>&1 | sed 's/^/  /'
echo "INFO memory, the zone processes (for the comparison: the same three zones as processes):"
inct "'$hs_mem' -n zone" 2>&1 | sed 's/^/  /'

# 7. stop and start cycles of one zone
if [ "$cycles" -gt 0 ]; then
  pc=$(port_of "$cycle_zone")
  first= fds_first= i=0 ok=1
  while [ "$i" -lt "$cycles" ]; do
    ctl_send "stop $cycle_zone"
    wait_state "$cycle_zone" gone 60 || { ok=0; failed "cycle $i: $cycle_zone did not stop"; break; }
    ctl_send "start $cycle_zone"
    wait_state "$cycle_zone" running "$boot_wait" || { ok=0; failed "cycle $i: $cycle_zone did not start"; break; }
    [ "$(port_of "$cycle_zone")" = "$pc" ] || { ok=0; failed "cycle $i: $cycle_zone on $(port_of "$cycle_zone"), not $pc"; break; }
    i=$((i + 1))
    [ "$i" = 1 ] && first=$(rss_kb) && fds_first=$(fd_count) && heap_first=$(heap_kb)
  done
  last=$(rss_kb)
  fds_last=$(fd_count)
  heap_last=$(heap_kb)
  if [ "$ok" = 1 ] && [ -n "$fds_first" ] && [ -n "$fds_last" ]; then
    # each zone thread's event loop gives back its fds (epoll, eventfd, pipes) when the thread ends: a host that kept
    # ~4 per stop ran out of fds after a few hundred starts and aborted (wave 9 live)
    [ $((fds_last - fds_first)) -lt 20 ] && pass "cycles: open fds ${fds_first} -> ${fds_last} (under +20)" ||
      failed "cycles: open fds grew ${fds_first} -> ${fds_last} over $cycles cycles"
  fi
  if [ "$ok" = 1 ] && [ -n "${heap_first:-}" ] && [ -n "$heap_last" ]; then
    # what the program holds (H5-9a): a leak grows it; RSS growing with it flat is memory the allocator keeps
    hg=$((heap_last - heap_first))
    [ "$hg" -lt 5120 ] && pass "cycles: heap in use ${heap_first} kB -> ${heap_last} kB (+${hg} kB, under 5 MB)" ||
      failed "cycles: heap in use grew ${hg} kB over $cycles cycles of $cycle_zone (a leak)"
  fi
  if [ "$ok" = 1 ] && [ -n "$first" ] && [ -n "$last" ]; then
    growth=$((last - first))
    [ "$growth" -lt 20480 ] && pass "cycles: $cycles stops and starts of $cycle_zone, RSS ${first} kB -> ${last} kB (+${growth} kB, under 20 MB)" ||
      failed "cycles: RSS grew ${growth} kB over $cycles cycles of $cycle_zone (${first} -> ${last} kB)"
  fi
  n=$(status | wc -l)
  [ "$n" = 3 ] && pass "cycles: the host still runs 3 zones" || failed "cycles: the host runs $n zones: $(status | tr '\n' ';')"
fi

# 8. SIGTERM: every zone saves and ends, then the host
qi=$(quest h5_5a_idle.quest)
timeout 200 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 150 --quest "$qi" > "$work/h5_5a_idle.log" 2>&1 &
pi=$!
sleep 25
docker exec "$ct" kill -TERM "$hpid"
i=0
while [ $i -lt 60 ] && docker exec "$ct" kill -0 "$hpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
if docker exec "$ct" kill -0 "$hpid" 2>/dev/null; then
  failed "sigterm: the host $hpid still runs after 60 s"
else
  pass "sigterm: the host $hpid ended after about $i s"
fi
wait "$pi" 2>/dev/null
hlog=$(inct "ls -t /server/logs/zone/zone_$hpid.log 2>/dev/null | head -1")
for z in $z1 $z2 $z3; do
  if inct "grep -q 'Zone \[$z\] ended (exit code \[0\], stop \[shutdown\]' '$hlog' /tmp/h5_5a_host.out"; then
    pass "sigterm: $z ended with stop [shutdown] (saved and kicked its players)"
  else
    failed "sigterm: no 'Zone [$z] ended (exit code [0], stop [shutdown]' line"
  fi
done
if inct "grep -q 'Zone host \[$hname\] ends' '$hlog' /tmp/h5_5a_host.out"; then
  pass "sigterm: the host logged its end"
else
  failed "sigterm: no 'Zone host [$hname] ends' line"
fi
crashed=$(inct "grep -l '\[Crash\]' /server/logs/zone/*_$hpid.log 2>/dev/null")
[ -z "$crashed" ] && pass "logs: no crash line in the host's logs" || { failed "logs: crash lines in: $crashed"; }
inct "cat '$hlog'" > "$work/h5_5a_host_$hpid.log" 2>/dev/null
hpid=
exit $fail
