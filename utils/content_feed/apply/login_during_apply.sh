#!/bin/sh
# A login during an apply, live (docs/server/content-registry.md slice 3a): A (a GM) says #content apply and B
# logs in right then. The apply reads and hashes all content on world's apply worker, so world's main loop keeps
# answering B, who must reach the zone. Prints PASS or FAIL for each side, then for the overlap, which it proves
# from world's log: "Content apply requested by [A]", then B's "Account (B) Logging (in)", then A's result line.
#
# Usage: login_during_apply.sh HOST[:PORT] USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B
#   WORLD_LOG  required: a command that prints world's current log file, for example
#              WORLD_LOG='docker exec <server-container> sh -c "cat \$(ls -t /server/logs/world_*.log | head -1)"'
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHAR_A is a GM (status 255); B is any character not logged in, USER_B its login name as world logs it. There
#   must be something to apply: run ../smoke/edit.sql first (and ../smoke/restore.sql plus feed_restore.quest
#   after).
#
# An apply of the test server's content takes about a second, less than B's login, so the overlap needs world's
# test hold: every apply on the worker then waits that long with the publish lock held before it reads. Off unless
# runtime/hailstorm.json has {"testing": {"content_apply_hold_ms": 10000}} (at most 60000) when world starts; world
# logs "Content apply: TEST HOLD of [N] ms" at boot. So: add the key, restart world, run edit.sql, run this script,
# restore.sql and feed_restore.quest, then remove the key and restart world again. Never leave it on a live server.
set -eu
[ $# -eq 7 ] || { sed -n '7,19p' "$0"; exit 2; }
[ -n "${WORLD_LOG:-}" ] || { echo "WORLD_LOG is not set"; sed -n '7,19p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1; shift
ua=$1 pa=$2 ca=$3 ub=$4 pb=$5 cb=$6
work=$(mktemp -d)
pid_a= pid_b=
cleanup() { for p in $pid_a $pid_b; do kill "$p" 2>/dev/null || true; done; rm -rf "$work"; }
trap cleanup EXIT

# where world's log stands now: only what comes after counts
sh -c "$WORLD_LOG" > "$work/world_before.log"
start=$(wc -l < "$work/world_before.log")
hold=$(grep -o 'TEST HOLD of \[[0-9]*\] ms' "$work/world_before.log" | tail -1 | tr -dc '0-9')
advice="hold the apply longer (hailstorm.json testing.content_apply_hold_ms)"
if [ -n "$hold" ]; then
  echo "world holds every apply $hold ms (test hold)"
elif grep -q 'content_apply_hold_ms \[[0-9]*\] has NO EFFECT' "$work/world_before.log"; then
  echo "note: world logged that its test hold has NO EFFECT: it has no content connection of its own, so applies run"
  echo "      inline on its main thread and B cannot log in during one; fix world's content connection, not the hold"
  advice="world runs applies inline (no content connection of its own): fix that connection; the hold has no effect"
else
  echo "note: world's log shows no test hold at its boot; the overlap needs one (see the usage)"
fi

# A logs in and plays apply_running.quest; its output line-buffered so its steps show as they run
stdbuf -oL timeout 120 "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds 60 --quest "$here/apply_running.quest" > "$work/a.log" 2>&1 &
pid_a=$!
# B starts the moment A says the command
for _ in $(seq 1 600); do
  grep -q 'QUEST \[1\] say #content apply' "$work/a.log" && break
  kill -0 "$pid_a" 2>/dev/null || break
  sleep 0.1
done
timeout 120 "$probe" "$host" "$ub" "$pb" --char "$cb" --seconds 60 --quest "$here/login.quest" > "$work/b.log" 2>&1 &
pid_b=$!

fail=0
for x in a b; do
  rc=0
  eval "wait \$pid_$x" || rc=$?
  eval "pid_$x="
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$x.log" | tail -1)
  name=$([ "$x" = a ] && echo apply_running || echo login)
  if [ "$rc" = 0 ]; then
    echo "PASS $name: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $name: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$x.log" | sed 's/^/  /'
  fi
  cp "$work/$x.log" "${LOGIN_DURING_APPLY_LOGS:-/tmp}/login_during_apply_$x.log" 2>/dev/null || true
done

# the overlap, from world's log: requested < B's login < the result
sh -c "$WORLD_LOG" | tail -n +"$((start + 1))" > "$work/world.log"
line_of() { grep -n -F -i -- "$1" "$work/world.log" | head -1 | cut -d: -f1; }
req=$(line_of "Content apply requested by [$ca]")
login=$(line_of "Account ($ub) Logging (in)")
done_at=$(grep -n -E 'Content (applied|unchanged|not applied)' "$work/world.log" | cut -d: -f1 |
  awk -v r="${req:-0}" '$1 > r { print; exit }')
if [ -z "$req" ] || [ -z "$login" ] || [ -z "$done_at" ]; then
  fail=1
  echo "FAIL overlap: world's log lacks a line (requested [${req:-none}], B's login [${login:-none}], result [${done_at:-none}])"
elif [ "$req" -lt "$login" ] && [ "$login" -lt "$done_at" ]; then
  echo "PASS overlap: B logged in at world while the apply ran (log lines $req < $login < $done_at)"
else
  fail=1
  echo "FAIL overlap: B did not log in during the apply (log lines: requested $req, B's login $login, result $done_at); $advice"
fi
cp "$work/world.log" "${LOGIN_DURING_APPLY_LOGS:-/tmp}/login_during_apply_world.log" 2>/dev/null || true
exit $fail
