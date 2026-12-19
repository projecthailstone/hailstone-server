#!/bin/sh
# Minimum build, live (docs/server/hailstone-native.md "Minimum build", slice N8b): prints PASS or FAIL per step.
#
# Usage: SQL='mariadb -h <host> -u <user> -p<password> <content db>' min_build.sh HOST[:PORT] USER_GM PASS_GM CHAR_GM USER_2 PASS_2
#   SQL        runs the SQL on its stdin against the content database (needs CREATE and DROP for the backup table)
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHAR_GM is a GM (status 255) on one account; USER_2 is a second account with at least one character.
#   Steps: min_build.sql sets [client] min_build = 99.0.0 (not applied); the GM logs in and applies it
#   (min_build.quest), then while the GM stays in, account 2 logs in without --quest and must see the one character
#   "Update Hailstone to play here"; account 2 with --build "99.0.0 (smoke)" sees its own characters; the GM zones
#   twice and stays in; min_build_restore.sql and min_build_restore.quest put the policy back, and account 2 sees
#   its own characters again (assumes the policy held no min_build above this client before).
#   Needs playprobe's --build (N0).
set -u
[ $# -eq 6 ] && [ -n "${SQL:-}" ] || { sed -n '4,16p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 ug=$2 pg=$3 cg=$4 u2=$5 p2=$6
work=$(mktemp -d)
logs=${MIN_BUILD_LOGS:-/tmp}
trap 'cp "$work"/*.log "$logs"/ 2>/dev/null; rm -rf "$work"' EXIT
fail=0

sql() {
  if ! sh -c "$SQL" <"$here/$1" >"$work/sql.log" 2>&1; then
    echo "FAIL $1: the SQL failed"; cat "$work/sql.log"; fail=1; return 1
  fi
}
judge() { # judge LOGNAME RC
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$2" = 0 ]; then echo "PASS $1: ${summary#QUEST SUMMARY: }"; else
    fail=1; echo "FAIL $1: ${summary:-no summary (exit $2)}"; grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'; fi
}
select_screen() { # select_screen LOGNAME [--build TEXT]: account 2's character list (the run is cut after 40 s)
  name=$1; shift
  timeout 40 stdbuf -oL "$probe" "$host" "$u2" "$p2" --seconds 5 "$@" >"$work/$name.log" 2>&1
  grep -m1 'character(s):' "$work/$name.log"
}
expect_refused() { # expect_refused LOGNAME [args]
  line=$(select_screen "$@")
  case "$line" in
    *"1 character(s): Update Hailstone to play here"*) echo "PASS $1: $line" ;;
    *) fail=1; echo "FAIL $1: wanted the one character \"Update Hailstone to play here\", got: ${line:-no character list}" ;;
  esac
}
expect_admitted() { # expect_admitted LOGNAME [args]
  line=$(select_screen "$@")
  case "$line" in
    ""|*"Update Hailstone"*|*"Hailstone client required"*) fail=1; echo "FAIL $1: ${line:-no character list}" ;;
    *) echo "PASS $1: $line" ;;
  esac
}

sql min_build.sql || exit 1
timeout 300 stdbuf -oL "$probe" "$host" "$ug" "$pg" --char "$cg" --seconds 200 --quest "$here/min_build.quest" >"$work/min_build_gm.log" 2>&1 &
gm=$!
n=0
while kill -0 "$gm" 2>/dev/null && ! grep -q 'Server policy: min_build 99.0.0' "$work/min_build_gm.log" && [ $n -lt 120 ]; do
  sleep 1; n=$((n + 1))
done
expect_refused min_build_refused
expect_admitted min_build_newer --build "99.0.0 (smoke)"
rc=0; wait "$gm" || rc=$?
judge min_build_gm "$rc"

sql min_build_restore.sql || exit 1
rc=0
# min_build 99.0.0 still holds until this run applies the restore, so the GM logs in as a 99.0.0 build too.
timeout 200 stdbuf -oL "$probe" "$host" "$ug" "$pg" --char "$cg" --seconds 120 --build "99.0.0 (smoke)" --quest "$here/min_build_restore.quest" >"$work/min_build_restore.log" 2>&1 || rc=$?
judge min_build_restore "$rc"
expect_admitted min_build_after
exit $fail
