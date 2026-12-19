#!/usr/bin/env bash
# Disposable, idle two-host stack, one GM with an empty cursor and none of ITEM.
# As in zs_items.sh set CONTENT_SQL, PLAYER_SQL, PLAYPROBE and EQ_GAME_DIR. Also
# set HSCTL_URL and HSCTL_TOKEN. Temporarily enables PersistGroundItems on the
# default ruleset for new zone boots. Kills the host carrying the test zone.
# s5_20_ground.sh HOST:PORT USER PASS CHAR
set -euo pipefail
[[ $# == 4 ]] || exit 2
: "${CONTENT_SQL:?}" "${PLAYER_SQL:?}" "${HSCTL_URL:?}" "${HSCTL_TOKEN:?}"
here=$(cd "$(dirname "$0")" && pwd)
zone=${ZONE:-qeytoqrg}
item=${ITEM:-13073}
container=${HSC_CONTAINER:-hailstorm-server}
[[ $zone =~ ^[a-zA-Z0-9_]+$ && $item =~ ^[1-9][0-9]*$ && $4 =~ ^[a-zA-Z]+$ ]] || exit 2
work=$(mktemp -d)
echo "Probe logs in $work"
ctl() { docker exec -e HSCTL_TOKEN -e HSCTL_URL "$container" /server/bin/hsctl "$@"; }
fill() { sed "s/@ZONE@/$zone/g;s/@ITEM@/$item/g;s/@ZONEID@/${zid:-0}/g" "$here/$1"; }
content() { sh -c "$CONTENT_SQL -N -B"; }
player() { sh -c "$PLAYER_SQL -N -B"; }
rows() { fill zs_items_rows.sql | player; }
rule="ruleset_id=1 AND rule_name='ZoneState:PersistGroundItems'"
read -r scripts own zid < <(fill zs_items_check.sql | content)
[[ $scripts -gt 0 && $own == 0 && $zid =~ ^[1-9][0-9]*$ && $(rows) == 0 ]]
ctl --json cluster | jq -e '[.hosts[] | select(.connected)] | length == 2 and all(.[]; .zones == [])' >/dev/null
[[ $(echo "SELECT COUNT(*) FROM character_data c WHERE c.name='$4' AND NOT EXISTS
 (SELECT 1 FROM inventory i WHERE i.character_id=c.id AND (i.item_id=$item OR i.slot_id=33))" | player) == 1 ]]
old=$(echo "SELECT rule_value FROM rule_values WHERE $rule" | player)
[[ $old == false || $old == true ]]
cleanup() {
	if [[ -n ${probe:-} ]]; then kill "$probe" 2>/dev/null || true; fi
	if [[ $old == false ]]; then
		echo "UPDATE rule_values SET rule_value='false' WHERE $rule AND rule_value='true'" | player || echo "Restore PersistGroundItems" >&2
	fi
	fill zs_items_script_off.sql | content
}
body="FROM_BASE64('$(fill zs_items_player.lua | base64 -w0)')"
[[ $({ fill zs_items_script.sql | sed "s|@BODY@|$body|g"; echo 'SELECT ROW_COUNT();'; } | content) == 1 ]]
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
echo "UPDATE rule_values SET rule_value='true' WHERE $rule" | player
cat >"$work/drop.quest" <<END
stop-on-fail
zone $zone
wait 5
say #reload quest
wait 6
expect-no-item $item
say zs_items count
wait 2
expect-chat zs_items count 0
say zs_items drop
wait 3
expect-chat zs_items dropped: count 1
wait 60
camp
END
timeout 140 stdbuf -oL "${PLAYPROBE:-playprobe}" "$1" "$2" "$3" --char "$4" --seconds 120 --quest "$work/drop.quest" >"$work/drop.log" 2>&1 &
probe=$!
for n in {1..65}; do
	grep -q 'QUEST PASS .*zs_items dropped: count 1' "$work/drop.log" && break
	kill -0 "$probe" && ! grep -q 'QUEST FAIL' "$work/drop.log" || exit 1
	sleep 1
done
grep -q 'QUEST PASS .*zs_items dropped: count 1' "$work/drop.log"
[[ $(rows) == 1 ]]
pid=$(ctl --json cluster | jq -er --arg z "$zone" '.hosts[]|select(.connected and any(.zones[];.zone==$z and .players==1))|.pid')
"$here/s5_20_takeover.sh" "$zone" "$pid"
[[ $(rows) == 1 ]]
echo "PASS one ground row before and after takeover"
kill "$probe" 2>/dev/null || true
wait "$probe" || true
probe=
sleep 10
cat >"$work/pick.quest" <<END
stop-on-fail
zone $zone
wait 7
say zs_items count
wait 2
expect-chat zs_items count 1
expect-no-item $item
pickup
wait 3
expect-item $item
say zs_items count
wait 2
expect-chat zs_items count 0
say zs_items bags
wait 2
expect-chat zs_items bags 1
say zs_items clean
wait 2
expect-chat zs_items clean: 0 left
camp
END
timeout 140 stdbuf -oL "${PLAYPROBE:-playprobe}" "$1" "$2" "$3" --char "$4" --seconds 115 --quest "$work/pick.quest" >"$work/pick.log" 2>&1
grep 'QUEST SUMMARY' "$work/pick.log"
[[ $(rows) == 0 ]]
echo "PASS one pickup and no remaining ground row"
ctl zone stop "$zone"
