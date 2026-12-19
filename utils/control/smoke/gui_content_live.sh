#!/usr/bin/env bash
# hs-control slice M8 live check: a content edit made through the GUI's API path (the requests the Content, Row and
# Change set pages send, with the GUI's Origin header), reviewed, published and seen in game; a conflict resolved the
# way the change set page does it ("take theirs, reapply mine": a rebase put). Then everything reverted.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/gui_content_live.sh HOST[:PORT] USER PASS CHAR
#
# Settings: m3_env.sh and m4b_env.sh (HSC_URL, M4B_ZONE: the zone, default qeynos2). Run auth.sh once first (the
# owner); the content developer is made on the first run. CHAR is any character (spell names come from the feed).
# Needs no SQL. Spell 3's name and cast_on_you are changed and put back. Takes about 2 minutes.
# Checks:
#   1. the Content page's reads: content/tables (spells_new editable, its columns carry unsigned and utf8),
#      content/spells_new?q=3, the row of spell 3 with a 64-digit base_hash;
#   2. the Row page's save as the developer: a new change set, a partial put of the name only with the row's
#      base_hash (200); a put with a stale base_hash is 409 conflict; GET changesets/{id} shows the row's before and
#      after; the developer's publish is a submit (202);
#   3. a conflict: the owner publishes O (spell 3's cast_on_you) directly; the developer's set, rejected by the owner
#      to be reworked, validates 409 with the row in validation.conflicts; a rebase put without base_hash is 400; a
#      partial rebase put (name only) keeps O's cast_on_you (the rest is filled from the row now); the
#      change set page's rebase put (rebase: true, the row as it is now with the name reapplied) is 200 and the set
#      validates; the put kept O's cast_on_you;
#   4. the developer submits again; the owner approves and publishes it (approve, then publish: the GUI's "Approve and
#      publish"); live;
#   5. gui_content_live.quest: spell 3 is "GUI Test Spell" in game (marker 2);
#   6. both reverted (POST changesets/{id}/revert, publish), live; the probe sees the old name; the row is as at the
#      start.
set -u
[ $# -eq 4 ] || { sed -n '7,11p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4
new_name="GUI Test Spell"

published=()
gui_cleanup() {
	local i id r
	for ((i = ${#published[@]} - 1; i >= 0; i--)); do
		id=${published[$i]}
		r=$(hsctl --json cs revert "$id" 2>/dev/null | cs_id)
		if [ -n "$r" ] && hsctl cs publish "$r" </dev/null >/dev/null 2>&1; then
			echo "clean-up: change set $id reverted by $r"
		else
			echo "clean-up: change set $id NOT reverted: revert and publish it by hand"
		fi
	done
	m3_cleanup
}
trap gui_cleanup EXIT

# gui AS METHOD PATH [JSON]: a request as the GUI makes it (bearer token, its Origin); sets $status and $body
gui() {
	local who=$1
	shift
	local t=$token
	[ "$who" = dev ] && t=$dev_token
	api "$1" "$2" "${3:-}" -H "Authorization: Bearer $t" -H "Origin: $url" -H 'Accept: application/json'
}
key3=$(jq -rn '{id:"3"} | tojson | @uri')

# 1. the Content page
gui owner GET content/tables
[ "$status" = 200 ] && [ "$(j '.tables[] | select(.name == "spells_new") | .editable')" = true ] &&
	pass "content/tables: spells_new is editable" || { fail "content/tables: $status $(head -c 300 <<<"$body")"; exit 1; }
[ "$(j '[.tables[] | select(.name == "spells_new") | .columns[] | select(.name == "id") | has("unsigned") and has("utf8")] | .[0]')" = true ] &&
	pass "content/tables: columns carry unsigned and utf8 (the row form's checks)" || fail "content/tables: no unsigned/utf8 on spells_new.id"
gui owner GET "content/spells_new?q=3"
[ "$status" = 200 ] && [ "$(j '[.items[] | select(.key.id == "3")] | length')" = 1 ] &&
	pass "content/spells_new?q=3 finds spell 3" || fail "search: $status $(head -c 300 <<<"$body")"
gui owner GET "content/spells_new/row?key=$key3"
old_name=$(j .row.name) old_cast=$(j .row.cast_on_you) base=$(j .base_hash)
[ "$status" = 200 ] && [[ $base =~ ^[0-9a-f]{64}$ ]] && pass "the row of spell 3 ('$old_name') with its base_hash" ||
	{ fail "row: $status $(head -c 300 <<<"$body")"; exit 1; }
[ "$old_name" != "$new_name" ] || { fail "spell 3 is named '$new_name' already (an earlier run?): put it back first"; exit 1; }

quest="$work/gui_content_live.quest"
sed -e "s/@ZONE@/$zone/g" -e "s/@OLD@/$old_name/g" "$smoke_dir/gui_content_live.quest" >"$quest"
start_probe gui_content_live "$quest" "$host" "$user" "$passwd" "$char"
wait_marker gui_content_live "QUEST PASS \[[0-9]*\]: spell 3 is \"$old_name\"" 90 &&
	pass "the probe sees spell 3 as '$old_name'" || fail "gui_content_live: marker 1 never passed"

# 2. the Row page's save, as the developer
gui dev POST changesets '{"title":"edit spells_new id=3","description":"edited in the GUI"}'
S=$(j '.id // empty')
[ "$status" = 201 ] && [ -n "$S" ] && pass "a new draft ($S) for the developer" || { fail "new draft: $status $body"; exit 1; }
gui dev PUT "changesets/$S/rows" "$(jq -nc --arg n "$new_name" --arg b "$base" \
	'{table:"spells_new",key:{id:"3"},op:"update",row:{name:$n},partial:true,base_hash:$b}')"
[ "$status" = 200 ] && pass "the row form's partial put (name only, with base_hash)" || fail "put: $status $body"
gui dev PUT "changesets/$S/rows" "$(jq -nc --arg n "$new_name" --arg b "$(printf 'ab%.0s' {1..32})" \
	'{table:"spells_new",key:{id:"3"},op:"update",row:{name:$n},partial:true,base_hash:$b}')"
[ "$status" = 409 ] && [ "$(j .error.code)" = conflict ] && pass "a put with a stale base_hash is 409 conflict" ||
	fail "stale put: $status $body"
gui dev GET "changesets/$S"
[ "$(j '.rows[0].before.name')" = "$old_name" ] && [ "$(j '.rows[0].after.name')" = "$new_name" ] &&
	pass "the change set page's diff: name '$old_name' -> '$new_name'" || fail "changeset rows: $(jq -c '.rows' <<<"$body")"
gui dev POST "changesets/$S/publish" '{"reset_quest_timers":false}'
[ "$status" = 202 ] && [ "$(j .state)" = submitted ] && pass "the developer's publish is a submit (202)" || fail "dev publish: $status $body"

# 3. a conflict: the owner changes another column of the row directly
gui owner POST changesets '{"title":"M8 owner edit","description":"gui_content_live.sh"}'
O=$(j '.id // empty')
gui owner GET "content/spells_new/row?key=$key3"
gui owner PUT "changesets/$O/rows" "$(jq -nc --arg b "$(j .base_hash)" '{table:"spells_new",key:{id:"3"},op:"update",row:{cast_on_you:"GUI test: cast on you."},partial:true,base_hash:$b}')"
gui owner POST "changesets/$O/publish" '{}'
if [ "$status" = 200 ] && [ "$(j .state)" = published ]; then
	published+=("$O")
	pass "the owner published O ($O) directly: cast_on_you changed under the developer's draft"
else
	fail "owner publish of O: $status $body"
	exit 1
fi
gui owner POST "changesets/$S/reject" '{"note":"rebase it on O, please"}'
[ "$status" = 200 ] && [ "$(j .state)" = rejected ] && pass "the owner rejects S for rework" || fail "reject: $status $body"
gui dev POST "changesets/$S/validate" '{}'
[ "$status" = 409 ] && [ "$(j '[.error.details.conflicts[]? | select(.table == "spells_new" and .key.id == "3")] | length')" = 1 ] &&
	pass "S validates 409 with spell 3 in validation.conflicts" || fail "validate S: $status $(head -c 400 <<<"$body")"
gui dev PUT "changesets/$S/rows" "$(jq -nc --arg n "$new_name" '{table:"spells_new",key:{id:"3"},op:"update",row:{name:$n},partial:true,rebase:true}')"
[ "$status" = 400 ] && pass "a rebase put without base_hash is 400" || fail "rebase without base: $status $body"
# the change set page: compare with the row now, take theirs, reapply mine (rowdiff.ts rebaseRow and rebasePut)
gui dev GET "content/spells_new/row?key=$key3"
theirs_hash=$(j .base_hash)
theirs=$(jq -c .row <<<"$body")
# a partial rebase put (the name only) fills the rest from the row now, not from the draft's old copy: O's
# cast_on_you is kept (hsctl or any client may send one; the GUI sends the whole merged row below)
gui dev PUT "changesets/$S/rows" "$(jq -nc --arg n "$new_name" --arg b "$theirs_hash" \
	'{table:"spells_new",key:{id:"3"},op:"update",row:{name:$n},partial:true,rebase:true,base_hash:$b}')"
[ "$status" = 200 ] && pass "a partial rebase put (name only)" || fail "partial rebase put: $status $(head -c 300 <<<"$body")"
gui dev GET "changesets/$S"
[ "$(j '.rows[0].after.cast_on_you')" = "GUI test: cast on you." ] && [ "$(j '.rows[0].after.name')" = "$new_name" ] &&
	pass "the partial rebase kept O's cast_on_you (filled from the row now)" ||
	fail "partial rebase: $(jq -c '.rows[0].after | {name, cast_on_you}' <<<"$body")"
gui dev GET "changesets/$S"
merged=$(jq -c --argjson t "$theirs" '.rows[0] as $r | $r.after | with_entries(. as $e |
	if ($e.value == $r.before[$e.key]) and ($t | has($e.key)) then .value = $t[$e.key] else . end)' <<<"$body")
gui dev PUT "changesets/$S/rows" "$(jq -nc --argjson row "$merged" --arg b "$theirs_hash" \
	'{table:"spells_new",key:{id:"3"},op:"update",row:$row,partial:true,rebase:true,base_hash:$b}')"
[ "$status" = 200 ] && pass "the rebase put (take theirs, reapply mine)" || fail "rebase put: $status $(head -c 300 <<<"$body")"
gui dev POST "changesets/$S/validate" '{}'
[ "$status" = 200 ] && [ "$(j .ok)" = true ] && pass "S validates after the rebase" || fail "validate after rebase: $status $(head -c 400 <<<"$body")"
gui dev GET "changesets/$S"
[ "$(j '.rows[0].after.cast_on_you')" = "GUI test: cast on you." ] && [ "$(j '.rows[0].after.name')" = "$new_name" ] &&
	[ "$(j '.rows[0].before.cast_on_you')" = "GUI test: cast on you." ] &&
	pass "the rebased row keeps O's cast_on_you and the developer's name; its base is O's row" ||
	fail "rebased row: $(jq -c '.rows[0] | {before: {name: .before.name, cast_on_you: .before.cast_on_you}, after: {name: .after.name, cast_on_you: .after.cast_on_you}}' <<<"$body")"

# 4. submitted again, approved and published
gui dev POST "changesets/$S/publish" '{}'
[ "$status" = 202 ] && pass "the developer submits S again" || fail "resubmit: $status $body"
gui owner POST "changesets/$S/approve" '{"note":""}'
[ "$status" = 200 ] && [ "$(j .state)" = approved ] && pass "the owner approves S" || fail "approve: $status $body"
gui owner POST "changesets/$S/publish" '{"reset_quest_timers":false}'
if [ "$status" = 200 ] && [ "$(j .state)" = published ]; then
	published+=("$S")
	pass "the owner publishes S (content version $(j .version))"
else
	fail "publish S: $status $body"
fi
wait_live "$O" "$S" && pass "O and S live" || fail "not live: O $(cs_field "$O" live_state), S $(cs_field "$S" live_state)"

# 5. in game
wait_marker gui_content_live "QUEST PASS \[[0-9]*\]: spell 3 is \"$new_name\"" 120 &&
	pass "the probe sees spell 3 as '$new_name'" || fail "gui_content_live: marker 2 never passed"

# 6. reverts, newest first
for id in "$S" "$O"; do
	gui owner POST "changesets/$id/revert" '{}'
	r=$(j '.id // empty')
	gui owner POST "changesets/$r/publish" '{}'
	if [ "$status" = 200 ]; then
		wait_live "$r" && pass "revert $r of $id published and live" || fail "revert $r of $id not live"
	else
		fail "revert of $id: $status $body"
	fi
done
published=()
finish_probe gui_content_live
gui owner GET "content/spells_new/row?key=$key3"
[ "$(j .row.name)" = "$old_name" ] && [ "$(j .row.cast_on_you)" = "$old_cast" ] && pass "spell 3 is as at the start" ||
	fail "spell 3 now: $(jq -c '.row | {name, cast_on_you}' <<<"$body")"

[ "$failed" = 0 ] && echo "gui_content_live.sh: all checks passed" || echo "gui_content_live.sh: some checks FAILED"
exit "$failed"
