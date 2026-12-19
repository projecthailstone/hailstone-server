#!/bin/sh
# Slice ZX, live checks (docs/server/zone-hosts.md ZX): a static zone ends cleanly on SIGTERM, with no heap error
# ("corrupted double-linked list" after "Proper zone shutdown complete" before ZX) and no hang, in three cases:
#   A. the zone never had a player;
#   B. a player came in and left (zx_exit_visit.quest), then SIGTERM;
#   C. a player is still in the zone when SIGTERM comes (zx_exit_stay.quest): saved, kicked, then the exit;
#   D. a GM in the zone types `#shutdown confirm` (zx_exit_shutdown.quest): no signal, the zone ends by itself.
# For each case the zone runs as `ZONE_BIN ZONE:ZONE_PORT` inside the server container (from /server), and passes
# when, within EXIT_WAIT seconds of the SIGTERM (D: of the command), it has exited with status 0, logged "Proper zone shutdown complete."
# and printed none of: corrupted, double free, free():, malloc():, AddressSanitizer, Segmentation, [Crash].
# A zone still running after EXIT_WAIT is a hang: it gets SIGKILL and the case fails.
#
# Usage: zx_exit.sh HOST[:PORT] USER PASS CHAR        (run where docker and playprobe are)
#   CHAR is a GM (status 255). Nothing else may have ZONE booted (no dynamic zone process in it), so world sends the
#   player to this static zone; ZONE_PORT must be free and inside the zone port range.
#   CONTAINER  the server container (default hailstorm-server)
#   ZONE_BIN   the zone binary inside the container (default /server/bin/zone); for an ASan build use the one from
#              a build dir configured with -fsanitize=address (zone-hosts.md ZX shows how), with ZONE_ENV below
#   ZONE_ENV   environment for the zone (default HS_TICK_STATS=0), e.g. "ASAN_OPTIONS=detect_leaks=0"
#   ZONE       default qeynos2 (the quests zone there: change them too for another zone); ZONE_PORT default 7095
#   CASES      default "A B C D"; EXIT_WAIT default 30; PLAYPROBE default playprobe on PATH (EQ_GAME_DIR set as for
#              live_smoke.sh); ZX_LOGS where each case's zone output is copied (default /tmp)
set -eu
[ $# -eq 4 ] || { sed -n '2,25p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
bin=${ZONE_BIN:-/server/bin/zone}
zenv=${ZONE_ENV:-HS_TICK_STATS=0}
zone=${ZONE:-qeynos2}
port=${ZONE_PORT:-7095}
wait_s=${EXIT_WAIT:-30}
logs=${ZX_LOGS:-/tmp}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
# The zone process only: its command line is exactly "$bin $zone:$port" (env execs it). The sh wrapper that records
# its exit status has the same words inside its own command line, so a plain `pgrep -f "$bin $zone:$port"` matched
# (and pkill signalled) the wrapper too, which died on the SIGTERM before writing the status.
pattern="^$bin $zone:$port\$"

running() { docker exec "$ct" pgrep -f "$pattern" >/dev/null 2>&1; }

start_zone() { # $1 case
  docker exec "$ct" sh -c "rm -f /tmp/zx_exit_$1.out /tmp/zx_exit_$1.rc"
  docker exec -d "$ct" sh -c "cd /server && env $zenv $bin $zone:$port > /tmp/zx_exit_$1.out 2>&1; echo \$? > /tmp/zx_exit_$1.rc"
  i=0
  while [ $i -lt 120 ]; do
    if docker exec "$ct" grep -q "Starting EQ Network server on port \[$port\]" "/tmp/zx_exit_$1.out" 2>/dev/null; then
      sleep 3 # world registration
      return 0
    fi
    i=$((i + 1)); sleep 1
  done
  echo "FAIL $1: the zone did not open its port in 120 s"; return 1
}

stop_and_check() { # $1 case; $2 (what ended it, e.g. "#shutdown"): no SIGTERM, wait for an exit of its own
  [ -n "${2:-}" ] || docker exec "$ct" pkill -TERM -f "$pattern" || true
  i=0
  while running && [ $i -lt "$wait_s" ]; do i=$((i + 1)); sleep 1; done
  hung=0
  if running; then
    hung=1
    docker exec "$ct" pkill -KILL -f "$pattern" || true
    sleep 1
  fi
  j=0 # the wrapper writes the status just after the zone exits
  until docker exec "$ct" test -s "/tmp/zx_exit_$1.rc" || [ $j -ge 5 ]; do j=$((j + 1)); sleep 1; done
  docker exec "$ct" cat "/tmp/zx_exit_$1.out" > "$work/$1.out" 2>/dev/null || true
  cp "$work/$1.out" "$logs/zx_exit_$1.out" 2>/dev/null || true
  rc=$(docker exec "$ct" cat "/tmp/zx_exit_$1.rc" 2>/dev/null || echo none)
  bad=$(grep -n -E 'corrupted|double free|free\(\): |malloc\(\): |AddressSanitizer|Segmentation|\[Crash\]' "$work/$1.out" | head -5 || true)
  if [ "$hung" = 1 ]; then
    echo "FAIL $1: still running ${wait_s} s after ${2:-SIGTERM} (killed)"; fail=1
  elif [ -n "$bad" ]; then
    echo "FAIL $1: heap or crash lines in the zone's output:"; echo "$bad" | sed 's/^/  /'; fail=1
  elif ! grep -q "Proper zone shutdown complete" "$work/$1.out"; then
    echo "FAIL $1: no 'Proper zone shutdown complete.' line"; fail=1
  elif [ "$rc" != 0 ]; then
    echo "FAIL $1: exit status $rc"; fail=1
  else
    echo "PASS $1: exited 0 in $i s after ${2:-SIGTERM}, no heap error"
  fi
}

running && { echo "a zone '$bin $zone:$port' is already running in $ct"; exit 2; }

for c in ${CASES:-A B C D}; do
  start_zone "$c" || { fail=1; docker exec "$ct" pkill -KILL -f "$pattern" || true; continue; }
  case $c in
    A) ;;
    B)
      timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 30 --quest "$here/zx_exit_visit.quest" \
        > "$work/B.probe" 2>&1 || true
      if ! docker exec "$ct" grep -q "New client from" /tmp/zx_exit_B.out; then
        echo "FAIL B: the player never reached the static zone (is $zone booted elsewhere?)"; fail=1
      fi
      sleep 5 ;;
    C)
      timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 70 --quest "$here/zx_exit_stay.quest" \
        > "$work/C.probe" 2>&1 &
      i=0
      until docker exec "$ct" grep -q "Handle_Connect_OP_ZoneEntry\|New client from" /tmp/zx_exit_C.out 2>/dev/null \
        || [ $i -ge 60 ]; do i=$((i + 1)); sleep 1; done
      [ $i -lt 60 ] || { echo "FAIL C: the player never reached the static zone"; fail=1; }
      sleep 10 ;; # in game
    D)
      timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 40 --quest "$here/zx_exit_shutdown.quest" \
        > "$work/D.probe" 2>&1 &
      i=0
      until docker exec "$ct" grep -q "New client from" /tmp/zx_exit_D.out 2>/dev/null || [ $i -ge 60 ]; do
        i=$((i + 1)); sleep 1
      done
      [ $i -lt 60 ] || { echo "FAIL D: the player never reached the static zone"; fail=1; }
      stop_and_check "$c" "#shutdown"
      wait 2>/dev/null || true
      continue ;;
  esac
  stop_and_check "$c"
  wait 2>/dev/null || true
done
exit $fail
