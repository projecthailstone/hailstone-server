#!/bin/sh
# Content registry slice R7, live (docs/server/content-registry.md slice 7; the owner's option A): running buffs
# keep the spell data they were cast with. buff_setup.sql + buff_setup.quest (the test buff, +100 maximum hp, applied);
# buff_edit.sql + buff_keep.quest (cast it, apply +140: the running buff stays at +100; cast again: +140);
# buff_retire.sql + buff_retire.quest (cast it, apply its deletion: the running buff stays at +140 and takes exactly
# that with it when clicked off). After a failure, buff_retire.sql + buff_cleanup.quest leave nothing pending.
#
# Usage: buff.sh HOST[:PORT] USER PASS CHAR [SPELL]
#   SPELL      the test buff's spell id (default 44995): an id spells_new lacks, or this test's own from an earlier
#              run (live or retired; it is replaced). No content row may name it.
#   MARIADB    the client command for the content database, as one string (default: mariadb). For example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   PLAYPROBE  the playprobe binary with slice N0's verbs (default: playprobe on PATH); EQ_GAME_DIR set as for
#              live_smoke.sh.
#   CHAR is a GM (status 255) with no target kept between logins. No other content edit may be pending (the quests
#   apply). The zone log should show "[1] spell records kept for running buffs" at each of the two applies.
set -eu
[ $# -ge 4 ] || { sed -n '8,17p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4 spell=${5:-44995}
case $spell in *[!0-9]*|'') echo "SPELL must be a number"; exit 2;; esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

run() {
  sed "s/%SPELL%/$spell/g" "$here/$1.quest" > "$work/$1.quest"
  rc=0
  timeout 180 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 120 --quest "$work/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  cp "$work/$1.log" "${REGISTRY_LOGS:-/tmp}/registry_$1.log" 2>/dev/null || true
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
    return 0
  fi
  fail=1
  echo "FAIL $1: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  return 1
}

sql() {
  if ! sed "s/%SPELL%/$spell/g" "$here/$1.sql" | $mariadb > "$work/$1.out" 2>&1; then
    echo "FAIL $1.sql:"; sed 's/^/  /' "$work/$1.out"; exit 1
  fi
}

cleanup() {
  sql buff_retire
  run buff_cleanup || true
}

sql buff_setup
run buff_setup || { cleanup; exit 1; }
sql buff_edit
run buff_keep || { cleanup; exit 1; }
sql buff_retire
run buff_retire || { run buff_cleanup || true; exit 1; }
exit $fail
