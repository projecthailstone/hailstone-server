#!/bin/sh
# Memory per server process: private, shared and swapped (docs/server/zone-hosts.md 2 and 4.10, slice H5-1; the
# phase two plan's memory script). Reads /proc/<pid>/smaps_rollup, so it runs where the processes run (inside the
# server container) as their user or root:
#
#   docker exec hailstorm-server /src/.worktrees/<worktree>/utils/scripts/hs_mem.sh            # the zone processes
#   docker exec hailstorm-server /src/.worktrees/<worktree>/utils/scripts/hs_mem.sh -a         # every server process
#   hs_mem.sh [-a] [-n NAME]... [-p PID]... [-t]
#
#   -n NAME  processes whose name (/proc/<pid>/comm) is NAME; repeatable (default: zone, plus zonehost once it exists)
#   -a       all server processes: zone, zonehost, world, ucs, loginserver, queryserv, hs-control, hs-node
#   -p PID   these processes; repeatable
#   -t       tab-separated values with a header, sizes in kB (for scripts); default is a table in MB
#
# Columns: pid, name, threads, RSS, PSS, private (clean + dirty), private dirty, shared (clean + dirty), swap, and the
# zone the process runs (from the zone log file it holds open, logs/zone/<short>_version_..., "-" if none). The last
# line is the total of the PSS, private, private dirty and swap columns (shared pages count once per process there, so
# shared is not summed). HS_MEM_PROC sets another /proc root (tests).
set -eu
proc=${HS_MEM_PROC:-/proc}
names=""
pids=""
tsv=0
usage() { sed -n '2,18p' "$0" >&2; exit 2; }
while [ $# -gt 0 ]; do
  case "$1" in
    -n) [ $# -ge 2 ] || usage; names="$names $2"; shift 2 ;;
    -p) [ $# -ge 2 ] || usage; pids="$pids $2"; shift 2 ;;
    -a) names="$names zone zonehost world ucs loginserver queryserv hs-control hs-node"; shift ;;
    -t) tsv=1; shift ;;
    -h|--help) usage ;;
    *) usage ;;
  esac
done
[ -n "$names" ] || [ -n "$pids" ] || names="zone zonehost"

# the pids to report, in numeric order
if [ -z "$pids" ]; then
  for d in "$proc"/[0-9]*; do
    [ -r "$d/comm" ] || continue
    comm=$(cat "$d/comm" 2>/dev/null) || continue
    for n in $names; do
      if [ "$comm" = "$n" ]; then pids="$pids ${d##*/}"; break; fi
    done
  done
fi
pids=$(for p in $pids; do echo "$p"; done | sort -n | uniq)

# one row per process: pid name threads rss pss priv privdirty shared swap zone (kB)
rows() {
  for p in $pids; do
    d="$proc/$p"
    [ -r "$d/smaps_rollup" ] || { echo "hs_mem: cannot read $d/smaps_rollup (gone, or not root?)" >&2; continue; }
    comm=$(cat "$d/comm" 2>/dev/null || echo "?")
    threads=$(awk '/^Threads:/ {print $2}' "$d/status" 2>/dev/null || true)
    zone=-
    for fd in "$d"/fd/*; do
      t=$(readlink "$fd" 2>/dev/null) || continue
      case "$t" in
        */logs/zone/*_version_*.log)  # a booted zone; an idle process holds zone_<pid>.log
          f=${t##*/}
          zone=${f%%_version_*}
          break ;;
      esac
    done
    awk -v pid="$p" -v comm="$comm" -v thr="${threads:--}" -v zone="$zone" '
      /^Rss:/            { rss = $2 }
      /^Pss:/            { pss = $2 }
      /^Private_Clean:/  { pc = $2 }
      /^Private_Dirty:/  { pd = $2 }
      /^Shared_Clean:/   { sc = $2 }
      /^Shared_Dirty:/   { sd = $2 }
      /^Swap:/           { sw = $2 }
      END { printf "%s\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", pid, comm, thr, rss, pss, pc + pd, pd, sc + sd, sw, zone }
    ' "$d/smaps_rollup"
  done
}

if [ "$tsv" = 1 ]; then
  printf 'pid\tname\tthreads\trss_kb\tpss_kb\tprivate_kb\tprivate_dirty_kb\tshared_kb\tswap_kb\tzone\n'
  rows
  exit 0
fi

rows | awk -F '\t' '
  function mb(k) { return sprintf("%.1f", k / 1024) }
  BEGIN { printf "%-8s %-12s %4s %9s %9s %9s %9s %9s %8s  %s\n", "pid", "name", "thr", "rss_mb", "pss_mb", "priv_mb", "pdirty_mb", "shared_mb", "swap_mb", "zone" }
  {
    printf "%-8s %-12s %4s %9s %9s %9s %9s %9s %8s  %s\n", $1, $2, $3, mb($4), mb($5), mb($6), mb($7), mb($8), mb($9), $10
    n++; priv += $6; pd += $7; sw += $9; pss += $5
  }
  END {
    printf "%-8s %-12s %4s %9s %9s %9s %9s %9s %8s\n", "total", (n + 0) " procs", "", "", mb(pss), mb(priv), mb(pd), "", mb(sw)
  }
'
