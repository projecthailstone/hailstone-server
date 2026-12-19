#!/bin/sh
# Slice H5-5c, live checks (docs/server/zone-hosts.md H5-5c, 6.1-6.2): world boots zones into a zone host. One host
# started by hand inside the container with NO zones (`zonehost --host NAME --ports LOW-HIGH --control FIFO`) keeps a
# "ZoneHost" link to world; every zone of this test is booted into it by world. Steps:
#   0. preflight: the binary is there; none of Z1-Z4 runs anywhere; nothing listens on the block; the world console
#      answers (world_console.py, inside the container: a 127.0.0.1 connection is its admin);
#   1. the host connects: world's log has its hello ("Zone hosts: host [NAME] ... accepting"), the host's output has
#      "World [...] accepted", and world says how it boots ("boot order [hosts_first]" is needed while Spire's launcher
#      keeps sleeping legacy processes, which world otherwise asks first: see "Before it");
#   2. host_zones.quest: the player zones into Z1, Z2, Z3 (each booted on demand on the host as a dynamic zone:
#      "Zone hosts: booting" then "is up on host" in world's log, "Zone [Z] started" in the host's output),
#      `#zonebootup 0 Z4 static` (a GM boot routed to the host: "booting on host"; static, so it stays up), then
#      `#reload quest global` reaches every zone of the host. With USER2/PASS2/CHAR2 a second player zones through Z2,
#      Z3 at the same time (host_zones_b.quest). Each zone is booted once (one "booting [Z]" line per zone); Z4 runs
#      in the host process (thread z:Z4). The dynamic zones end at their empty timer (zone.shutdowndelay): their
#      "stop [idle]" ends are reported (INFO, not checked: the delay is the zone table's);
#   3. (MARIADB set) a `#content apply` with the player in Z1 and Z4 up: cap_edit.sql, host_zones_content.quest (the
#      ack counts every zone, at least these two, all taking it), cap_restore.sql, host_zones_content_restore.quest;
#   4. the console's `zonehost drain NAME`: world's next boot finds no host ("No zone host can take"), `undrain` again;
#   5. a zone stopped through world: the console's `zonehost stop NAME Z4` ends Z4's thread (the host stays), world
#      logs the host's answer and its zone.stopped; host_zones_back.quest zones into Z4, which world boots again;
#   6. kill -9 of the host while a player idles in Z1 (host_zones_idle.quest): world drops the host ("link ... gone"),
#      the player is disconnected (by the client's own 180 s no-data timeout: a killed host sends nothing); the host
#      is started again; after RELOG_WAIT the player logs back in (host_zones_relog.quest): Z1 boots again on the
#      restarted host;
#   7. host shutdown through world: Z2 and Z3 booted static through the console (`zonehost boot Z static`), then the
#      console's `zonehost shutdown NAME`: every zone ends "stop [shutdown]" (saves and kicks its players), the host
#      exits 0 within 60 s, and no zone log of the host has a "[Crash]" line.
#
# Before it: world's own zone port pool must stay below the block (as for h5_5a.sh: eqemu_config.json
# server.zones.ports high 7049). World asks a sleeping legacy process before a host (zone-hosts.md 6.2), and Spire's
# launcher keeps sleepers on the test server until D5-4b, so for this run set "zone_host": {"boot_order":
# "hosts_first"} in hailstorm.json and restart world (put it back after: the key is read at world's start). Install
# the build's bin/zone (bin/zonehost is a link to it) and bin/world.
#
# Usage: host_zones.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CONTAINER    the server container (default hailstorm-server)
#   ZONEHOST_BIN the host binary inside the container (default /server/bin/zonehost)
#   HOST_NAME    the host's name (default t1); HOST_PORTS its block (default 7050-7074)
#   HOST_ZONES   four zones, comma separated (default qeynos2,qeynos,freporte,qcat); none may run elsewhere
#   CTL          the control FIFO inside the container (default /tmp/hs_host_zones.ctl)
#   BOOT_WAIT    seconds for a zone to boot (default 180); RELOG_WAIT seconds before the relog of step 6 (default 30:
#                the killed host's leases lapse first, cluster.holder_dead_s 15)
#   CONSOLE_PORT world's telnet console port inside the container (default 9000)
#   USER2 PASS2 CHAR2  a second GM account and character for step 2's second player (skipped without them)
#   MARIADB      the client command for the content database, one string (as for h5_5b.sh); unset: step 3 skipped
#   PLAYPROBE    default playprobe on PATH (EQ_GAME_DIR set as for live_smoke.sh); HOST_ZONES_LOGS where the quests'
#                and the host's logs are copied (default /tmp)
#   CHAR is a GM (status 255). It ends in Z1, which ran on the host: its next login boots Z1 where world finds room.
set -u
[ $# -eq 4 ] || { sed -n '2,48p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
registry=$(cd "$here/../../content_registry/smoke" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
bin=${ZONEHOST_BIN:-/server/bin/zonehost}
hname=${HOST_NAME:-t1}
ports=${HOST_PORTS:-7050-7074}
zones=${HOST_ZONES:-qeynos2,qeynos,freporte,qcat}
ctl=${CTL:-/tmp/hs_host_zones.ctl}
boot_wait=${BOOT_WAIT:-180}
relog_wait=${RELOG_WAIT:-30}
cport=${CONSOLE_PORT:-9000}
logs=${HOST_ZONES_LOGS:-/tmp}
z1=$(echo "$zones" | cut -d, -f1) z2=$(echo "$zones" | cut -d, -f2) z3=$(echo "$zones" | cut -d, -f3)
z4=$(echo "$zones" | cut -d, -f4)
low=${ports%-*} hi=${ports#*-}
hout=/tmp/host_zones_host.out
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
  docker exec "$ct" sh -c "cat $hout" > "$work/host_zones_host.log" 2>/dev/null
  cp "$work"/*.log "$logs"/ 2>/dev/null
  rm -rf "$work"
}
trap cleanup EXIT
inct() { docker exec "$ct" sh -c "$1"; }
wconsole() { docker exec -i "$ct" python3 - "$1" --port "$cport" --wait "${2:-2}" < "$here/world_console.py"; }

zone_pid() { # the pid of the process that has a thread named z:$1 (empty when none)
  inct "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$1' ] && echo \$f; done" \
    2>/dev/null | head -1 | cut -d/ -f3
}
status() { inct "cat '$ctl.status' 2>/dev/null" | tail -n +2; }
state_of() { status | awk -v z="$1" '$1 == z && $2 == 0 { print $4 }'; }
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
wlog=$(inct "ls -t /server/logs/world_*.log 2>/dev/null | head -1")
wl_mark() { inct "wc -l < '$wlog'" 2>/dev/null || echo 0; }
wl_since() { inct "tail -n +$(($1 + 1)) '$wlog'"; } # world's log lines after a mark
wait_wlog() { # MARK PATTERN SECONDS: until world's log has PATTERN after MARK
  ww=0
  while [ "$ww" -lt "$3" ]; do
    wl_since "$1" | grep -q -- "$2" && return 0
    sleep 1; ww=$((ww + 1))
  done
  return 1
}
start_host() {
  inct "rm -f '$ctl.status'; cd /server && nohup '$bin' --host '$hname' --ports '$ports' --control '$ctl' \
    >> $hout 2>&1 &"
  i=0
  hpid=
  while [ "$i" -lt 20 ] && [ -z "$hpid" ]; do
    sleep 1; i=$((i + 1))
    hpid=$(inct "pgrep -n -f -- '^$bin --host $hname '")
  done
  [ -n "$hpid" ]
}
quest() { # quest FILE -> $work/FILE with the zones and characters filled in
  sed -e "s/@Z1@/$z1/g" -e "s/@Z2@/$z2/g" -e "s/@Z3@/$z3/g" -e "s/@Z4@/$z4/g" "$here/$1" > "$work/$1"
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
sql() {
  if ! $MARIADB < "$registry/$1.sql" > "$work/$1.out" 2>&1; then
    failed "$1.sql:"; sed 's/^/  /' "$work/$1.out"; return 1
  fi
}
on_host() { # ZONE: listed running in the status file and its thread in the host process
  [ "$(state_of "$1")" = running ] && [ "$(zone_pid "$1")" = "$hpid" ]
}

# 0. preflight
inct "[ -x '$bin' ]" || { failed "no $bin in $ct (install the build's bin/zone; bin/zonehost links to it)"; exit 1; }
for z in $z1 $z2 $z3 $z4; do
  p=$(zone_pid "$z")
  [ -z "$p" ] || { failed "zone $z already runs in process $p: stop it first (#zoneshutdown $z) or set HOST_ZONES"; exit 1; }
done
busy=
for h in $(inct "cat /proc/net/udp /proc/net/udp6 2>/dev/null" | awk 'NR > 1 && $2 ~ /:/ { n = split($2, a, ":"); print a[n] }' | sort -u); do
  p=$((0x$h))
  [ "$p" -ge "$low" ] && [ "$p" -le "$hi" ] && busy="$busy $p"
done
[ -z "$busy" ] || { failed "UDP ports in use in the block $ports:$busy (world's pool must end below $low)"; exit 1; }
wconsole "zonestatus" > "$work/zonestatus.txt" 2>&1 || { failed "world console: no answer on port $cport"; cat "$work/zonestatus.txt"; exit 1; }
sleepers=$(grep -o '[0-9]* zones available' "$work/zonestatus.txt" | cut -d' ' -f1)
pass "preflight: $bin, zones $zones not running, block $ports free, world console up (${sleepers:-?} sleeping legacy processes)"
inct ": > $hout"

# 1. the host connects to world
m=$(wl_mark)
start_host || { failed "host: no process after 20 s"; inct "tail -20 $hout" | sed 's/^/  /'; exit 1; }
if wait_wlog "$m" "Zone hosts: host \[$hname\].*accepting" 30; then
  pass "link: world has host $hname's hello (pid $hpid): $(wl_since "$m" | grep -o "Zone hosts: host \[$hname\].*" | tail -1)"
else
  failed "link: no hello of host $hname in $wlog within 30 s"
  inct "tail -20 $hout" | sed 's/^/  /'
  exit 1
fi
inct "grep -q 'World \[.*\] accepted at epoch' $hout" && pass "link: the host accepted world's hello" ||
  failed "link: the host has no 'World [...] accepted' line"
# world logs its boot order once, at its first boot decision (HostsFirst() is read once): look through the whole log
order=$(wl_since 0 | grep -o 'boot order \[[a-z_]*\]' | tail -1)
if [ "${sleepers:-0}" -gt 0 ] && [ "$order" != "boot order [hosts_first]" ]; then
  failed "link: world has ${sleepers} sleeping legacy processes and ${order:-no boot order line}: set zone_host.boot_order hosts_first (see Before it)"
  exit 1
fi
pass "link: ${order:-boot order not logged}, ${sleepers:-0} sleepers"
wconsole "zonehosts" > "$work/zonehosts.txt"
grep -q "Host $hname :: 0 of [0-9]* zones" "$work/zonehosts.txt" && pass "console: $(grep "Host $hname" "$work/zonehosts.txt")" ||
  { failed "console: zonehosts does not list $hname with 0 zones"; sed 's/^/  /' "$work/zonehosts.txt"; }

# 2. zone-ins boot the zones on the host; a GM boot; the reload broadcast
m=$(wl_mark)
h0=$(inct "wc -l < $hout")
if [ -n "${USER2:-}" ] && [ -n "${PASS2:-}" ] && [ -n "${CHAR2:-}" ]; then
  qb=$(quest host_zones_b.quest)
  timeout 360 "$probe" "$host" "$USER2" "$PASS2" --char "$CHAR2" --seconds 300 --quest "$qb" > "$work/host_zones_b.log" 2>&1 &
  pb=$!
else
  pb=
  echo "SKIP second player: set USER2, PASS2 and CHAR2 (a second GM account)"
fi
run_quest host_zones || true
if [ -n "$pb" ]; then
  rc=0; wait "$pb" || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/host_zones_b.log" | tail -1)
  [ "$rc" = 0 ] && pass "second player: ${summary#QUEST SUMMARY: }" || failed "second player: ${summary:-no summary (exit $rc)}"
fi
for z in $z1 $z2 $z3 $z4; do
  n=$(wl_since "$m" | grep -c "Zone hosts: booting \[$z\]")
  [ "$n" = 1 ] && pass "boot: world booted $z once" || failed "boot: world sent $n boots of $z (want 1)"
  wl_since "$m" | grep -q "Zone hosts: \[$z\] is up on host \[$hname\]" && pass "boot: world saw $z up on $hname" ||
    failed "boot: no '[$z] is up on host [$hname]' in world's log"
  inct "tail -n +$((h0 + 1)) $hout | grep -q 'Zone \[$z\] started on port'" && pass "boot: the host started $z" ||
    failed "boot: no 'Zone [$z] started' in the host's output"
done
wl_since "$m" | grep -q "Zone hosts: booting \[$z4\].*gm_boot" && pass "gm boot: $z4 went to the host as gm_boot" ||
  failed "gm boot: no gm_boot of $z4 in world's log"
on_host "$z4" && pass "gm boot: $z4 (static) runs in the host process $hpid" ||
  failed "gm boot: $z4 not on the host: state '$(state_of "$z4")', thread in '$(zone_pid "$z4")'"
for z in $z1 $z2 $z3 $z4; do
  f=$(inct "ls -t /server/logs/zone/${z}_version_*_$hpid.log 2>/dev/null | head -1")
  n=$([ -n "$f" ] && inct "grep -c 'Reloading \[' '$f'" || echo 0)
  [ "${n:-0}" -ge 1 ] && pass "reload: $z applied it" || failed "reload: $z has no 'Reloading [' line (${f:-no log})"
done

# 3. a content apply with the host's zones up
if [ -n "${MARIADB:-}" ]; then
  if sql cap_edit; then
    run_quest host_zones_content || true
    ack=$(grep -o 'Content version [0-9]*: [0-9]* of [0-9]* zones took it' "$work/host_zones_content.log" | head -1)
    took=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\1/p')
    count=$(echo "$ack" | sed -n 's/.*: \([0-9]*\) of \([0-9]*\) zones.*/\2/p')
    if [ -n "$count" ] && [ "$count" -ge 2 ] && [ "$took" = "$count" ]; then
      pass "content apply: $ack"
    else
      failed "content apply: ${ack:-no ack line} (want X of Y with X = Y >= 2)"
    fi
    sql cap_restore && run_quest host_zones_content_restore || true
  fi
else
  echo "SKIP content apply: set MARIADB (the content database client command)"
fi
idle=$(inct "tail -n +$((h0 + 1)) $hout | grep -o 'Zone \[[a-z0-9_]*\] ended (exit code \[[0-9-]*\], stop \[idle\]'" | cut -d'[' -f2 | cut -d']' -f1 | tr '\n' ' ')
echo "INFO dynamic zones ended at their empty timer (stop [idle]) so far: ${idle:-none}"

# 4. drain: world boots nothing there; undrain
m=$(wl_mark)
wconsole "zonehost drain $hname 60" > "$work/drain.txt"
wait_wlog "$m" "Host \[$hname\] did \[host.drain\]" 10 && pass "drain: the host took host.drain" ||
  { failed "drain: no answer in world's log"; cat "$work/drain.txt"; }
wconsole "zonehost boot ${DRAIN_ZONE:-qeytoqrg}" > "$work/drain_boot.txt"
grep -q "No zone host can take" "$work/drain_boot.txt" && pass "drain: world finds no host for a new zone" ||
  { failed "drain: a boot still went to a host:"; sed 's/^/  /' "$work/drain_boot.txt"; }
m=$(wl_mark)
wconsole "zonehost undrain $hname" > /dev/null
wait_wlog "$m" "Host \[$hname\] did \[host.undrain\]" 10 && pass "undrain: the host takes zones again" ||
  failed "undrain: no answer in world's log"

# 5. a zone stopped through world, then booted again by a zone-in
m=$(wl_mark)
wconsole "zonehost stop $hname $z4" > "$work/stop.txt"
if wait_state "$z4" gone 60; then
  pass "stop: $z4 ended on the host"
else
  failed "stop: $z4 still listed: $(status | tr '\n' ';')"
fi
wait_wlog "$m" "Host \[$hname\] did \[zone.stop\] for $z4" 10 && pass "stop: world logged the host's answer" ||
  failed "stop: no 'did [zone.stop] for $z4' in world's log"
wl_since "$m" | grep -q "Zone hosts: \[$z4\] ended on host \[$hname\] (stop \[shutdown\]" &&
  pass "stop: zone.stopped (shutdown) reached world" || failed "stop: no zone.stopped of $z4 in world's log"
docker exec "$ct" kill -0 "$hpid" 2>/dev/null && pass "stop: the host runs on" || failed "stop: the host is gone"
m=$(wl_mark)
run_quest host_zones_back || true
wl_since "$m" | grep -q "Zone hosts: booting \[$z4\]" && pass "stop: world booted $z4 again on a zone-in" ||
  failed "stop: no new boot of $z4 in world's log"
wl_since "$m" | grep -q "Zone hosts: \[$z4\] is up on host \[$hname\]" && pass "stop: $z4 up on $hname again" ||
  failed "stop: $z4 not up on $hname again"

# 6. kill -9 of the host: the player is disconnected, the host restarts, the zone boots again on it
qi=$(quest host_zones_idle.quest)
timeout 320 stdbuf -oL "$probe" "$host" "$user" "$pass" --char "$char" --seconds 280 --quest "$qi" > "$work/host_zones_idle.log" 2>&1 &
pi=$!
sleep 20
on_host "$z1" && pass "kill -9: the player idles in $z1 on the host" || failed "kill -9: $z1 is not on the host"
m=$(wl_mark)
old=$hpid
docker exec "$ct" kill -KILL "$old"
wait_wlog "$m" "Zone hosts: host \[$hname\] link \[[0-9]*\] gone" 30 && pass "kill -9: world dropped the host's link" ||
  failed "kill -9: no 'link ... gone' of $hname in world's log"
# A killed host sends nothing, so the client finds the link dead at its no-data timeout: 180 s from the last packet
# it got (the stock client's NetMgr, and the probe's SessionOptions::idle_timeout), as with any crashed zone process.
i=0
while [ "$i" -lt 210 ] && kill -0 "$pi" 2>/dev/null; do sleep 1; i=$((i + 1)); done
if kill -0 "$pi" 2>/dev/null; then
  failed "kill -9: the idle player is still connected after 210 s"
  kill "$pi" 2>/dev/null
elif grep -q '^final state: disconnected lost the connection to the zone server' "$work/host_zones_idle.log"; then
  pass "kill -9: the idle player was disconnected (after ${i} s, the client's 180 s no-data timeout)"
  grep -m1 '^final state:' "$work/host_zones_idle.log" | sed 's/^/  /'
else
  failed "kill -9: the idle player's run ended without losing the zone link"
  grep -m1 '^final state:' "$work/host_zones_idle.log" | sed 's/^/  /'
fi
m=$(wl_mark)
start_host || { failed "restart: no host process"; exit 1; }
wait_wlog "$m" "Zone hosts: host \[$hname\].*accepting" 30 && pass "restart: the host ($hpid) is back in world's list" ||
  failed "restart: no hello of the restarted host"
sleep "$relog_wait"
m=$(wl_mark)
run_quest host_zones_relog || true
wl_since "$m" | grep -q "Zone hosts: \[$z1\] is up on host \[$hname\]" && pass "restart: $z1 booted again on the restarted host" ||
  failed "restart: $z1 not booted again on $hname"

# 7. host shutdown through world: two static zones, then host.shutdown
m=$(wl_mark)
for z in $z2 $z3; do
  [ -n "$(state_of "$z")" ] || wconsole "zonehost boot $z static" > /dev/null
done
for z in $z2 $z3; do
  wait_state "$z" running "$boot_wait" && pass "shutdown: $z runs on the host (booted through the console)" ||
    failed "shutdown: $z not running on the host"
done
running=$(status | awk '$4 == "running"' | wc -l)
h0=$(inct "wc -l < $hout")
m=$(wl_mark)
wconsole "zonehost shutdown $hname" > "$work/shutdown.txt"
i=0
while [ "$i" -lt 60 ] && docker exec "$ct" kill -0 "$hpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
if docker exec "$ct" kill -0 "$hpid" 2>/dev/null; then
  failed "shutdown: the host $hpid still runs after 60 s"
  done_pid=
else
  pass "shutdown: the host ended ${i} s after world's host.shutdown"
  done_pid=$hpid
  hpid=
fi
wait_wlog "$m" "Host \[$hname\] did \[host.shutdown\]" 5 && pass "shutdown: the host answered host.shutdown" ||
  failed "shutdown: no 'did [host.shutdown]' in world's log"
n=$(inct "tail -n +$((h0 + 1)) $hout | grep -cE 'ended \(exit code \[[0-9-]*,?\],? stop \[shutdown'")
[ "${n:-0}" -ge "$running" ] && pass "shutdown: $n zone ends with stop [shutdown] ($running zones ran)" ||
  failed "shutdown: ${n:-0} 'stop [shutdown]' ends, $running zones ran"
inct "tail -n +$((h0 + 1)) $hout | grep -q 'Zone host \[$hname\] ends'" && pass "shutdown: the host logged its end" ||
  failed "shutdown: no end line in the host's output"
wait_wlog "$m" "Zone hosts: host \[$hname\] link \[[0-9]*\] gone" 10 && pass "shutdown: world dropped the host" ||
  failed "shutdown: world still lists the host"
crashed=$(inct "grep -l '\[Crash\]' /server/logs/zone/*_${done_pid:-none}.log /server/logs/zone/*_$old.log 2>/dev/null")
[ -z "$crashed" ] && pass "shutdown: no [Crash] line in the host's zone logs" || failed "shutdown: [Crash] in $crashed"

[ "$fail" = 0 ] && echo "host_zones: all checks passed" || echo "host_zones: some checks FAILED"
exit "$fail"
