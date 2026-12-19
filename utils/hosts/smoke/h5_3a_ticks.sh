#!/bin/sh
# Slice H5-3a, tick time (docs/server/zone-hosts.md H5-3a and 4.1): the zone loop's tick time with the per-zone
# globals thread_local must be within 2 % of before, else 4.1's fallback (entity_list and worldserver become
# ZonePtrs). Compares the HS_TICK lines (zone/tick_stats.h; the zone runs with HS_TICK_STATS=<seconds>) of a run of
# the build before (the commit "H5-3a: tick time ..." alone) and one of the slice, for one zone.
#
# Usage: h5_3a_ticks.sh ZONE BEFORE AFTER [LIMIT_PCT]
#   BEFORE, AFTER: a zone log file or a folder of them (every *.log in it). LIMIT_PCT default 2.
#   Each side's mean is weighted by the ticks of each line; the first line of each process is left out (boot).
# Exit 0 when after <= before * (1 + LIMIT_PCT/100), 1 otherwise, 2 without lines.
set -eu
[ $# -ge 3 ] || { sed -n '2,11p' "$0"; exit 2; }
zone=$1 before=$2 after=$3 limit=${4:-2}

mean() {
  if [ -d "$1" ]; then set -- "$1"/*.log; fi
  for f in "$@"; do
    grep -h -o "HS_TICK zone=$zone ticks=[0-9]* avg_us=[0-9.]* max_us=[0-9]*" "$f" 2>/dev/null | tail -n +2 || true
  done | awk '{
      split($3, t, "="); split($4, a, "=");
      n += t[2]; s += t[2] * a[2]; lines++
    } END { if (n > 0) printf "%.2f %d %d\n", s / n, n, lines; else print "" }'
}

b=$(mean "$before")
a=$(mean "$after")
if [ -z "$b" ] || [ -z "$a" ]; then
  echo "no HS_TICK lines for zone=$zone (before: ${b:-none}; after: ${a:-none}); run the zone with HS_TICK_STATS=60"
  exit 2
fi
set -- $b
b_us=$1 b_ticks=$2 b_lines=$3
set -- $a
a_us=$1 a_ticks=$2 a_lines=$3
awk -v b="$b_us" -v a="$a_us" -v lim="$limit" -v bt="$b_ticks" -v at="$a_ticks" -v bl="$b_lines" -v al="$a_lines" \
  -v z="$zone" 'BEGIN {
    pct = (a - b) / b * 100;
    printf "%s: before %.2f us/tick (%d ticks, %d lines), after %.2f us/tick (%d ticks, %d lines): %+.2f %%\n",
      z, b, bt, bl, a, at, al, pct;
    if (pct <= lim) { print "PASS tick time within " lim " %"; exit 0 }
    print "FAIL tick time over " lim " %: zone-hosts.md 4.1 fallback (ZonePtr for entity_list and worldserver)";
    exit 1
  }'
