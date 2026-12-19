#!/bin/sh
# Group invites, live (docs/server/hailstone-native.md section 6, slice N2): plays group_decline_{a,b,c}.quest
# on three accounts at once with Hailstone's playprobe and prints PASS or FAIL for each.
#
# Usage: group_decline.sh HOST[:PORT] USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B USER_C PASS_C CHAR_C
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   The three characters are GMs (status 255), not grouped, and log in within a few seconds of each other (the
#   scripts start together; B and C keep step with A through their group-wait-invite). The rule
#   Character:OnInviteReceiveAlreadyinGroupMessage must be on (the default). To run it with a mercenary in A's group
#   as well, hire one for A by hand first: A's invites, B's decline and the rate limit must behave the same.
#   Needs the N0 group verbs, including group-forge-invite, expect-no-chat, expect-no-group-member and group-leave.
set -eu
[ $# -eq 10 ] || { sed -n '4,11p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1; shift
ua=$1 pa=$2 ca=$3 ub=$4 pb=$5 cb=$6 uc=$7 pc=$8 cc=$9
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for x in a b c; do
  sed -e "s/%A%/$ca/g" -e "s/%B%/$cb/g" -e "s/%C%/$cc/g" "$here/group_decline_$x.quest" > "$work/$x.quest"
done
timeout 400 "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds 300 --quest "$work/a.quest" > "$work/a.log" 2>&1 &
pid_a=$!
timeout 400 "$probe" "$host" "$ub" "$pb" --char "$cb" --seconds 300 --quest "$work/b.quest" > "$work/b.log" 2>&1 &
pid_b=$!
timeout 400 "$probe" "$host" "$uc" "$pc" --char "$cc" --seconds 300 --quest "$work/c.quest" > "$work/c.log" 2>&1 &
pid_c=$!
fail=0
for x in a b c; do
  rc=0
  eval "wait \$pid_$x" || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$x.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS group_decline_$x: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL group_decline_$x: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$x.log" | sed 's/^/  /'
  fi
  cp "$work/$x.log" "${GROUP_DECLINE_LOGS:-/tmp}/group_decline_$x.log" 2>/dev/null || true
done
exit $fail
