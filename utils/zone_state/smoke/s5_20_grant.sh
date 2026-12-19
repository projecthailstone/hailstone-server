#!/usr/bin/env bash
# Same parameters as s5_20_ground.sh. The GM starts in the test zone with
# no test item. A timer summons one just before the host is killed. Check the
# grant is newer than the backup and the character sees precisely one on login.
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
fill() { sed "s/@ZONE@/$zone/g;s/@ITEM@/$item/g;s/s5-11-smoke/s5-20-grant/g" "$here/$1"; }
content() { sh -c "$CONTENT_SQL -N -B"; }
player() { sh -c "$PLAYER_SQL -N -B"; }
read -r scripts own zid < <(fill zs_items_check.sql | content)
[[ $scripts -gt 0 && $own == 0 && $zid =~ ^[1-9][0-9]*$ ]]
ctl --json cluster | jq -e '[.hosts[] | select(.connected)] | length == 2 and all(.[]; .zones == [])' >/dev/null
cid=$(echo "SELECT id FROM character_data c WHERE c.name='$4' AND c.zone_id=$zid AND NOT EXISTS
 (SELECT 1 FROM inventory i WHERE i.character_id=c.id AND (i.item_id=$item OR i.slot_id=33))" | player)
[[ $cid =~ ^[1-9][0-9]*$ ]]
last=$(echo 'SELECT COALESCE(MAX(id),0) FROM hs_zone_effects' | player)
cleanup() {
	if [[ -n ${probe:-} ]]; then kill "$probe" 2>/dev/null || true; fi
	fill zs_items_script_off.sql | content
}
body="FROM_BASE64('$(fill s5_20_grant.lua | base64 -w0)')"
[[ $({ fill zs_items_script.sql | sed "s|@BODY@|$body|g"; echo 'SELECT ROW_COUNT();'; } | content) == 1 ]]
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
cat >"$work/grant.quest" <<END
stop-on-fail
zone $zone
wait 6
say #reload quest
wait 5
say #rules set ZoneState:DeltaIntervalMS 1000
wait 2
expect-no-item $item
say s520 start
wait 3
expect-chat s520 timer armed
wait 55
camp
END
timeout 145 stdbuf -oL "${PLAYPROBE:-playprobe}" "$1" "$2" "$3" --char "$4" --seconds 120 --quest "$work/grant.quest" >"$work/grant.log" 2>&1 &
probe=$!
for n in {1..65}; do
	grep -q 'chat: s520 timer armed' "$work/grant.log" && break
	kill -0 "$probe" && ! grep -q 'QUEST FAIL' "$work/grant.log" || exit 1
	sleep 1
done
grep -q 'chat: s520 timer armed' "$work/grant.log"
pid=$(ctl --json cluster | jq -er --arg z "$zone" '.hosts[]|select(.connected and any(.zones[];.zone==$z and .players==1))|.pid')
S520_GRANT_LOG="$work/grant.log" "$here/s5_20_takeover.sh" "$zone" "$pid" | tee "$work/takeover"
kill "$probe" 2>/dev/null || true
wait "$probe" || true
probe=
seq=$(sed -n 's/.*copy seq \[\([0-9]*\)\].*/\1/p' "$work/takeover")
grant=$(echo "SELECT zone_seq FROM hs_zone_effects WHERE id>$last AND zone_id=$zid AND instance_id=0 AND kind=6 AND character_id=$cid AND item_id=$item" | player)
echo "Snapshot sequence $seq, grant sequence $grant"
sleep 10
cat >"$work/count.quest" <<END
stop-on-fail
zone $zone
wait 8
say s520 count
wait 2
expect-chat s520 count 1
expect-item $item
say s520 clean
wait 2
expect-chat s520 remaining 0
camp
END
timeout 145 stdbuf -oL "${PLAYPROBE:-playprobe}" "$1" "$2" "$3" --char "$4" --seconds 120 --quest "$work/count.quest" >"$work/count.log" 2>&1
grep 'QUEST SUMMARY' "$work/count.log"
ctl zone stop "$zone"
[[ $seq =~ ^[0-9]+$ && $grant =~ ^[0-9]+$ && $grant -gt $seq ]]
echo "PASS one timer grant after the last copy, one item on login"
