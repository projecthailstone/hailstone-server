#!/bin/sh
# The publish lock, live (docs/server/content-registry.md slice 3a): holds GET_LOCK('hs_content_publish', 0) on
# a mariadb connection to the content database, plays being_published.quest (the apply is refused at once with
# "being published"), waits for that connection to end (MariaDB releases the lock), then plays
# apply_after_lock.quest (applied or unchanged, never "not applied").
#
# Usage: publish_lock.sh HOST[:PORT] USER PASS CHAR
#   MARIADB    the client command for the content database, as one string (default: mariadb). For example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   LOCK_SECONDS  how long the lock is held (default 40): longer than the probe's login and being_published.quest.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '7,14p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
holder=
cleanup() { [ -n "$holder" ] && kill "$holder" 2>/dev/null || true; rm -rf "$work"; }
trap cleanup EXIT

# the lock, held for LOCK_SECONDS by a session that then ends (killing a client through docker exec would not end
# the session in the container)
echo "SELECT GET_LOCK('hs_content_publish', 0); SELECT SLEEP(${LOCK_SECONDS:-40});" |
  $mariadb --unbuffered --skip-column-names > "$work/lock.out" 2> "$work/lock.err" &
holder=$!
sleep 2
if ! head -1 "$work/lock.out" | grep -q '^1$'; then
  echo "FAIL publish_lock: could not take the lock:"; sed 's/^/  /' "$work/lock.out" "$work/lock.err"; exit 1
fi

fail=0
run() {
  rc=0
  timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 60 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
  cp "$work/$1.log" "${PUBLISH_LOCK_LOGS:-/tmp}/$1.log" 2>/dev/null || true
}

run being_published
wait "$holder" 2>/dev/null || true
holder=
sleep 2
run apply_after_lock
# the probe prints every chat line: a refusal after the lock is gone is a failure even if a later line matched
if grep -qi 'chat: content not applied' "$work/apply_after_lock.log"; then
  fail=1
  echo "FAIL apply_after_lock: the apply was still refused after the lock was released:"
  grep -i 'chat: content not applied' "$work/apply_after_lock.log" | sed 's/^/  /'
fi
exit $fail
