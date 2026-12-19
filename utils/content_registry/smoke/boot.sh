#!/bin/sh
# Content registry slice R2, live (docs/server/content-registry.md, slices 2 and 3c): world picks the item and
# spell segments at boot (reused, or built by the boot apply) and zones map them. Checks the registry files on the server, then plays boot.quest.
#
# Usage: boot.sh RUNTIME_DIR HOST[:PORT] USER PASS CHAR [NAME] [SPELL] [GEM]
#   RUNTIME_DIR  the server's folder (holds shared/ and logs/); run this on the server host after the servers started
#   NAME         item 1001's name as the tables hold it now (default "Cloth Cap"; "Registry Boot Cap" after rename.sql)
#   SPELL, GEM   a self-buff CHAR has scribed, and the gem to memorize it in (default 278 Spirit of Wolf, gem 1)
#   PLAYPROBE    the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh
set -eu
[ $# -ge 5 ] || { sed -n '4,11p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
rt=$1 host=$2 user=$3 pass=$4 char=$5
name=${6:-Cloth Cap} spell=${7:-278} gem=${8:-1}
fail=0
ok()  { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }

reg="$rt/shared/content"
if [ -f "$reg/current" ]; then
  # slice R3c: the registry version is the last content version that changed items or spells (0 never: the boot
  # applies first), and its files are a base or a base plus a delta
  read -r cset version build < "$reg/current"
  [ "$version" != 0 ] && ok "current names set $cset version $version build $build" \
    || bad "current is '$cset $version $build': version 0 means nothing was applied"
  dir="$reg/$cset"
  man="$dir/v$version.$build.manifest"
  if [ -s "$man" ]; then
    ok "v$version.$build.manifest present"
    for f in $(sed -n 's/^\(items_base\|items_delta\|spells_base\|spells_delta\|aa\)=\([^ ]*\).*/\2/p' "$man"); do
      [ -s "$dir/$f" ] && ok "$f present ($(wc -c < "$dir/$f") bytes)" || bad "$f named by the manifest is missing"
    done
  else
    bad "v$version.$build.manifest missing"
  fi
else
  bad "no $reg/current"
fi
[ -e "$rt/shared/items" ] && echo "NOTE the old shared_memory files (shared/items, shared/spells) are unused now; remove them"

if grep -hq 'Content registry: set \[' "$rt"/logs/world*.log 2>/dev/null; then
  ok "world picked the registry: $(grep -h 'Content registry: set \[' "$rt"/logs/world*.log | tail -1 | sed 's/.*Content registry: //')"
else
  bad "world's log has no 'Content registry: set [...]' line"
fi
if grep -hq "Content registry: set \[$cset\] version \[$version\]" "$rt"/logs/zone/*.log "$rt"/logs/*zone*.log 2>/dev/null; then
  ok "zones mapped version $version"
else
  bad "no zone log with 'Content registry: set [$cset] version [$version]'"
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
sed -e "s/%NAME%/$name/g" -e "s/%SPELL%/$spell/g" -e "s/%GEM%/$gem/g" "$here/boot.quest" > "$work/boot.quest"
rc=0
timeout 200 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 150 --quest "$work/boot.quest" > "$work/boot.log" 2>&1 || rc=$?
summary=$(grep -o 'QUEST SUMMARY: .*' "$work/boot.log" | tail -1)
if [ "$rc" = 0 ]; then
  ok "boot.quest: ${summary#QUEST SUMMARY: }"
else
  bad "boot.quest: ${summary:-no summary (exit $rc)}"
  grep 'QUEST FAIL' "$work/boot.log" | sed 's/^/  /'
fi
cp "$work/boot.log" "${REGISTRY_LOGS:-/tmp}/registry_boot.log" 2>/dev/null || true
exit $fail
