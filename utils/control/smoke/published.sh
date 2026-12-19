#!/bin/sh
# hs-control slice M4a live checks (docs/server/management.md slice 4a): a publish through hs-control reaching
# the client and every zone. `hs-control content:publish` journals the direct edits (world is not told), then
# `hsctl content published` (POST content/published, the content.published op) makes world adopt the journal, send
# ServerOP_HsContentInvalidate to every zone server and tell the GMs one line.
#
#   MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>' PLAYPROBE=<playprobe> \
#     EQ_GAME_DIR=<dir> utils/control/smoke/published.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh. GMCHAR has status 255. Optional: M4A_NPC_TYPE, an NPC type id spawned in the probe's zone
# (its cached entry is retired; checked in that zone's log), M4A_SPAWN_GROUP, a spawn group id of that zone (re-read),
# M4A_ZONE the probe's zone short name (default qeynos2), M4A_REPOP=1 to repop M4A_ZONE with the publish (--repop; the
# zone repops last, after its reloads). Takes about 3 minutes.
# Checks:
#   1. hsctl status: world connected, the content version current;
#   2. edit.sql, then `hs-control content:publish --note m4a_published`: version N; world still serves the old one;
#   3. published.quest: the old values; at its marker `hsctl content published --version N --reload Loot --reload
#      Merchants --quests --summary "M4a smoke publish"` (plus the optional ids) answers version N, sent to every zone
#      server; the client gets the published spell, zone name and base data without zoning, and the GM line;
#   4. the probe saw no per-type "<type> reloaded for <zone>." GM line after its marker (the zones' reloads are not
#      announced: world sends one line per publish); every running zone server's log (/server/logs/zone in the
#      container) shows a new "Content invalidation ran for" line naming version N (SKIP when the logs show none);
#      with M4A_NPC_TYPE / M4A_SPAWN_GROUP, M4A_ZONE's log says it retired 1 NPC type / re-read 1 spawn group
#      (and none dropped or kept on a failed read); with M4A_REPOP=1, the reply counts M4A_ZONE repopped and its
#      line ends "repopped";
#   5. hsctl status: version N, moved by control; the audit row content.published by the owner (cli), version N;
#   6. the same request again (a re-send) is harmless: ok, "Content version N is already served"; a version above
#      the journal's is not live (exit 1, 422 not_live); a reload type that is not content (Rules) is refused (exit
#      1, 400 invalid);
#   7. restore.sql, content:publish and content published put the content back; published_restore.quest: the
#      client shows the original values, and an in-game #content apply has nothing to do.
set -u
[ $# -eq 4 ] || { sed -n '7,13p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m3_env.sh"
host=$1 user=$2 passwd=$3 char=$4
zone_name=${M4A_ZONE:-qeynos2}

# 1. the link
status=$(hsctl --json status 2>&1)
if [ "$(echo "$status" | jq -r '.world.connected' 2>/dev/null)" = true ] &&
	[ "$(echo "$status" | jq -r '.feed.current' 2>/dev/null)" = true ]; then
	pass "world connected, content version $(echo "$status" | jq -r '.feed.version')"
else
	fail "world not connected to hs-control: $status"
	exit 1
fi
zone_servers=$(echo "$status" | jq '.zones | length')
zone_ports=$(echo "$status" | jq -r '.zones[] | select(.short_name != "" and .booting == false) | .port')
zone_port=$(echo "$status" | jq -r --arg z "$zone_name" '[.zones[] | select(.short_name == $z) | .port][0] // empty')

# "PORT COUNT" for each running zone server: lines of its newest log matching REGEX
log_counts() {
	docker exec "$container" sh -c 'for p in '"$(echo $zone_ports)"'; do
		f=$(ls -t /server/logs/zone/*_port_${p}_*.log 2>/dev/null | head -1); n=0
		[ -n "$f" ] && n=$(grep -c -- "'"$1"'" "$f")
		echo "$p $n"
	done'
}
# the newest line of PORT's log matching REGEX
log_last() {
	docker exec "$container" sh -c 'f=$(ls -t /server/logs/zone/*_port_'"$1"'_*.log 2>/dev/null | head -1);
		[ -n "$f" ] && grep -- "'"$2"'" "$f" | tail -1'
}

# 2. the publish, world not told
before=$(served_version)
sql <"$feed_smoke/edit.sql" || { fail "edit.sql"; exit 1; }
out=$(docker exec "$container" /server/bin/hs-control content:publish --note m4a_published 2>&1)
published=$(echo "$out" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p' | head -1)
if [ -n "$published" ] && [ -n "$before" ] && [ "$published" -gt "$before" ]; then
	pass "hs-control content:publish: version $published (world served $before)"
else
	fail "hs-control content:publish: $out"
	sql <"$feed_smoke/restore.sql"
	exit 1
fi
now=$(served_version)
if [ "$now" = "$before" ]; then pass "world still serves version $before"; else fail "world serves $now after the publish"; fi

# 3. content published, while the probe watches
inv_before=$(log_counts "Content invalidation ran for")
extra=
[ -n "${M4A_NPC_TYPE:-}" ] && extra="$extra --npc-type $M4A_NPC_TYPE"
[ -n "${M4A_SPAWN_GROUP:-}" ] && extra="$extra --spawn-group $M4A_SPAWN_GROUP"
[ "${M4A_REPOP:-}" = 1 ] && extra="$extra --repop $zone_name"
start_probe published "$smoke_dir/published.quest" "$host" "$user" "$passwd" "$char"
if wait_marker published 'QUEST PASS \[[0-9]*\]: chat "version"' 180; then
	# shellcheck disable=SC2086
	out=$(hsctl --json content published --version "$published" --reload Loot --reload Merchants --quests \
		--summary "M4a smoke publish" $extra 2>&1)
	if echo "$out" | jq -e --argjson v "$published" --argjson n "${zone_servers:-0}" \
		'.ok == true and .version == $v and .sent == $n' >/dev/null 2>&1; then
		pass "hsctl content published: version $published, invalidation sent to $zone_servers zone servers"
		if [ "${M4A_REPOP:-}" = 1 ]; then
			if echo "$out" | jq -e '.repopped >= 1 and (.not_running | length) == 0' >/dev/null 2>&1; then
				pass "$zone_name repopped with the publish ($(echo "$out" | jq -r '.repopped') zone servers)"
			else
				fail "repop of $zone_name: $(echo "$out" | jq -c '{repopped, not_running}' 2>/dev/null)"
			fi
		fi
	else
		fail "hsctl content published: $out (zone servers: $zone_servers)"
	fi
else
	fail "published: the marker check never passed"
fi
finish_probe published

# 4. no per-type GM line reached the probe (Zone::SendReloadMessage's "<type> reloaded for <zone>.", a GM emote
# through world, never in the zone log), then every zone ran it
announced=$(sed -n '/QUEST PASS \[[0-9]*\]: chat "version"/,$p' "$work/published.log" | grep -i '^  chat: .*reloaded for ')
if grep -q 'QUEST PASS \[[0-9]*\]: chat "version"' "$work/published.log" 2>/dev/null; then
	if [ -z "$announced" ]; then
		pass "no zone announced a reload of its own (one GM line per publish)"
	else
		fail "the probe got per-type reload lines: $(echo "$announced" | head -3 | tr '\n' '|')"
	fi
fi
sleep 2
inv_after=$(log_counts "Content invalidation ran for")
if [ -z "$zone_ports" ]; then
	fail "no running zone to check the invalidation against"
elif ! echo "$inv_after" | awk '$2 > 0 { found = 1 } END { exit !found }'; then
	echo "SKIP the zone logs show no \"Content invalidation ran for\" lines (info logging to file off?): check by hand"
else
	missed=$(printf '%s\n%s\n' "$inv_before" "$inv_after" |
		awk 'seen[$1]++ { if ($2 <= before[$1]) print $1; next } { before[$1] = $2 }')
	if [ -z "$missed" ]; then
		pass "every running zone ran the invalidation ($(echo "$zone_ports" | wc -w) zone servers)"
	else
		fail "zone servers on ports $(echo $missed) did not run the invalidation"
	fi
	if [ -n "$zone_port" ]; then
		line=$(log_last "$zone_port" "Content invalidation ran for")
		echo "  $zone_name: ${line#*Content invalidation}"
		case $line in *"version $published"*) pass "$zone_name ran version $published" ;; *) fail "$zone_name's invalidation line: $line" ;; esac
		if [ -n "${M4A_NPC_TYPE:-}" ]; then
			case $line in *"NPC types retired [1] of [1]"*) pass "$zone_name retired NPC type $M4A_NPC_TYPE" ;;
			*) fail "$zone_name did not retire NPC type $M4A_NPC_TYPE (is it spawned there?)" ;; esac
		fi
		if [ -n "${M4A_SPAWN_GROUP:-}" ]; then
			case $line in *"spawn groups re-read [1] of [1] (dropped [0], kept on a failed read [0])"*)
				pass "$zone_name re-read spawn group $M4A_SPAWN_GROUP" ;;
			*) fail "$zone_name did not re-read spawn group $M4A_SPAWN_GROUP (is it this zone's?)" ;; esac
		fi
		if [ "${M4A_REPOP:-}" = 1 ]; then
			case $line in *"; repopped"*) pass "$zone_name repopped after its reloads" ;;
			*) fail "$zone_name's invalidation did not repop: $line" ;; esac
		fi
	fi
fi

# 5. status and audit
status=$(hsctl --json status 2>&1)
if [ "$(echo "$status" | jq -r '.feed.version')" = "$published" ] && [ "$(echo "$status" | jq -r '.feed.last_by')" = control ]; then
	pass "status: version $published, moved by control"
else
	fail "status after content published: $(echo "$status" | jq -c '.feed')"
fi
sleep 1 # hs-control writes its row on a worker
row=$(last_audit content.published)
if echo "$row" | jq -e --arg o "$owner" --arg v "$published" '.source == "cli" and .admin_name == $o and
	.result == "ok" and (.content_version | tostring) == $v' >/dev/null 2>&1; then
	pass "audit: content.published by $owner (cli), version $published"
else
	fail "audit row of content published: $row"
fi

# 6. a re-send, a version not journaled, a reload type that is not content
out=$(hsctl --json content published --version "$published" --reload Loot --quests 2>&1)
if echo "$out" | jq -e --argjson v "$published" '.ok == true and .version == $v and (.message | startswith("Content version \($v) is already served"))' >/dev/null 2>&1; then
	pass "a re-send is harmless: $(echo "$out" | jq -r '.message')"
else
	fail "re-sent content published: $out"
fi
if out=$(hsctl content published --version $((published + 1000)) 2>&1); then
	fail "a version above the journal's was confirmed: $out"
else
	case $out in *"422 not_live"*) pass "a version above the journal's is not live (422)" ;; *) fail "version above the journal's: $out" ;; esac
fi
if out=$(hsctl content published --reload Rules 2>&1); then
	fail "reload type Rules was accepted: $out"
else
	case $out in *"400 invalid"*) pass "reload type Rules refused (400)" ;; *) fail "reload type Rules: $out" ;; esac
fi

# 7. back
sql <"$feed_smoke/restore.sql" || fail "restore.sql"
out=$(docker exec "$container" /server/bin/hs-control content:publish --note m4a_restore 2>&1)
restored=$(echo "$out" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p' | head -1)
if [ -n "$restored" ] && hsctl content published --version "$restored" --summary "M4a smoke restore" >/dev/null 2>&1; then
	pass "restore published: version $restored"
else
	fail "restore publish: $out"
fi
play published_restore "$smoke_dir/published_restore.quest" "$host" "$user" "$passwd" "$char"

exit $failed
