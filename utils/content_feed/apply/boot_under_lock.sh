#!/bin/sh
# World's boot under the publish lock, live (docs/server/content-registry.md slice 3a): holds
# GET_LOCK('hs_content_publish') longer than the boot apply waits (60 s), restarts world, and checks world's log:
# the boot apply gave up on the lock and adopted the journal instead, and the feed still serves (a client gets a
# content version).
#
# Usage: boot_under_lock.sh HOST[:PORT] USER PASS CHAR
#   MARIADB        the client command for the content database, as for publish_lock.sh (its password is the
#                  caller's business: this script never prints it).
#   WORLD_RESTART  required: a command that restarts world (and the zones, as a deploy does) and returns.
#   WORLD_LOG      required: a command that prints world's current log file (as for login_during_apply.sh); run
#                  after the restart, so it must pick the newest file.
#   LOCK_SECONDS   how long the lock is held (default 90: longer than the boot's 60 s wait).
#   BOOT_WAIT      seconds to wait for world to come up after the lock is gone (default 30).
#   PLAYPROBE      the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   LOGSYS_SQL     a command running SQL on the PLAYER database, as for ../logsys_file.sh. The line this script looks
#                  for is a warning, and the default log settings (the test server's too) keep warnings out of the
#                  log file: with LOGSYS_SQL set the script puts Warning, Error and Info into the file for the
#                  restart (logsys_file.sh on) and gives the levels back at the end, also on a failed run. Unset,
#                  the logsys_categories rows must already send Warning (54) to the file.
#   LOGSYS_STATE   where logsys_file.sh keeps the levels it saved (default ${TMPDIR:-/tmp}/hs_logsys_file.state; a
#                  run killed before its restore leaves it, and the next run restores the first levels from it).
set -eu
[ $# -eq 4 ] || { sed -n '7,22p' "$0"; exit 2; }
[ -n "${WORLD_RESTART:-}" ] && [ -n "${WORLD_LOG:-}" ] || { echo "WORLD_RESTART and WORLD_LOG must be set"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
holder=
logsys_state=${LOGSYS_STATE:-${TMPDIR:-/tmp}/hs_logsys_file.state}
logsys_on=
cleanup() {
  [ -n "$holder" ] && kill "$holder" 2>/dev/null || true
  [ -n "$logsys_on" ] && "$here/../logsys_file.sh" restore "$logsys_state" || true
  rm -rf "$work"
}
trap cleanup EXIT

if [ -n "${LOGSYS_SQL:-}" ]; then
  logsys_on=1
  "$here/../logsys_file.sh" on "$logsys_state" || exit 1
fi

echo "SELECT GET_LOCK('hs_content_publish', 0); SELECT SLEEP(${LOCK_SECONDS:-90});" |
  $mariadb --unbuffered --skip-column-names > "$work/lock.out" 2> "$work/lock.err" &
holder=$!
sleep 2
if ! head -1 "$work/lock.out" | grep -q '^1$'; then
  echo "FAIL boot_under_lock: could not take the lock:"; sed 's/^/  /' "$work/lock.out" "$work/lock.err"; exit 1
fi

sh -c "$WORLD_RESTART"
wait "$holder" 2>/dev/null || true
holder=
sleep "${BOOT_WAIT:-30}"

fail=0
sh -c "$WORLD_LOG" > "$work/world.log"
if grep -q 'Content apply at boot: content is being published' "$work/world.log" &&
   grep -q -E 'Content (adopted|version [0-9]+ is already served|not adopted)' "$work/world.log"; then
  echo "PASS boot: the boot apply gave up on the lock and adopted the journal:"
  grep -E 'Content apply at boot|Content (adopted|version|not adopted)' "$work/world.log" | sed 's/^/  /'
else
  fail=1
  echo "FAIL boot: world's log does not show the boot adopting under the lock:"
  grep -i 'content' "$work/world.log" | tail -20 | sed 's/^/  /'
  if [ -z "${LOGSYS_SQL:-}" ] && ! grep -q '\[Warning\]' "$work/world.log"; then
    echo "  (world's log has no warning line at all: set LOGSYS_SQL, see the usage)"
  fi
fi

rc=0
timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 30 --quest "$here/login.quest" > "$work/login.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/login.log" | tail -1)
if [ "$rc" = 0 ]; then
  echo "PASS login: ${summary#QUEST SUMMARY: }"
else
  fail=1
  echo "FAIL login: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/login.log" | sed 's/^/  /'
fi
cp "$work/world.log" "${BOOT_UNDER_LOCK_LOGS:-/tmp}/boot_under_lock_world.log" 2>/dev/null || true
exit $fail
