#!/bin/sh
# A journal ahead of world, live: content-registry.md slice R3a's live step 5, which waited for a publish through
# hs-control (docs/server/management.md slice 3). `hs-control content:publish` journals the direct edits as one
# hs-control publish (RunApply kind publish, in hs-control's own transaction, under the publish lock, with its audit
# row) and does not tell world (M4a's content.published will). World keeps serving the old version until a GM's
# #content apply, which has nothing new of its own and serves the journal's version.
#
#   MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>' PLAYPROBE=<playprobe> \
#     EQ_GAME_DIR=<dir> utils/control/smoke/journal_ahead.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh. GMCHAR has status 255.
# Checks:
#   1. edit.sql, then `hs-control content:publish --note journal_ahead` in the server container: "Content applied:
#      version N";
#   2. world was not told: hsctl status still says the version before;
#   3. the publish's audit row: content.publish, source cli-local, content_version N;
#   4. journal_ahead.quest: the GM's #content apply answers "Content unchanged since the journal's version N", and
#      the client gets the published spell, zone name and base data without zoning; then the GM's `#reload quest`;
#   5. hsctl status: version N; world's quests.reload audit row of the GM's reload (source world, the GM's account
#      and character, the zone);
#   6. restore.sql and feed_restore.quest put the content back;
#   7. the same through hs-control: edit.sql, content:publish (version M), then `hsctl content apply` answers
#      "Content unchanged since the journal's version M" and leaves exactly one content.apply row, written by
#      hs-control (source cli, the owner, content_version M; world wrote no version); restore.sql and
#      feed_restore.quest again.
set -u
[ $# -eq 4 ] || { sed -n '8,11p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m3_env.sh"
host=$1 user=$2 passwd=$3 char=$4

before=$(served_version)
[ -n "$before" ] || { fail "world does not answer through hs-control"; exit 1; }

# 1. the publish
sql <"$feed_smoke/edit.sql" || { fail "edit.sql"; exit 1; }
out=$(docker exec "$container" /server/bin/hs-control content:publish --note journal_ahead 2>&1)
published=$(echo "$out" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p' | head -1)
if [ -n "$published" ] && [ "$published" -gt "$before" ]; then
	pass "hs-control content:publish: version $published (world served $before)"
else
	fail "hs-control content:publish: $out"
	sql <"$feed_smoke/restore.sql"
	exit 1
fi

# 2. world was not told
now=$(served_version)
if [ "$now" = "$before" ]; then pass "world still serves version $before"; else fail "world serves $now after the publish"; fi

# 3. the audit row
row=$(last_audit content.publish)
if echo "$row" | jq -e --arg v "$published" '.source == "cli-local" and .result == "ok" and
	(.content_version | tostring) == $v and (.admin_name | startswith("content:publish"))' >/dev/null 2>&1; then
	pass "audit: content.publish, version $published, by $(echo "$row" | jq -r '.admin_name')"
else
	fail "audit row of the publish: $row"
fi

# 4. the GM's apply serves it
play journal_ahead "$smoke_dir/journal_ahead.quest" "$host" "$user" "$passwd" "$char"

# 5. world serves the journal's version
now=$(served_version)
if [ "$now" = "$published" ]; then pass "world serves version $published"; else fail "world serves $now, not $published"; fi

row=$(last_audit quests.reload)
if echo "$row" | jq -e --arg c "$char" '.source == "world" and .result == "ok" and .target_type == "zones" and
	(.admin_name | ascii_downcase | contains("(" + ($c | ascii_downcase) + ")")) and (.role | startswith("status "))' \
	>/dev/null 2>&1; then
	pass "audit: the GM's #reload quest, $(echo "$row" | jq -r '.admin_name'), zones $(echo "$row" | jq -r '.target_key')"
else
	fail "audit row of the GM's #reload quest: $row"
fi

# 6. back
sql <"$feed_smoke/restore.sql" || fail "restore.sql"
play feed_restore "$feed_smoke/feed_restore.quest" "$host" "$user" "$passwd" "$char"

# 7. the journal ahead again, caught up through hs-control
before=$(served_version)
sql <"$feed_smoke/edit.sql" || { fail "edit.sql (round 2)"; exit 1; }
out=$(docker exec "$container" /server/bin/hs-control content:publish --note journal_ahead_hsctl 2>&1)
published=$(echo "$out" | sed -n 's/^Content applied: version \([0-9]*\).*/\1/p' | head -1)
if [ -n "$published" ] && [ -n "$before" ] && [ "$published" -gt "$before" ]; then
	pass "hs-control content:publish (round 2): version $published (world served $before)"
	rows_before=$(hsctl --json audit --action content.apply --since 10m --limit 100 2>/dev/null | jq '.items | length')
	out=$(hsctl content apply -m journal_ahead_hsctl 2>&1)
	case $out in
	"Content unchanged since the journal's version $published"*) pass "hsctl content apply: $out" ;;
	*) fail "hsctl content apply with the journal ahead: $out" ;;
	esac
	sleep 2 # hs-control writes its row on a worker
	rows_after=$(hsctl --json audit --action content.apply --since 10m --limit 100 2>/dev/null | jq '.items | length')
	row=$(last_audit content.apply)
	if [ "$((rows_after - rows_before))" = 1 ] && echo "$row" | jq -e --arg o "$owner" --arg v "$published" \
		'.source == "cli" and .admin_name == $o and .result == "ok" and (.content_version | tostring) == $v and
		 (.message | startswith("Content unchanged since the journal"))' >/dev/null 2>&1; then
		pass "audit: one content.apply row by $owner (cli), written by hs-control, version $published"
	else
		fail "audit of the caught-up hsctl apply ($((rows_after - rows_before)) new rows): $row"
	fi
	now=$(served_version)
	if [ "$now" = "$published" ]; then pass "world serves version $published"; else fail "world serves $now, not $published"; fi
else
	fail "hs-control content:publish (round 2): $out"
fi
sql <"$feed_smoke/restore.sql" || fail "restore.sql"
play feed_restore "$feed_smoke/feed_restore.quest" "$host" "$user" "$passwd" "$char"

exit $failed
