#!/bin/bash
# Live test of slice N5, the Find window's quest NPCs answered by the zone (docs/server/hailstone-native.md
# section 3, "Live tests"). Needs the slice N0 playprobe verbs (quest-npcs, expect-quest-npc, expect-no-quest-npc).
#
# Usage: quest_npcs.sh HOST[:PORT] USER PASS CHAR
#   CHAR: a GM (status 255) on account USER.
#   SQL (required): a command that runs SQL from its stdin against the CONTENT database, printing rows tab-separated
#     without a header, for example SQL='mariadb -N -B -h <host> -u <user> -p<password> <content db>'.
#   Environment: PLAYPROBE (default ../hailstone-client/build/playprobe), EQ_GAME_DIR (the game folder, as playprobe
#   needs), ZONE (default qeynos2; its quest scripts must load from the content database). Logs go to LOGS (default
#   /tmp/quest-npcs-<time>).
#
# What it does to quest_scripts: sets every row's handlers to NULL (the zone computes them again at the quest's #rq:
# stale-on-NULL), stores two probe scripts under hs_probe/ for the run and deletes them at the end (also on a failed
# run). It checks that no quest script row is left with handlers NULL after the reload, and the playprobe run checks
# the lists the zone sent.
#
# Never commit an address, an account or a password: pass them here.
set -uo pipefail

if [ $# -lt 4 ] || [ -z "${SQL:-}" ]; then
  sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
fi
host=$1 user=$2 pass=$3 char=$4
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-$here/../../../../hailstone-client/build/playprobe}
zone=${ZONE:-qeynos2}
logs=${LOGS:-/tmp/quest-npcs-$(date +%Y%m%d-%H%M%S)}
[ -x "$probe" ] || { echo "quest_npcs: no playprobe at $probe (set PLAYPROBE)" >&2; exit 2; }
[ -n "${EQ_GAME_DIR:-}" ] || { echo "quest_npcs: set EQ_GAME_DIR to the game folder" >&2; exit 2; }
mkdir -p "$logs"

sql() { sh -c "$SQL"; }
q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/\\\\/\\\\\\\\/g; s/'/\\\\'/g")"; }

failed=0
pass_() { echo "PASS $1"; }
fail_() { echo "FAIL $1"; failed=1; }

# Two NPC types that spawn in the zone (version 0), each the only type of its name there, with plain names and no
# quest script of their own (by id or name, in any folder).
picked=$(sql <<EOF | grep -E '^[0-9]+	' | head -2
SELECT nt.id, nt.name
FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID JOIN npc_types nt ON nt.id = se.npcID
WHERE s.zone = '$zone' AND s.version IN (0, -1) AND nt.name REGEXP '^[A-Za-z]+(_[A-Za-z]+)+\$'
  AND NOT EXISTS (SELECT 1 FROM quest_scripts qs WHERE qs.path LIKE CONCAT('%/', nt.name, '.lua')
      OR qs.path LIKE CONCAT('%/', nt.id, '.lua') OR qs.path LIKE CONCAT('%/', nt.name, '\\_', nt.id, '.lua')
      OR qs.attach LIKE CONCAT('%/', nt.name) OR qs.attach LIKE CONCAT('%/', nt.id))
GROUP BY nt.name HAVING COUNT(DISTINCT nt.id) = 1
ORDER BY MIN(nt.id);
EOF
)
say_id=$(echo "$picked" | sed -n 1p | cut -f1) say_name=$(echo "$picked" | sed -n 1p | cut -f2)
trade_id=$(echo "$picked" | sed -n 2p | cut -f1) trade_name=$(echo "$picked" | sed -n 2p | cut -f2)
if [ -z "$say_id" ] || [ -z "$trade_id" ]; then
  echo "quest_npcs: found no two NPC types without quests in $zone (SQL output: $picked)" >&2
  exit 2
fi
echo "== probes: say on $say_name ($say_id), trade on $trade_name ($trade_id) in $zone"

say_body="quest.npc({zone = \"$zone\", version = 0, id = $say_id}, {
	say = function(e) e.self:Say(\"n5 probe\") end,
})
"
trade_v1="quest.npc({zone = \"$zone\", version = 0, id = $trade_id}, {
	trade = function(e) require(\"items\").return_items(e.self, e.other, e.trade) end,
})
"
trade_v2="quest.npc({zone = \"$zone\", version = 0, id = $trade_id}, {
	say = function(e) e.self:Say(\"n5 probe v2\") end,
	trade = function(e) require(\"items\").return_items(e.self, e.other, e.trade) end,
})
"
put() { # PATH BODY
  echo "REPLACE INTO quest_scripts (path, body, checksum, updated_by) VALUES ($(q "$1"), $(q "$2"), MD5($(q "$2")), 'n5-smoke');"
}
remove_probes() {
  echo "DELETE FROM quest_scripts WHERE path IN ('hs_probe/n5_say.lua', 'hs_probe/n5_trade.lua');" | sql
}
trap remove_probes EXIT

{
  echo "UPDATE quest_scripts SET handlers = NULL, updated_at = updated_at;"
  put hs_probe/n5_say.lua "$say_body"
  put hs_probe/n5_trade.lua "$trade_v1"
} | sql || { echo "quest_npcs: the probe SQL failed" >&2; exit 2; }

sed -e "s/@ZONE@/$zone/g" -e "s/@SAY@/$say_name/g" -e "s/@TRADE@/$trade_name/g" \
  "$here/quest_npcs.quest" > "$logs/quest_npcs.quest"
log=$logs/quest_npcs.log
timeout 600 stdbuf -oL "$probe" "$host" "$user" "$pass" --char "$char" --seconds 300 --quest "$logs/quest_npcs.quest" \
  > "$log" 2>&1 & pid=$!

wait_step() { # PATTERN: waits (up to 240 s) for playprobe to start the step
  local i
  for i in $(seq 1 240); do
    grep -qE "QUEST \[[0-9]+\] $1\$" "$log" 2>/dev/null && return 0
    kill -0 $pid 2>/dev/null || return 1
    sleep 1
  done
  return 1
}

if wait_step 'wait 20'; then
  # The #rq before it computed every handlers NULL again (the modules under lua_modules/, plugins/ and mods/
  # attach nothing and keep NULL).
  left=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE handlers IS NULL AND path NOT LIKE 'lua\\_modules/%'
    AND path NOT LIKE 'plugins/%' AND path NOT LIKE 'mods/%';" | sql | grep -E '^[0-9]+$')
  [ "$left" = "0" ] && pass_ "no script row left with handlers NULL" || fail_ "rows with handlers NULL: ${left:-?}"
  masks=$(echo "SELECT path, handlers FROM quest_scripts WHERE path LIKE 'hs\\_probe/n5\\_%' ORDER BY path;" | sql | tr '\t\n' ' ')
  [ "$masks" = "hs_probe/n5_say.lua 2 hs_probe/n5_trade.lua 1 " ] && pass_ "probe masks: $masks" || fail_ "probe masks: $masks"
  { put hs_probe/n5_trade.lua "$trade_v2"; echo "DELETE FROM quest_scripts WHERE path = 'hs_probe/n5_say.lua';"; } | sql
else
  fail_ "playprobe never reached pause 1 (see $log)"
fi
if wait_step 'wait 21'; then
  remove_probes
else
  fail_ "playprobe never reached pause 2 (see $log)"
fi

wait $pid || failed=1
r=$(grep -o 'QUEST SUMMARY: .*' "$log" | tail -1)
echo "quest_npcs: ${r:-no summary (see $log)}"
grep -q 'QUEST FAIL' "$log" && failed=1
echo "logs in $logs"
exit $failed
