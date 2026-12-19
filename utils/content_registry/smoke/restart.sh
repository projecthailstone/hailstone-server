#!/bin/sh
# Content registry slice R3c, live (docs/server/content-registry.md 7.4): a restart with nothing edited reuses the
# published segments. Restarts world, then checks that "current" names the same version and build as before, that
# world's log says the segments were reused, and plays restart.quest (#content status says so too).
#
# Usage: restart.sh HOST[:PORT] USER PASS CHAR
#   WORLD_RESTART     required: a command that restarts world (and the zones, as a deploy does) and returns.
#   WORLD_LOG         required: a command that prints world's current log file (the newest one), run after the restart.
#   REGISTRY_CURRENT  required: a command that prints the registry's current file, for example
#                     REGISTRY_CURRENT='docker exec <server-container> cat /server/shared/content/current'
#   BOOT_WAIT         seconds to wait for world to come up (default 30).
#   PLAYPROBE         the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   Run it after server.sh (or any apply), with no content edit pending. World's log must keep Info lines.
set -eu
[ $# -eq 4 ] || { sed -n '6,14p' "$0"; exit 2; }
[ -n "${WORLD_RESTART:-}" ] && [ -n "${WORLD_LOG:-}" ] && [ -n "${REGISTRY_CURRENT:-}" ] ||
  { echo "WORLD_RESTART, WORLD_LOG and REGISTRY_CURRENT must be set"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }

before=$(sh -c "$REGISTRY_CURRENT")
sh -c "$WORLD_RESTART"
sleep "${BOOT_WAIT:-30}"
after=$(sh -c "$REGISTRY_CURRENT")
[ "$before" = "$after" ] && ok "current unchanged: $after" || bad "current was '$before', is '$after'"

sh -c "$WORLD_LOG" > "$work/world.log"
line=$(grep -h 'Content registry: set \[' "$work/world.log" | tail -1)
case "$line" in
  *"segments of version"*reused*) ok "world reused the segments: ${line#*Content registry: }" ;;
  *) bad "world's log has no 'segments of version N reused' line (last: ${line:-none})" ;;
esac

rc=0
timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 40 --quest "$here/restart.quest" > "$work/restart.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/restart.log" | tail -1)
if [ "$rc" = 0 ]; then
  ok "restart.quest: ${summary#QUEST SUMMARY: }"
else
  bad "restart.quest: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/restart.log" | sed 's/^/  /'
fi
cp "$work/restart.log" "${REGISTRY_LOGS:-/tmp}/registry_restart.log" 2>/dev/null || true
exit $fail
