#!/bin/sh
# hs-control slice M3 live checks (docs/server/management.md slice 3): the world link, the content feed applied
# through hs-control, the audit rows of both kinds of apply, and quests reload.
#
#   MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>' PLAYPROBE=<playprobe> \
#     EQ_GAME_DIR=<dir> utils/control/smoke/feed_via_control.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh. GMCHAR has status 255. Takes about 3 minutes.
# Checks:
#   1. hsctl status: world connected, the content version current;
#   2. utils/content_feed/smoke/edit.sql, then feed_via_control.quest: the unapplied edits are not seen; at its
#      marker the script runs `hsctl content apply -m feed_via_control`, which answers "Content applied: version N";
#      the client gets every edit without zoning;
#   3. the audit row of that apply was written by world in its journal transaction: action content.apply, source
#      cli, the owner's name and role, content_version N, the counts in `after`;
#   4. hsctl status follows: version N, moved by "control" (the feed.version event);
#   5. a second hsctl content apply changes nothing ("Content unchanged") and hs-control writes its row;
#   6. hsctl quests reload qeynos2 (sent), a zone that is not running (listed), a bad name (refused, exit 1); the
#      reloads are audited (quests.reload); then hsctl quests reload (all zones) after the named one: sent to every
#      zone server, and every running zone's log (/server/logs/zone in the container) shows a new "Reloading
#      [Quest]" line (a named reload must not narrow later ones to its zone; SKIP when the zone logs show none);
#   7. restore.sql and feed_restore.quest (an in-game #content apply): its audit row has source world and names the
#      GM's account and character.
set -u
[ $# -eq 4 ] || { sed -n '5,8p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m3_env.sh"
host=$1 user=$2 passwd=$3 char=$4

# 1. the link
status=$(hsctl --json status 2>&1)
if [ "$(echo "$status" | jq -r '.world.connected' 2>/dev/null)" = true ] &&
	[ "$(echo "$status" | jq -r '.feed.current' 2>/dev/null)" = true ]; then
	pass "world connected: build $(echo "$status" | jq -r '.world.build'), content version $(echo "$status" | jq -r '.feed.version')"
else
	fail "world not connected to hs-control: $status"
	exit 1
fi

# 2. the feed through hs-control
sql <"$feed_smoke/edit.sql" || { fail "edit.sql"; exit 1; }
start_probe feed_via_control "$smoke_dir/feed_via_control.quest" "$host" "$user" "$passwd" "$char"
if wait_marker feed_via_control 'QUEST PASS \[[0-9]*\]: chat "version"' 180; then
	out=$(hsctl content apply -m feed_via_control 2>&1)
	case $out in
	"Content applied: version "*) pass "hsctl content apply: $out" ;;
	*) fail "hsctl content apply: $out" ;;
	esac
else
	fail "feed_via_control: the marker check never passed"
fi
finish_probe feed_via_control
applied=$(echo "${out:-}" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p')

# 3. world's audit row
row=$(last_audit content.apply)
if [ -n "$applied" ] && echo "$row" | jq -e --arg o "$owner" --arg v "$applied" \
	'.source == "cli" and .admin_name == $o and .role == "owner" and .result == "ok" and
	 (.content_version | tostring) == $v and (.after | fromjson | .changed) >= 5' >/dev/null 2>&1; then
	pass "audit: content.apply by $owner (cli), version $applied, written by world"
else
	fail "audit row of the apply: $row"
fi

# 4. status follows
sleep 1
status=$(hsctl --json status 2>&1)
if [ "$(echo "$status" | jq -r '.feed.version')" = "$applied" ] && [ "$(echo "$status" | jq -r '.feed.last_by')" = control ]; then
	pass "status: version $applied, moved by control"
else
	fail "status after the apply: $(echo "$status" | jq -c '.feed')"
fi

# 5. nothing to apply
out=$(hsctl content apply 2>&1)
row=$(last_audit content.apply)
case $out in
"Content unchanged"*)
	if echo "$row" | jq -e '.source == "cli" and .result == "ok" and (.message | startswith("Content unchanged"))' >/dev/null 2>&1; then
		pass "second apply unchanged, audited by hs-control: $out"
	else
		fail "second apply's audit row: $row"
	fi
	;;
*) fail "second apply: $out" ;;
esac

# 6. quests reload
out=$(hsctl --json quests reload qeynos2 2>&1)
if echo "$out" | jq -e '.sent >= 0 and (.not_running | type) == "array"' >/dev/null 2>&1; then
	pass "quests reload qeynos2: $(echo "$out" | jq -c '{sent, not_running}')"
else
	fail "quests reload qeynos2: $out"
fi
out=$(hsctl --json quests reload nosuchzone 2>&1)
if echo "$out" | jq -e '.sent == 0 and .not_running == ["nosuchzone"]' >/dev/null 2>&1; then
	pass "quests reload of a zone not running lists it"
else
	fail "quests reload nosuchzone: $out"
fi
if out=$(hsctl quests reload 'Bad;Name' 2>&1); then
	fail "a bad zone name was accepted: $out"
else
	case $out in *"400 invalid"*) pass "a bad zone name refused (400)" ;; *) fail "bad zone name: $out" ;; esac
fi
row=$(last_audit quests.reload)
if echo "$row" | jq -e --arg o "$owner" '.admin_name == $o and .result == "ok" and .target_type == "zones"' >/dev/null 2>&1; then
	pass "audit: quests.reload $(echo "$row" | jq -r '.target_key')"
else
	fail "audit row of quests reload: $row"
fi

# 6b. all zones after a named reload: every running zone server reloads
zone_ports=$(hsctl --json status 2>/dev/null | jq -r '.zones[] | select(.short_name != "" and .booting == false) | .port')
reload_counts() {
	docker exec "$container" sh -c 'for p in '"$(echo $zone_ports)"'; do
		f=$(ls -t /server/logs/zone/*_port_${p}_*.log 2>/dev/null | head -1); n=0
		[ -n "$f" ] && n=$(grep -c "Reloading \[Quest\]" "$f")
		echo "$p $n"
	done'
}
hsctl quests reload qeynos2 >/dev/null 2>&1
sleep 2
counts_before=$(reload_counts)
out=$(hsctl --json quests reload 2>&1)
zone_servers=$(hsctl --json status 2>/dev/null | jq '.zones | length')
if echo "$out" | jq -e --argjson n "${zone_servers:-0}" '.zones == "*" and .sent == $n' >/dev/null 2>&1; then
	pass "quests reload (all): sent to $zone_servers zone servers"
else
	fail "quests reload (all): $out (zone servers: $zone_servers)"
fi
sleep $(( $(echo "$zone_ports" | wc -w) / 10 + 4 )) # world staggers a global reload, 10 zones a second
counts_after=$(reload_counts)
if [ -z "$zone_ports" ]; then
	fail "no running zone to check the reload against"
elif ! echo "$counts_after" | awk '$2 > 0 { found = 1 } END { exit !found }'; then
	echo "SKIP the zone logs show no \"Reloading [Quest]\" lines (info logging to file off?): check by hand"
else
	missed=$(printf '%s\n%s\n' "$counts_before" "$counts_after" |
		awk 'seen[$1]++ { if ($2 <= before[$1]) print $1; next } { before[$1] = $2 }')
	if [ -z "$missed" ]; then
		pass "every running zone reloaded after the named reload ($(echo "$zone_ports" | wc -w) zone servers)"
	else
		fail "zone servers on ports $(echo $missed) did not reload: a named reload narrowed the global one"
	fi
fi

# 7. back, through an in-game apply, audited by world as the GM
sql <"$feed_smoke/restore.sql" || fail "restore.sql"
play feed_restore "$feed_smoke/feed_restore.quest" "$host" "$user" "$passwd" "$char"
row=$(last_audit content.apply)
if echo "$row" | jq -e --arg c "$char" '.source == "world" and (.admin_name | ascii_downcase | contains("(" + ($c | ascii_downcase) + ")")) and
	(.role | startswith("status "))' >/dev/null 2>&1; then
	pass "audit: the GM's #content apply, source world, $(echo "$row" | jq -r '.admin_name')"
else
	fail "audit row of the GM's apply: $row"
fi

exit $failed
