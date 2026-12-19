#!/bin/sh
# Zone boot phase timings (docs/server/zone-hosts.md 4.8, slice H5-1; step5-plan.md question 4.8). Zone::Bootup
# logs one line per boot, after the zone's log file is open:
#   HS_BOOT_PHASES zone=<short> version=<v> instance=<id> total_ms=<t> construct=.. cfg=.. maps=.. water=.. nav=..
#     data=.. quests=.. spawns=.. corpses=.. objects=.. tables=.. guilds=.. post_init=.. addons=..
# (milliseconds; common/boot_phase_timer.h). This script finds the largest zones, boots them one at a time to get
# the line, and tabulates the lines. Run it inside the server container, from anywhere:
#
#   hs_boot_timings.sh largest [N]          the N zones (default 10) with the largest map files (base + nav + water
#                                           under $MAPS_DIR, default $SERVER_DIR/maps), largest first
#   hs_boot_timings.sh measure ZONE...      boots each zone in single-zone mode (`zone <short>`) with $ZONE_BIN,
#                                           waits for its HS_BOOT_PHASES line, stops it (SIGTERM), and prints the
#                                           line. A zone that is already running is skipped
#   hs_boot_timings.sh report [FILE|DIR]    a table of HS_BOOT_PHASES lines (default: every zone log under
#                                           $SERVER_DIR/logs/zone), the latest per zone, slowest first, with the share
#                                           of maps + water + nav. Reads stdin when FILE is -
#
#   SERVER_DIR  the server's directory (default /server: eqemu_config.json, maps/, logs/)
#   ZONE_BIN    the zone binary to boot with (default $SERVER_DIR/bin/zone); a worktree's build/bin/zone works, so
#               nothing needs installing
#   HS_BOOT_PORT  unset (the default): the zone asks world for a port, world hands one out of its pool
#               (eqemu_config.json server.zones.ports) and takes it back when the zone stops. Set it only when world
#               is not running: a zone that names its own port is not taken out of world's pool, yet world puts the
#               port into the pool when the zone disconnects (world/zonelist.cpp ZSList::Remove), so each such boot
#               adds a duplicate to the pool until world restarts, and world can later hand one port to two zones.
#               With it set, the port must be free (checked with `ss` when it is installed) and a warning is printed
#   HS_BOOT_TIMEOUT  seconds to wait for one boot (default 180)
#   HS_BOOT_PROC  the /proc root searched for running zones (default /proc; tests)
#
# A measured zone connects to world for the seconds it runs, as any static zone does: run `measure` when nobody is
# about to enter those zones.
set -eu
SERVER_DIR=${SERVER_DIR:-/server}
MAPS_DIR=${MAPS_DIR:-$SERVER_DIR/maps}
ZONE_BIN=${ZONE_BIN:-$SERVER_DIR/bin/zone}
HS_BOOT_PORT=${HS_BOOT_PORT:-}
HS_BOOT_TIMEOUT=${HS_BOOT_TIMEOUT:-180}
HS_BOOT_PROC=${HS_BOOT_PROC:-/proc}
usage() { sed -n '2,31p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
cmd=$1; shift

largest() {
  n=${1:-10}
  [ -d "$MAPS_DIR/base" ] || { echo "hs_boot_timings: no $MAPS_DIR/base" >&2; exit 1; }
  for m in "$MAPS_DIR"/base/*.map; do
    z=${m##*/}; z=${z%.map}
    size=0
    for f in "$m" "$MAPS_DIR/nav/$z.nav" "$MAPS_DIR/water/$z.wtr"; do
      [ -f "$f" ] && size=$((size + $(wc -c < "$f")))
    done
    printf '%s\t%s\n' "$size" "$z"
  done | sort -rn | head -n "$n" | awk -F '\t' '{ printf "%-20s %8.1f MB\n", $2, $1 / 1048576 }'
}

# true when a running process holds a booted log file of zone $1 open
running() {
  for fd in "$HS_BOOT_PROC"/[0-9]*/fd/*; do
    t=$(readlink "$fd" 2>/dev/null) || continue
    case "$t" in */logs/zone/"$1"_version_*.log) return 0 ;; esac
  done
  return 1
}

strip() { sed 's/\x1b\[[0-9;]*m//g' | grep -o 'HS_BOOT_PHASES .*' | tail -n 1; }

# true when something listens on UDP or TCP port $1 (false too when `ss` is missing: then nothing is checked)
port_busy() {
  command -v ss > /dev/null 2>&1 || return 1
  ss -Hlnu "sport = :$1" 2>/dev/null | grep -q . && return 0
  ss -Hlnt "sport = :$1" 2>/dev/null | grep -q .
}

measure() {
  [ $# -ge 1 ] || usage
  [ -x "$ZONE_BIN" ] || { echo "hs_boot_timings: no zone binary at $ZONE_BIN" >&2; exit 1; }
  cd "$SERVER_DIR"
  if [ -n "$HS_BOOT_PORT" ]; then
    case "$HS_BOOT_PORT" in *[!0-9]*) echo "hs_boot_timings: HS_BOOT_PORT is not a number" >&2; exit 2 ;; esac
    echo "hs_boot_timings: warning: HS_BOOT_PORT=$HS_BOOT_PORT is given; if world is running, each boot adds" \
      "port $HS_BOOT_PORT to world's zone port pool once more (restart world afterwards). Leave it unset to let" \
      "world assign the port" >&2
  fi
  rc=0
  for z in "$@"; do
    if running "$z"; then
      echo "hs_boot_timings: $z is running; skipped (measure it when it is down)" >&2
      continue
    fi
    if [ -n "$HS_BOOT_PORT" ]; then
      if port_busy "$HS_BOOT_PORT"; then
        echo "hs_boot_timings: port $HS_BOOT_PORT is in use; $z not measured" >&2
        rc=1
        continue
      fi
      arg="$z:$HS_BOOT_PORT"
    else
      arg=$z
    fi
    out=$(mktemp)
    "$ZONE_BIN" "$arg" > "$out" 2>&1 &
    pid=$!
    line=""
    waited=0
    while [ "$waited" -lt "$HS_BOOT_TIMEOUT" ]; do
      line=$(strip < "$out" || true)
      if [ -z "$line" ]; then
        for f in logs/zone/"$z"_version_*_"$pid".log; do
          [ -f "$f" ] && line=$(strip < "$f" || true)
        done
      fi
      [ -n "$line" ] && break
      kill -0 "$pid" 2>/dev/null || break
      sleep 1
      waited=$((waited + 1))
    done
    kill -TERM "$pid" 2>/dev/null || true
    i=0
    while kill -0 "$pid" 2>/dev/null && [ "$i" -lt 15 ]; do sleep 1; i=$((i + 1)); done
    kill -KILL "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    if [ -n "$line" ]; then
      echo "$line"
    else
      echo "hs_boot_timings: no HS_BOOT_PHASES line from $z within ${HS_BOOT_TIMEOUT}s; its output:" >&2
      tail -n 20 "$out" >&2
      rc=1
    fi
    rm -f "$out"
  done
  return $rc
}

report() {
  src=${1:-$SERVER_DIR/logs/zone}
  if [ "$src" = - ]; then
    cat
  elif [ -d "$src" ]; then
    # oldest file first, so the last line of a zone is its latest boot
    files=$(grep -l 'HS_BOOT_PHASES' "$src"/*.log 2>/dev/null || true)
    [ -z "$files" ] || ls -1tr $files | while read -r f; do grep -h 'HS_BOOT_PHASES' "$f"; done
  else
    cat "$src"
  fi | sed 's/\x1b\[[0-9;]*m//g' | grep -o 'HS_BOOT_PHASES .*' | awk '
    function field(s, name,    a, i, p) {
      split(s, a, " ")
      for (i = 2; i in a; i++) { split(a[i], p, "="); if (p[1] == name) return p[2] }
      return ""
    }
    {
      key = field($0, "zone") "/" field($0, "version") "/" field($0, "instance")
      if (!(key in seen)) { order[++n] = key; seen[key] = 1 }
      line[key] = $0  # the latest boot of this zone wins
    }
    END {
      if (n == 0) { print "hs_boot_timings: no HS_BOOT_PHASES lines" > "/dev/stderr"; exit 1 }
      split("total_ms construct cfg maps water nav data quests spawns corpses objects tables guilds post_init addons", all, " ")
      for (i = 1; i <= n; i++) for (c = 1; c in all; c++) last[order[i], all[c]] = field(line[order[i]], all[c])
      split("construct cfg maps water nav data quests spawns corpses objects tables guilds post_init addons", cols, " ")
      printf "%-18s %8s %6s", "zone/ver/inst", "total_ms", "map%"
      for (c = 1; c in cols; c++) printf " %8s", cols[c]
      printf "\n"
      for (i = 1; i <= n; i++) {
        k = order[i]; tot[k] = last[k, "total_ms"] + 0
        maps = last[k, "maps"] + last[k, "water"] + last[k, "nav"]
        share[k] = tot[k] > 0 ? 100 * maps / tot[k] : 0
      }
      # slowest first (a plain selection sort: awk has no portable sort)
      for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) if (tot[order[j]] > tot[order[i]]) { t = order[i]; order[i] = order[j]; order[j] = t }
      for (i = 1; i <= n; i++) {
        k = order[i]
        printf "%-18s %8.1f %5.0f%%", k, tot[k], share[k]
        for (c = 1; c in cols; c++) printf " %8.1f", last[k, cols[c]] + 0
        printf "\n"
      }
    }'
}

case "$cmd" in
  largest) largest "$@" ;;
  measure) measure "$@" ;;
  report) report "$@" ;;
  *) usage ;;
esac
