#!/bin/sh
# Slice H5-9a, live checks (docs/server/zone-hosts.md H5-9a): a zone host's memory over stops and starts of its
# zones. Wave 9's host grew about 1 MB per stop and start of freporte (48 MB over 50 cycles): the map's raycast mesh
# leaked its first face-normal buffer at every boot. No player is needed. Steps:
#   0. preflight: the binary is there; no zone process already runs the zones; nothing listens on the block;
#   1. a host started by hand in the container with HOST_ZONES (default qeynos2,qeynos,freporte) on a control FIFO;
#   2. memory before: hs_mem.sh on the host, and the host's own heap numbers (`mem` on the FIFO: <FIFO>.mem);
#   3. for each zone of CYCLE_ZONES (default freporte,soldungb; a zone not in HOST_ZONES is started first): CYCLES
#      (default 50) stops and starts while the others run; after the first and the last cycle the heap's in_use (what
#      the program holds) and the RSS. PASS when RSS grows by less than 20 MB (h5_5a.sh's limit) and in_use by less
#      than INUSE_MB (default 5): in_use growing is a leak, RSS growing with in_use flat is memory the allocator keeps;
#      the line says which;
#   4. memory after: hs_mem.sh again, `mem trim` (what a trim gives back);
#   5. `shutdown` on the FIFO: the host ends within 60 s. With ASAN=1 (ZONEHOST_BIN an ASan build:
#      cmake -DEQEMU_SANITIZE=address, target zone) LeakSanitizer's report at the end is read: PASS when every leak
#      left is a kept event loop's (zone-hosts.md H5-5a: a zone thread's loop memory stays allocated, about 3 KB per
#      zone thread), with the other leaks listed.
#
# Before it: world's own zone port pool must stay below the block (h5_5a.sh: world's ports 7000-7049, a block in
# 7050-7099), and world must run (the zones connect to it). Install bin/zonehost (a link to zone), or point
# ZONEHOST_BIN at a build's bin/zone.
#
# Usage: h5_9a_mem.sh                     (run where docker is)
#   CONTAINER    the server container (default hailstorm-server)
#   ZONEHOST_BIN the host binary inside the container (default /server/bin/zonehost)
#   HOST_NAME    the host's name (default t9); HOST_PORTS its block (default 7075-7099)
#   HOST_ZONES   the zones started with the host (default qeynos2,qeynos,freporte); none may run elsewhere
#   CYCLE_ZONES  the zones stopped and started (default freporte,soldungb); CYCLES per zone (default 50)
#   INUSE_MB     the in_use growth allowed per cycled zone (default 5); RSS_MB the RSS growth (default 20)
#   CTL          the control FIFO inside the container (default /tmp/hs_h5_9a.ctl)
#   BOOT_WAIT    seconds for a zone to boot (default 180)
#   ASAN=1       the binary is an ASan build: read LeakSanitizer's report at the end (in the host's output); RSS and
#                in_use are not checked (ASan's allocator holds freed memory; the .mem
#                line reads allocator=sanitizer, heap numbers 0)
#   HS_MEM       hs_mem.sh inside the container (default /src/utils/scripts/hs_mem.sh)
#   H5_9A_LOGS   where the host's output is copied (default /tmp)
set -u
case "${1:-}" in -h|--help) sed -n '2,35p' "$0"; exit 2 ;; esac
ct=${CONTAINER:-hailstorm-server}
bin=${ZONEHOST_BIN:-/server/bin/zonehost}
hname=${HOST_NAME:-t9}
ports=${HOST_PORTS:-7075-7099}
zones=${HOST_ZONES:-qeynos2,qeynos,freporte}
cycle_zones=${CYCLE_ZONES:-freporte,soldungb}
cycles=${CYCLES:-50}
inuse_mb=${INUSE_MB:-5}
rss_mb=${RSS_MB:-20}
ctl=${CTL:-/tmp/hs_h5_9a.ctl}
boot_wait=${BOOT_WAIT:-180}
asan=${ASAN:-0}
hs_mem=${HS_MEM:-/src/utils/scripts/hs_mem.sh}
logs=${H5_9A_LOGS:-/tmp}
low=${ports%-*}
hout=/tmp/hs_h5_9a.host.out
hpid=
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
inct() { docker exec "$ct" sh -c "$1"; }
cleanup() {
  if [ -n "$hpid" ] && inct "kill -0 $hpid" 2>/dev/null; then
    echo "  (stopping the host $hpid)"
    inct "kill -TERM $hpid" 2>/dev/null
  fi
  docker cp "$ct:$hout" "$logs/h5_9a.host.out" >/dev/null 2>&1
}
trap cleanup EXIT

status() { inct "cat '$ctl.status' 2>/dev/null" | tail -n +2; }
state_of() { status | awk -v z="$1" '$1 == z { print $4 }'; }
wait_state() { # zone state seconds ("gone": not listed)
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
# the host's heap numbers: `mem` (or `mem trim`) on the FIFO, then <FIFO>.mem's line ("before" or "trimmed")
heap() { # [trim] -> prints the line
  inct "rm -f '$ctl.mem'"
  ctl_send "mem${1:+ $1}"
  hw=0
  while [ "$hw" -lt 20 ]; do
    l=$(inct "cat '$ctl.mem' 2>/dev/null")
    [ -n "$l" ] && break
    sleep 0.5; hw=$((hw + 1))
  done
  if [ -n "${1:-}" ]; then echo "$l" | grep '^trimmed' || echo "$l" | grep '^untrimmed'; else echo "$l" | head -1; fi
}
field() { echo "$1" | tr ' ' '\n' | awk -F= -v k="$2" '$1 == k { print $2 }'; }

# 0. preflight
inct "test -x '$bin'" || { echo "FAIL no host binary $bin in $ct"; exit 1; }
old_ifs=$IFS; IFS=,
for z in $zones $cycle_zones; do
  IFS=$old_ifs
  if inct "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$z' ] && echo \$f; done" 2>/dev/null |
    grep -q .; then
    echo "FAIL $z already runs in a zone process or host: stop it first"; exit 1
  fi
  IFS=,
done
IFS=$old_ifs
if inct "ss -ulpn 2>/dev/null | grep -q ':$low '"; then echo "FAIL something listens on $low (the block's first port)"; exit 1; fi
pass "preflight: $bin, the zones run nowhere, the block $ports is free"

# 1. the host
inct "rm -f '$ctl' '$ctl.status' '$ctl.mem'"
if [ "$asan" = 1 ]; then
  docker exec -d -e "ASAN_OPTIONS=detect_leaks=1:malloc_context_size=30:detect_odr_violation=0" \
    -e UBSAN_OPTIONS=print_stacktrace=0 "$ct" sh -c \
    "cd /server && exec '$bin' --host '$hname' --ports '$ports' --zones '$zones' --control '$ctl' > '$hout' 2>&1"
else
  docker exec -d "$ct" sh -c \
    "cd /server && exec '$bin' --host '$hname' --ports '$ports' --zones '$zones' --control '$ctl' > '$hout' 2>&1"
fi
sleep 2
hpid=$(inct "pgrep -f -- '--host $hname --ports $ports'" | head -1)
[ -n "$hpid" ] || { echo "FAIL the host did not start (see $logs/h5_9a.host.out)"; exit 1; }
nz=$(echo "$zones" | tr ',' '\n' | grep -c .)
bw=0
while [ "$bw" -lt "$boot_wait" ] && [ "$(status | awk '$4 == "running"' | wc -l)" -lt "$nz" ]; do sleep 1; bw=$((bw + 1)); done
[ "$(status | awk '$4 == "running"' | wc -l)" -ge "$nz" ] && pass "host $hpid runs $zones" ||
  { failed "the host runs $(status | tr '\n' ';') after $boot_wait s"; exit 1; }

# 2. memory before
echo "INFO memory before (hs_mem.sh):"
inct "'$hs_mem' -p $hpid" 2>&1 | sed 's/^/  /'
echo "INFO heap before: $(heap)"

# 3. the cycles
old_ifs=$IFS; IFS=,
for z in $cycle_zones; do
  IFS=$old_ifs
  if [ -z "$(state_of "$z")" ]; then
    ctl_send "start $z"
    wait_state "$z" running "$boot_wait" || { failed "$z did not start"; IFS=,; continue; }
  fi
  i=0 ok=1 h_first= h_last=
  while [ "$i" -lt "$cycles" ]; do
    ctl_send "stop $z"
    wait_state "$z" gone 60 || { ok=0; failed "cycle $i: $z did not stop"; break; }
    ctl_send "start $z"
    wait_state "$z" running "$boot_wait" || { ok=0; failed "cycle $i: $z did not start"; break; }
    i=$((i + 1))
    if [ "$i" = 1 ]; then h_first=$(heap); fi
  done
  h_last=$(heap)
  echo "INFO $z after cycle 1: $h_first"
  echo "INFO $z after cycle $i: $h_last"
  if [ "$ok" = 1 ] && [ "$asan" != 1 ]; then
    r1=$(field "$h_first" rss_kb) r2=$(field "$h_last" rss_kb)
    u1=$(field "$h_first" in_use) u2=$(field "$h_last" in_use)
    if [ -n "$r1" ] && [ -n "$r2" ] && [ -n "$u1" ] && [ -n "$u2" ]; then
      rg=$((r2 - r1)) ug=$(((u2 - u1) / 1024))
      kind="flat"
      [ "$ug" -ge $((inuse_mb * 1024)) ] && kind="a leak (the program holds more)"
      [ "$ug" -lt $((inuse_mb * 1024)) ] && [ "$rg" -ge $((rss_mb * 1024)) ] && kind="allocator retention (in_use flat)"
      [ "$rg" -lt $((rss_mb * 1024)) ] && pass "$z: $cycles cycles, RSS +$rg kB (under $rss_mb MB)" ||
        failed "$z: RSS grew $rg kB over $cycles cycles ($kind)"
      [ "$ug" -lt $((inuse_mb * 1024)) ] && pass "$z: heap in use +$ug kB (under $inuse_mb MB)" ||
        failed "$z: heap in use grew $ug kB over $cycles cycles ($kind)"
    else
      failed "$z: no heap numbers from the host (an older build without the mem command?)"
    fi
  fi
  IFS=,
done
IFS=$old_ifs

# 4. memory after
echo "INFO memory after (hs_mem.sh):"
inct "'$hs_mem' -p $hpid" 2>&1 | sed 's/^/  /'
echo "INFO heap after a trim: $(heap trim)"

# 5. the end
ctl_send shutdown
ew=0
while [ "$ew" -lt 60 ] && inct "kill -0 $hpid" 2>/dev/null; do sleep 1; ew=$((ew + 1)); done
if inct "kill -0 $hpid" 2>/dev/null; then failed "the host did not end within 60 s of shutdown"; else
  pass "the host ended ${ew} s after shutdown"; hpid=; fi
if [ "$asan" = 1 ]; then
  rep=$(inct "sed -n '/ERROR: LeakSanitizer/,\$p' '$hout'")
  if [ -z "$rep" ]; then
    pass "LeakSanitizer: no report (no leak)"
  else
    echo "$rep" > "$logs/h5_9a.asan"
    # each leak's first frames of ours; a kept event loop's leaks (EventLoop and the handles linked in it) are known
    other=$(echo "$rep" | awk '
      /^(Direct|Indirect) leak of/ { if (head != "") print head "|" frames; head = $0; frames = ""; n = 0; next }
      /^    #[0-9]+ / && head != "" && n < 6 { frames = frames " " $4; n++ }
      END { if (head != "") print head "|" frames }' |
      grep '^Direct' | grep -v 'EventLoop' || true)
    if [ -z "$other" ]; then
      pass "LeakSanitizer: only kept event loops' memory ($(echo "$rep" | grep -c '^Indirect leak') indirect stacks; $logs/h5_9a.asan)"
    else
      failed "LeakSanitizer: direct leaks ($logs/h5_9a.asan):"
      echo "$other" | sed 's/^/  /'
    fi
  fi
fi

[ "$fail" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit "$fail"
