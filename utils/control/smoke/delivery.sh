#!/usr/bin/env bash
# hs-control slice M4b live checks, review and delivery (docs/server/management.md slice 4b, step4-plan.md
# section 5): a content developer submits, an admin or owner approves and publishes; a rejected set is not
# published; published sets wait in hs_change_sets (live_state pending) while world cannot be told, and go out
# merged, as one content.published, once it can.
#
#   MARIADB='...' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/delivery.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh and m4b_env.sh. Run auth.sh once first (the owner); the content developer is made on the first
# run. Holding delivery edits control.debug_hold_delivery in /server/hailstorm.json (put back at the end, also on an
# early exit) and restarts hs-control twice. DELIVERY_KILL_WORLD=1 also checks the other way a set waits: hs-control
# held off, world stopped (pkill -x world; the container's loop starts it again) between the publish and the
# release. Takes about 4 minutes.
# Checks:
#   1. world connected; v1 of the probe script published (change set A) and live; delivery_warm.quest loads it in
#      the zone (a zone that has not loaded a script reads its body from quest_scripts, delivered or not);
#   2. delivery held (set_hold true, hs-control restarted); the owner publishes v2 (P), live_state stays pending;
#   3. the developer cannot put a script (403); edit.sql, then the developer's empty change set R (it carries the
#      direct edits): `cs publish R` by the developer is a submit (202, state submitted), the developer cannot
#      approve it (403), the owner approves it with a note and publishes it (`cs approve R -m ... --publish`):
#      published, pending; the approval recorded the direct edits it covers (approved_direct_edits, and
#      validation.direct_edit_keys lists edit.sql's rows);
#   4. a rejected one: the developer's S submitted, the owner rejects it with a note (state rejected, review_note
#      kept), the owner cannot publish it (403), the developer abandons it;
#   5. world still serves the version from before P; delivery.quest sees the old spell name and "Control test one";
#   6. at its marker: the hold released, hs-control restarted; P and R go live together; the probe gets the spell
#      and zone names and "Control test two" without zoning;
#   7. audit: changeset.submit (developer), changeset.approve and changeset.publish of R (owner, the message names
#      the approver), changeset.reject of S;
#   8. approval covers the direct edits it saw: the developer's empty W submitted and approved with no direct edits
#      waiting, then restore.sql run: the owner's publish of W is refused (409, W failed), the developer abandons it;
#   9. clean up: restore.sql published through the owner's empty change set, the probe script removed
#      (`quests rm`), live.
set -u
[ $# -eq 4 ] || { sed -n '7,13p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4
held=0
delivery_cleanup() {
	if [ "$held" = 1 ]; then
		restore_hold
		restart_control >/dev/null
	fi
	m3_cleanup
}
trap delivery_cleanup EXIT

# 1. the link, v1
status=$(hsctl --json status 2>&1)
[ "$(echo "$status" | jq -r '.world.connected' 2>/dev/null)" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
if hsctl quests cat "$probe_path" >/dev/null 2>&1; then
	fail "$probe_path is already stored (an earlier run?): remove it with hsctl quests rm $probe_path"
	exit 1
fi
put_file v1.lua "$(script_body "Control test one")"
put_file v2.lua "$(script_body "Control test two")"
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v1.lua -m "delivery v1" 2>&1)
A=$(echo "$out" | cs_id)
[ -n "$A" ] && wait_live "$A" && pass "v1 published and live: change set $A" || { fail "v1: $out"; exit 1; }
# the zone loads v1 now: a zone reads a script's body when it first loads it, so one that has not would read v2 from
# quest_scripts as soon as P is published, delivered or not
play delivery_warm "$(quest_file delivery_warm.quest)" "$host" "$user" "$passwd" "$char"

# 2. hold delivery, publish v2
held=1
set_hold true && restart_control && pass "delivery held (hs-control restarted, world connected)" ||
	{ fail "holding delivery"; exit 1; }
before=$(served_version)
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v2.lua -m "delivery v2" 2>&1)
P=$(echo "$out" | cs_id)
[ -n "$P" ] && pass "v2 published: change set $P, version $(echo "$out" | jq -r .version)" || fail "v2: $out"

# 3. the review route
out=$(hsctl_dev quests put "$probe_path" /tmp/m4b_v2.lua -m "dev script" 2>&1)
[[ $out == *"403"* ]] && pass "the developer cannot draft a script (403)" || fail "developer put: $out"
dev_cs=$(echo "$out" | sed -n 's/^Change set \([0-9]*\) is left.*/\1/p')
[ -n "$dev_cs" ] && hsctl_dev cs abandon "$dev_cs" >/dev/null 2>&1
sql <"$feed_smoke/edit.sql" || { fail "edit.sql"; exit 1; }
R=$(hsctl_dev --json cs new "M4b feed edit (developer)" -d "edit.sql's rows" 2>&1 | cs_id)
out=$(hsctl_dev cs publish "$R" 2>&1)
[[ $? == 0 && $out == *"submitted for review"* ]] && [ "$(cs_field "$R" state)" = submitted ] &&
	pass "the developer's publish of $R is a submit (202)" || fail "developer publish of $R: $out"
out=$(hsctl_dev cs approve "$R" 2>&1)
[[ $out == *"403"* ]] && pass "the developer cannot approve $R (403)" || fail "developer approve: $out"
out=$(hsctl cs approve "$R" -m "M4b smoke: looks right" --publish 2>&1)
[ "$(cs_field "$R" state)" = published ] && [ "$(cs_field "$R" reviewed_by)" = "$owner" ] &&
	pass "the owner approved and published $R" || fail "owner approve --publish of $R: $out"
r_show=$(hsctl --json cs show "$R" 2>/dev/null)
echo "$r_show" | jq -e '(.approved_direct_edits | type) == "string" and (.validation.direct_edit_keys | length) > 0' \
	>/dev/null 2>&1 && pass "the approval of $R recorded the direct edits it covers" ||
	fail "approval record of $R: $(echo "$r_show" | jq -c '{approved_direct_edits, validation}')"

# 4. a rejected one
S=$(hsctl_dev --json cs new "M4b rejected (developer)" 2>&1 | cs_id)
hsctl_dev cs submit "$S" >/dev/null 2>&1
out=$(hsctl cs reject "$S" -m "M4b smoke: not now" 2>&1)
[ "$(cs_field "$S" state)" = rejected ] && [ "$(cs_field "$S" review_note)" = "M4b smoke: not now" ] &&
	pass "the owner rejected $S with a note" || fail "reject of $S: $out"
out=$(hsctl cs publish "$S" 2>&1)
[[ $out == *"403"* ]] && pass "the owner cannot publish the rejected $S (403)" || fail "owner publish of rejected $S: $out"
hsctl_dev cs abandon "$S" >/dev/null 2>&1
[ "$(cs_field "$S" state)" = abandoned ] && pass "the developer abandoned $S" || fail "abandon of $S: $(cs_field "$S" state)"

# 5. nothing delivered yet
sleep 3
[ "$(cs_field "$P" live_state)" = pending ] && [ "$(cs_field "$R" live_state)" = pending ] &&
	pass "$P and $R wait (live_state pending)" || fail "not pending: $P=$(cs_field "$P" live_state) $R=$(cs_field "$R" live_state)"
[ "$(served_version)" = "$before" ] && pass "world still serves version $before" || fail "world serves $(served_version)"
if [ "${DELIVERY_KILL_WORLD:-}" = 1 ]; then
	docker exec "$container" pkill -x world
	sleep 5
	end=$(($(date +%s) + 120))
	until [ "$(hsctl --json status 2>/dev/null | jq -r '.world.connected')" = true ] || [ "$(date +%s)" -ge "$end" ]; do
		sleep 2
	done
	[ "$(cs_field "$P" live_state)" = pending ] && pass "world restarted, $P still pending (held)" ||
		fail "after the world restart: $P=$(cs_field "$P" live_state)"
fi

# 6. release while the probe watches
start_probe delivery "$(quest_file delivery.quest)" "$host" "$user" "$passwd" "$char"
if wait_marker delivery 'QUEST PASS \[[0-9]*\]: chat "Control test one"' 180; then
	restore_hold && held=0
	restart_control && pass "hold released, hs-control restarted" || fail "hs-control did not come back"
	wait_live "$P" "$R" && pass "$P and $R live after world's hello" ||
		fail "not live: $P=$(cs_field "$P" live_state) $R=$(cs_field "$R" live_state)"
	[ "$(served_version)" = "$(cs_field "$R" content_version)" ] &&
		pass "world serves $R's version $(cs_field "$R" content_version)" || fail "world serves $(served_version)"
else
	fail "delivery: the marker check never passed"
fi
finish_probe delivery

# 7. audit
sleep 1
for check in "changeset.submit $R $dev" "changeset.approve $R $owner" "changeset.publish $R $owner" \
	"changeset.reject $S $owner"; do
	set -- $check
	rows=$(hsctl --json audit --action "$1" --since 15m --limit 20 2>/dev/null)
	if echo "$rows" | jq -e --argjson id "$2" --arg who "$3" \
		'[.items[] | select(.changeset_id == $id and .admin_name == $who)] | length >= 1' >/dev/null 2>&1; then
		pass "audit: $1 of $2 by $3"
	else
		fail "audit: no $1 of $2 by $3"
	fi
done
rows=$(hsctl --json audit --action changeset.publish --since 15m --limit 20 2>/dev/null)
echo "$rows" | jq -e --argjson id "$R" --arg o "$owner" \
	'[.items[] | select(.changeset_id == $id and (.message // "" | contains("approved by \($o)")))] | length == 1' \
	>/dev/null 2>&1 && pass "the publish row of $R names its approver" ||
	fail "publish row of $R: $(echo "$rows" | jq -c --argjson id "$R" '[.items[] | select(.changeset_id == $id)]')"

# 8. an approval covers the direct edits it saw
W=$(hsctl_dev --json cs new "M4b approved, then edited (developer)" 2>&1 | cs_id)
hsctl_dev cs submit "$W" >/dev/null 2>&1
out=$(hsctl cs approve "$W" -m "M4b smoke: nothing outside change sets" 2>&1)
[ "$(cs_field "$W" state)" = approved ] && pass "the owner approved $W" || fail "approve of $W: $out"
sql <"$feed_smoke/restore.sql" || fail "restore.sql"
out=$(hsctl cs publish "$W" 2>&1)
[[ $out == *"409 conflict"* && $out == *"differ from what was approved"* ]] && [ "$(cs_field "$W" state)" = failed ] &&
	pass "direct edits made after the approval refuse $W's publish (409, failed)" || fail "publish of $W: $out"
hsctl_dev cs abandon "$W" >/dev/null 2>&1

# 9. back
T=$(hsctl --json cs new "M4b restore" 2>&1 | cs_id)
hsctl cs publish "$T" >/dev/null 2>&1
out=$(hsctl --json quests rm "$probe_path" -m "delivery clean-up" 2>&1)
U=$(echo "$out" | cs_id)
wait_live "$T" "$U" && ! hsctl quests cat "$probe_path" >/dev/null 2>&1 &&
	pass "clean-up: restore.sql published ($T), $probe_path removed ($U)" || fail "clean-up: $T $U $out"

exit $failed
