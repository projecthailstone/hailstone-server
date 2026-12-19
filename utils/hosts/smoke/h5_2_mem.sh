#!/bin/sh
# Slice H5-2, live: zone process memory is unchanged within 2 % (docs/server/zone-hosts.md H5-2). The send and
# TCP write pools became one per thread, the scratch buffers thread_local, and the registry keeps a pin per thread;
# with one thread per zone process today none of that may cost memory.
#
#   h5_2_mem.sh record FILE    before the install: the private memory of each running zone process, by zone
#   h5_2_mem.sh compare FILE   after the install, with the same zones booted the same way (idle, nobody in them):
#                              the total private memory of the zones in both lists must be within 2 % (H5_2_MEM_PCT)
#
# Runs where the processes run (inside the server container): it calls hs_mem.sh -t from this tree.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mem="$here/../../scripts/hs_mem.sh"
[ $# -eq 2 ] || { sed -n '2,11p' "$0"; exit 2; }
mode=$1 file=$2
# zone -> private kB (columns of hs_mem.sh -t: pid name threads rss pss private private_dirty shared swap zone)
snapshot() {
  # the zone key without its port, which world may hand out differently after a restart
  "$mem" -t | awk -F'\t' 'NR > 1 && $NF != "-" && $NF != "" { z = $NF; sub(/_port_[0-9]+$/, "", z); print z "\t" $6 }' | sort
}
case "$mode" in
  record)
    snapshot > "$file"
    echo "recorded $(wc -l < "$file") zone processes in $file"
    ;;
  compare)
    snapshot > "$file.after"
    join -t "$(printf '\t')" "$file" "$file.after" | awk -F'\t' -v pct="${H5_2_MEM_PCT:-2}" '
      { before += $2; after += $3; n++ }
      END {
        if (n == 0) { print "FAIL memory: no zone in both lists"; exit 1 }
        d = (after - before) * 100.0 / before
        printf "%s memory: %d zones, private %d kB before, %d kB after (%+.2f %%, limit %s %%)\n",
          (d <= pct && d >= -pct) ? "PASS" : "FAIL", n, before, after, d, pct
        exit (d <= pct && d >= -pct) ? 0 : 1
      }'
    ;;
  *) sed -n '2,11p' "$0"; exit 2 ;;
esac
