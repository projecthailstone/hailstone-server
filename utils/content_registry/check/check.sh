#!/bin/sh
# Content registry slice R3b, live (docs/server/content-registry.md, slice 3b): item and spell validation.
#   1. references.sql: every query a retirement check runs, against the real schema (missing tables are skipped).
#   2. check_all.quest: #content check all passes; stock problems are warnings. Prints the rows, time and warnings.
#   3. refuse.sql (item 1001 names a missing spell), refused.quest (#content check refuses it), then item 1001's
#      clickeffect back to the value saved before.
#   4. retire: an item a loot table names is deleted (its row kept in hs_check_r3b_item), retire.quest (#content
#      check refuses the retirement and names lootdrop_entries), then the row back.
#   5. passed.quest: passes again, with nothing added, changed or retired since boot.
# What it changed is put back on exit whatever happens; a leftover hs_check_r3b_item from a killed run is put back
# first.
#
# Usage: check.sh HOST[:PORT] USER PASS CHAR
#   Start (or restart) the servers first: world reads its baseline of the items table at boot, and the edits must
#   come after that.
#   MARIADB    the client command for the content database, as one string (default: mariadb). For example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   CHECK_LOGS where the probe logs are copied (default /tmp).
#   CHAR is a GM (status 255).
set -eu
[ $# -eq 4 ] || { sed -n '2,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)

# one statement; prints the first column of the first row (batch output: a header line, then the rows)
q() { printf '%s\n' "$1" | $mariadb | sed -n 2p | cut -f1; }

clickeffect=
put_back_item() {
  if [ "$(q "SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_check_r3b_item';")" = 1 ]; then
    printf '%s\n' "INSERT IGNORE INTO items SELECT * FROM hs_check_r3b_item; DROP TABLE hs_check_r3b_item;" | $mariadb \
      || { echo "FAIL the retired item could not be put back: INSERT IGNORE INTO items SELECT * FROM hs_check_r3b_item, then DROP TABLE hs_check_r3b_item"; return 1; }
  fi
}
put_back_clickeffect() {
  [ -n "$clickeffect" ] || return 0
  printf '%s\n' "UPDATE items SET clickeffect = $clickeffect WHERE id = 1001;" | $mariadb \
    || { echo "FAIL item 1001 could not be put back: set its clickeffect to $clickeffect by hand"; return 1; }
}
restore() { put_back_clickeffect || true; put_back_item || true; rm -rf "$work"; }
trap restore EXIT

fail=0
# run NAME SECONDS [QUEST_FILE]: plays the quest, prints its result and the content check answers it saw
run() {
  quest=${3:-$here/$1.quest}
  rc=0
  timeout $(($2 + 60)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$2" --quest "$quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
  fi
  grep -i 'chat: content check' "$work/$1.log" | sed 's/^/  /' || true
  cp "$work/$1.log" "${CHECK_LOGS:-/tmp}/$1.log" 2>/dev/null || true
}
# need NAME TEXT: the quest's content check answer also holds TEXT (one chat line holds the whole answer)
need() {
  if grep -i 'chat: content check' "$work/$1.log" | grep -qiF "$2"; then
    echo "PASS $1: the answer names \"$2\""
  else
    fail=1
    echo "FAIL $1: the answer does not name \"$2\""
  fi
}

# leftovers of a killed run, then what the edits will change
put_back_item
clickeffect=$(q "SELECT clickeffect FROM items WHERE id = 1001;")
case "$clickeffect" in
  '') echo "FAIL item 1001 is not in the items table: this test needs it"; exit 1 ;;
  44999) clickeffect=; echo "FAIL item 1001's clickeffect is 44999 (a killed run?): put its stock value back (-1) first"; exit 1 ;;
esac
if [ "$(q "SELECT COUNT(*) FROM spells_new WHERE id = 44999;")" != 0 ]; then
  echo "FAIL spell 44999 exists here: refuse.sql needs a spell id that does not"; exit 1
fi

# 1. every reference query, on the real schema
n=0 skipped=0
while IFS= read -r line; do
  case "$line" in ''|--*) continue ;; esac
  n=$((n + 1))
  if printf '%s\n' "$line" | $mariadb > /dev/null 2> "$work/ref.err"; then
    :
  elif grep -q "doesn't exist" "$work/ref.err"; then
    skipped=$((skipped + 1))
    echo "  skipped (no table): $line"
  else
    fail=1
    echo "FAIL references.sql: $line"
    sed 's/^/  /' "$work/ref.err"
  fi
done < "$here/references.sql"
echo "references.sql: $n queries, $skipped skipped for a missing table"

# 2. check all
run check_all 160
grep -io 'chat: content check passed.*' "$work/check_all.log" | grep -io '[0-9]* rows checked in [0-9.]* s, [0-9]* warnings' \
  | sed 's/^/check_all: /' || true

# 3. a changed row that names a missing spell
$mariadb < "$here/refuse.sql"
run refused 40
need refused "item 1001 clickeffect"
put_back_clickeffect

# 4. a retirement while a loot table names the item
retire=$(q "SELECT le.item_id FROM lootdrop_entries le JOIN items i ON i.id = le.item_id WHERE le.item_id <> 1001 ORDER BY le.item_id LIMIT 1;")
if [ -z "$retire" ]; then
  fail=1
  echo "FAIL retire: no item named by lootdrop_entries"
else
  printf '%s\n' "CREATE TABLE hs_check_r3b_item AS SELECT * FROM items WHERE id = $retire; DELETE FROM items WHERE id = $retire;" | $mariadb
  cat > "$work/retire.quest" <<EOF
# Slice R3b, live (written by check.sh): item $retire was deleted after boot while lootdrop_entries names it.
stop-on-fail
say #content check
wait 10
expect-chat Content check refused
EOF
  run retire 40 "$work/retire.quest"
  need retire "item $retire: cannot be retired while content names it ("
  need retire "lootdrop_entries"
  put_back_item
fi

# 5. all back: passes, nothing differs from boot
run passed 40
need passed "0 added, 0 changed, 0 retired"

[ "$fail" = 0 ] && echo "PASS check.sh" || echo "FAIL check.sh"
exit "$fail"
