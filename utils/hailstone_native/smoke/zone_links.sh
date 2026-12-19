#!/bin/bash
# Live test of slice N6, zone links (docs/server/hailstone-native.md section 2): plays zone_links.quest with
# Hailstone's playprobe, flipping the probe content flag in the database at the points the quest waits for (twice:
# in the zone where the client asked, then in another zone it moved to), then restores the data and plays
# zone_links_restore.quest. Prints PASS or FAIL.
#
# Usage: zone_links.sh HOST[:PORT] USER PASS CHAR
#   CHAR: a GM (status 255). Needs the N0 verbs zone-links, expect-zone-link, expect-no-zone-link.
#   CONTENT_SQL  a command that runs SQL from stdin on the CONTENT database (zone_points), for example
#                "docker exec -i <db container> mariadb <content schema>" (credentials from your own option file)
#   PLAYER_SQL   the same for the database holding content_flags (the PLAYER role on Hailstorm)
#   PLAYPROBE    the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR as for live_smoke.sh.
#   LOGS         where the logs go (default /tmp/zone-links-<time>)
#
# Never commit an address, an account or a password: pass them here.
set -uo pipefail

if [ $# -ne 4 ] || [ -z "${CONTENT_SQL:-}" ] || [ -z "${PLAYER_SQL:-}" ]; then
  sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
fi
host=$1 user=$2 pass=$3 char=$4
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
logs=${LOGS:-/tmp/zone-links-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$logs"

content() { $CONTENT_SQL < "$here/$1" || { echo "zone_links: $1 failed on the content database" >&2; return 1; }; }
player()  { $PLAYER_SQL < "$here/$1" || { echo "zone_links: $1 failed on the player database" >&2; return 1; }; }
checks()  { grep -c 'QUEST \(PASS\|FAIL\)' "$1" 2>/dev/null || true; }
wait_checks() { # LOG N PID: until the log holds N checks (or the probe ended)
  while [ "$(checks "$1")" -lt "$2" ]; do
    kill -0 "$3" 2>/dev/null || return 1
    sleep 1
  done
}
restore() {
  content zone_links_restore.sql
  player zone_links_restore_flags.sql
}
trap restore EXIT

content zone_links_edit.sql || exit 1
player zone_links_flag_off.sql || exit 1

log=$logs/zone_links.log
# Line-buffered, so the checks show in the log as they run.
stdbuf -oL timeout 480 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 420 \
  --quest "$here/zone_links.quest" > "$log" 2>&1 &
pid=$!
# The counts include the two "zone" steps, which report PASS too (steps 1 and 17): the flag goes on after the check
# at step 10, off after step 13, on after step 19 and off after step 22.
if wait_checks "$log" 5 $pid; then
  player zone_links_flag_on.sql
  if wait_checks "$log" 6 $pid; then
    player zone_links_flag_off.sql
    if wait_checks "$log" 9 $pid; then
      player zone_links_flag_on.sql
      if wait_checks "$log" 10 $pid; then
        player zone_links_flag_off.sql
      fi
    fi
  fi
fi
failed=0
wait $pid || failed=1

restore
trap - EXIT
sleep 5 # the zone saves and the character logs out before the next login
rlog=$logs/zone_links_restore.log
timeout 180 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 \
  --quest "$here/zone_links_restore.quest" > "$rlog" 2>&1 || failed=1

for f in "$log" "$rlog"; do
  echo "$(basename "$f" .log): $(grep -o 'QUEST SUMMARY: .*' "$f" | tail -1)"
  grep 'QUEST FAIL' "$f" | sed 's/^/  /'
done
echo "logs: $logs"
[ "$failed" = 0 ] && echo "PASS" || echo "FAIL"
exit $failed
