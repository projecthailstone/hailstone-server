#!/bin/sh
# Wave 4's manual check of slice R3c (docs/server/content-registry.md slice 3c, Client::m_summon_held): a retired
# item the character holds goes into a transformation mold, the combine runs, and the item comes back on the cursor.
# playprobe has no combine step, so part 3 is done by hand in a client.
#
#   1. mold_edit.sql (item 1040002, a copy of a one-hand slasher any class can wield), mold_before.quest: the apply adds
#      it; the blade is summoned and equipped in the primary hand, then a one-hand slashing transformation mold is
#      summoned (onto the cursor).
#   2. mold_retire.sql, mold_retired.quest: the apply retires the blade; it is still held, #summonitem refuses it.
#   3. By hand (the script waits for Enter): log the character in, put the mold in the inventory, open it, take the
#      blade from the primary hand and put it in the mold's slot, Combine.
#      Expected: "...transformed" (TRANSFORM_COMPLETE) and the blade on the cursor (not "Item 1040002 is retired.").
#      Put it in the inventory and camp out.
#   4. mold_after.quest: the blade is held; it is removed.
#
# Usage: mold.sh HOST[:PORT] USER PASS CHAR
#   MARIADB    the client command for the content database, as one string (default: mariadb), as for items.sh.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh.
#   CHAR is a GM (status 255) with an empty cursor and room for two items (whatever its primary hand holds is moved to
#   the inventory). No other content edit may be pending. The rules
#   Inventory:AllowAnyWeaponTransformation and Inventory:DeleteTransformationMold may have any value.
set -eu
[ $# -eq 4 ] || { sed -n '6,21p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

run() {
  rc=0
  timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 60 --quest "$2" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    echo "PASS $1: ${summary#QUEST SUMMARY: }"
  else
    fail=1
    echo "FAIL $1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
  cp "$work/$1.log" "${REGISTRY_LOGS:-/tmp}/registry_$1.log" 2>/dev/null || true
}

if ! $mariadb < "$here/mold_edit.sql" > "$work/edit.out" 2>&1; then
  echo "FAIL mold_edit.sql:"; sed 's/^/  /' "$work/edit.out"; exit 1
fi
mold=$(awk 'NR > 1 && $1 ~ /^[0-9]+$/ { print $1; exit }' "$work/edit.out")
[ -n "$mold" ] || { echo "FAIL no transformation mold for one-hand slashers (bagtype 55, ITEMTransfig1HS) in items"; exit 1; }
echo "mold: $(grep -m1 "^$mold" "$work/edit.out")"
sed "s/MOLD_ID/$mold/g" "$here/mold_before.quest" > "$work/mold_before.quest"
run mold_before "$work/mold_before.quest"
[ "$fail" = 0 ] || exit 1

if ! $mariadb < "$here/mold_retire.sql" > "$work/retire.out" 2>&1; then
  echo "FAIL mold_retire.sql:"; sed 's/^/  /' "$work/retire.out"; exit 1
fi
run mold_retired "$here/mold_retired.quest"
[ "$fail" = 0 ] || exit 1

echo "Now by hand: log $char in, put the mold ($mold) from the cursor in the inventory and open it, move Registry Mold"
echo "Blade (1040002) from the primary hand into it, Combine."
echo "Expected: the transform message and the blade on the cursor. Put it in the inventory, camp, then press Enter."
read -r _
run mold_after "$here/mold_after.quest"
exit $fail
