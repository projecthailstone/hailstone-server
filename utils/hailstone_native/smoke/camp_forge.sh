#!/bin/sh
# Logout and camping, live (docs/server/hailstone-native.md "Camping", slice N8b): plays A's and B's quests with
# Hailstone's playprobe and prints PASS or FAIL for each step. Each step judges B's runs (what the zone did with A);
# A's runs are printed for information.
#
# Usage: SQL='mariadb -h <host> -u <user> -p<password> <content db>' camp_forge.sh HOST[:PORT] USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B
#   SQL        runs the SQL on its stdin against the content database (needs CREATE and DROP for the backup table)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   N0_LOGOUT_NOW  optional: the client's tests/live/step4/logout_now.quest (it must play in qeynos2); adds the step
#              "no camp, out of combat: linkdead" with it (B: camp_hold_b.quest, expect-spawn A hold 10).
#   KICK_WAIT  seconds to wait after B kicked a linkdead A (default 10; 100 if #kick does not take a linkdead
#              character out on this build: Zone:ClientLinkdeadMS is 90 s).
#   A and B are on different accounts. A: account status 50 to 100 (#zone, #goto, #spawn work; the zone never keeps
#   a character of an account above 100 linkdead, so such an A proves nothing), GM flag off, level 5 or above (a
#   level 1 NPC hits it for a minute). B: status 255 (#attack, #kick, #content apply).
#   Steps: 0 fast camp on, applied; 1 A on a hate list (B's #attack) camps and sends OP_Logout at once: linkdead, B
#   sees A stay 10 s; [2 N0's logout_now.quest: no camp, out of combat: linkdead]; 3 A out of combat camps and logs
#   out at once: gone; 4 fast camp off, applied, A camps and waits the countdown: gone; 5 A out of combat camps and
#   logs out at once with fast camp off: linkdead; 6 the policy put back and applied. Needs the N0 verbs logout-now,
#   expect-spawn ... hold, expect-no-spawn.
set -u
[ $# -eq 7 ] && [ -n "${SQL:-}" ] || { sed -n '6,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 ua=$2 pa=$3 ca=$4 ub=$5 pb=$6 cb=$7
work=$(mktemp -d)
logs=${CAMP_FORGE_LOGS:-/tmp}
trap 'cp "$work"/*.log "$logs"/ 2>/dev/null; rm -rf "$work"' EXIT
fail=0

sql() { # sql FILE
  if ! sh -c "$SQL" <"$here/$1" >"$work/sql.log" 2>&1; then
    echo "FAIL $1: the SQL failed"; cat "$work/sql.log"; fail=1; return 1
  fi
}
quest() { # quest FILE -> $work/FILE with %A% / %B% filled in
  sed -e "s/%A%/$ca/g" -e "s/%B%/$cb/g" "$1" >"$work/$(basename "$1")"
  echo "$work/$(basename "$1")"
}
run() { # run LOGNAME USER PASS CHAR QUESTFILE: in the foreground
  timeout 200 stdbuf -oL "$probe" "$host" "$2" "$3" --char "$4" --seconds 120 --quest "$(quest "$5")" >"$work/$1.log" 2>&1
}
start_a() { # start_a LOGNAME QUESTFILE: A in the background, its pid in $pid
  timeout 200 stdbuf -oL "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds 120 --quest "$(quest "$2")" >"$work/$1.log" 2>&1 &
  pid=$!
}
wait_line() { # wait_line LOGNAME PATTERN: until the log holds PATTERN (true) or A's run ended or 180 s (false)
  n=0
  while ! grep -q "$2" "$work/$1.log" 2>/dev/null; do
    kill -0 "$pid" 2>/dev/null && [ $n -lt 180 ] || return 1
    sleep 1; n=$((n + 1))
  done
}
judge() { # judge LOGNAME RC
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$2" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $2)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
}
note() { # note LOGNAME: a run for information
  echo "  ($1: $(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1))"
}
logout_sent='QUEST \[[0-9]*] logout-now'
a_then_b() { # a_then_b STEP AQUEST BQUEST: A runs; once A sent its logout (or ended), B runs and is judged
  start_a "$1_a" "$2"
  wait_line "$1_a" "$logout_sent" && sleep 2
  rc=0
  run "$1_b" "$ub" "$pb" "$cb" "$3" || rc=$?
  wait "$pid" 2>/dev/null
  note "$1_a"
  judge "$1_b" "$rc"
}
apply() { # apply STEP SQLFILE QUESTFILE
  sql "$2" || return 1
  rc=0; run "$1" "$ub" "$pb" "$cb" "$here/$3" || rc=$?; judge "$1" "$rc"
}

# 0: fast camp on, applied
apply step0_apply camp_forge.sql camp_forge_apply.quest || exit 1

# 1: in combat, /camp and OP_Logout at once -> linkdead. A waits in qeynos2 while B sets the NPC on it; B's
# setup must end before A camps (A waits 45 s), then B checks A stays and kicks it.
start_a step1_combat_a "$here/camp_forge_a.quest"
if wait_line step1_combat_a 'QUEST \[[0-9]*] wait 45'; then
  rc=0; run step1_setup_b "$ub" "$pb" "$cb" "$here/camp_forge_setup_b.quest" || rc=$?; judge step1_setup_b "$rc"
  if grep -q 'QUEST \[[0-9]*] camp' "$work/step1_combat_a.log"; then
    fail=1; echo "FAIL step1_combat: B's setup ended after A camped (A was not in combat); run again"
  fi
  wait_line step1_combat_a "$logout_sent" && sleep 2
  rc=0; run step1_combat_b "$ub" "$pb" "$cb" "$here/camp_forge_b.quest" || rc=$?
  wait "$pid" 2>/dev/null
  note step1_combat_a
  judge step1_combat_b "$rc"
else
  wait "$pid" 2>/dev/null
  fail=1; echo "FAIL step1_combat: A never reached its wait in qeynos2"; note step1_combat_a
fi
run step1_cleanup_b "$ub" "$pb" "$cb" "$here/camp_rat_cleanup_b.quest"; note step1_cleanup_b
sleep "${KICK_WAIT:-10}"

# 2 (optional): N0's logout_now.quest, out of combat, no camp -> linkdead
if [ -n "${N0_LOGOUT_NOW:-}" ]; then
  a_then_b step2_nocamp "$N0_LOGOUT_NOW" "$here/camp_hold_b.quest"
  sleep "${KICK_WAIT:-10}"
fi

# 3: out of combat, /camp then OP_Logout at once, fast camp on -> gone
a_then_b step3_fast "$here/camp_fast_a.quest" "$here/camp_gone_b.quest"

# 4: fast camp off; /camp and the countdown -> gone (B starts once A's run ended)
apply step4_apply camp_forge_off.sql camp_forge_off_apply.quest
rc=0; run step4_full_a "$ua" "$pa" "$ca" "$here/camp_full_a.quest" || rc=$?; note step4_full_a
rc=0; run step4_full_b "$ub" "$pb" "$cb" "$here/camp_gone_b.quest" || rc=$?; judge step4_full_b "$rc"

# 5: fast camp off, out of combat, /camp then OP_Logout at once -> linkdead
a_then_b step5_fastoff "$here/camp_fast_a.quest" "$here/camp_hold_b.quest"
sleep "${KICK_WAIT:-10}"

# 6: the policy as it was
apply step6_restore camp_forge_restore.sql policy_apply.quest
exit $fail
