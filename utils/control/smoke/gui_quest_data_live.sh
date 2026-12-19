#!/usr/bin/env bash
# hs-control slice M9 live check: a quest conversation edited through the GUI's API path (the requests the Quest data
# pages send, with the GUI's Origin header), reviewed, published and seen in game with the probe (hail, then say the
# new topic), then reverted and seen as it was.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/gui_quest_data_live.sh HOST[:PORT] USER PASS CHAR
#
# Settings: m3_env.sh and m4b_env.sh (HSC_URL). M9_QUEST (default qeynos/Captain_Tillin), M9_NPC (default
# Captain_Tillin) and M9_ZONE (default qeynos): a quest data document that is published (an hs_quest row) and run by a
# published script (quest.data("M9_QUEST")), its NPC and zone. Run auth.sh once first (the owner); the content
# developer is made on the first run. Needs Node 22.18 or newer on the host (gui_quest_data_live.mjs runs the GUI's
# form model, hs-control/web/src/lib/questdoc.ts, with type stripping). Needs no SQL. Takes about 2 minutes.
# Checks:
#   1. the Quest data page's reads: quest-data?q=NPC lists the quest; quest-data/schema; content/hs_quest/row with a
#      64-digit base_hash; quest-data/check of the stored document: it is canonical, the same base_hash, and a script
#      runs it;
#   2. the editor's edit (gui_quest_data_live.mjs edit: the greeting's reply gets " (GUI M9) Ask me about the
#      {link:m9 topic}.", a new first say rule "m9 topic" answers "GUI M9 topic answer."): its check compiles with no
#      dead link the stored document did not already have;
#   3. the editor's save as the developer: a new change set; a put on a stale base_hash is 409; the put on the row's
#      base_hash is 200; GET changesets/{id} shows the document before and after; the developer's publish is a
#      submit (202); the owner approves and publishes it; live; content/hs_quest/row is the edited document;
#   4. gui_quest_data_live.quest: hail NPC shows "GUI M9", asking it "m9 topic" answers "GUI M9 topic answer";
#   5. reverted (POST changesets/{id}/revert, publish), live; the row is the document as at the start;
#      gui_quest_data_live_after.quest: the greeting is as it was.
set -u
[ $# -eq 4 ] || { sed -n '5,11p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4
qname=${M9_QUEST:-qeynos/Captain_Tillin}
npc=${M9_NPC:-Captain_Tillin}
qzone=${M9_ZONE:-qeynos}
helper="$smoke_dir/gui_quest_data_live.mjs"

command -v node >/dev/null || { echo "FAIL node is not installed on this host"; exit 1; }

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
qkey=$(jq -rn --arg n "$qname" '{name:$n} | tojson | @uri')
check_doc() { gui "$1" POST quest-data/check "$(jq -nc --rawfile d "$2" '{document:$d}')"; }

# 1. the Quest data page
gui owner GET "quest-data?q=$(jq -rn --arg n "$npc" '$n | @uri')"
[ "$status" = 200 ] && [ "$(jq -r --arg n "$qname" '[.items[] | select(.name == $n)] | length' <<<"$body")" = 1 ] &&
	pass "quest-data?q=$npc lists $qname" || { fail "quest-data: $status $(head -c 300 <<<"$body") (is $qname quest data?)"; exit 1; }
gui owner GET quest-data/schema
[ "$status" = 200 ] && [ "$(j '."$defs" | has("action.say")')" = true ] && pass "quest-data/schema (the editor's kinds)" ||
	fail "quest-data/schema: $status"
gui dev GET "content/hs_quest/row?key=$qkey"
base=$(j .base_hash)
[ "$status" = 200 ] && [[ $base =~ ^[0-9a-f]{64}$ ]] && pass "the hs_quest row of $qname with its base_hash" ||
	{ fail "content/hs_quest/row: $status $(head -c 300 <<<"$body")"; exit 1; }
jq -j .row.document <<<"$body" >"$work/old.json" # the document's bytes as stored
check_doc dev "$work/old.json"
[ "$status" = 200 ] && [ "$(j .ok)" = true ] && [ "$(j .base_hash)" = "$base" ] &&
	pass "the stored document checks (canonical, the row's base_hash)" || fail "check of the stored document: $status $(head -c 300 <<<"$body")"
old_dead=$(jq -c '[.warnings[] | select(test("dead link"))] | sort' <<<"$body") # dead links the stored document already has
[ "$(j '.scripts | length')" -gt 0 ] 2>/dev/null && pass "a script runs it: $(j '.scripts | join(", ")')" ||
	{ fail "no published script calls quest.data(\"$qname\"): nothing would run the edit"; exit 1; }
old_piece=$(node "$helper" plain <"$work/old.json") || { fail "the greeting: $old_piece"; exit 1; }
pass "the greeting's reply as it is: \"$old_piece\""

# 2. the editor's edit, checked as the editor checks it while you type
node "$helper" edit <"$work/old.json" >"$work/new.json" || { fail "the edit (an earlier run not reverted?)"; exit 1; }
check_doc dev "$work/new.json"
new_hash=$(j .base_hash)
[ "$status" = 200 ] && [ "$(j .ok)" = true ] && cmp -s <(jq -j .canonical <<<"$body") "$work/new.json" &&
	pass "the edited document compiles and is canonical as the GUI made it" ||
	fail "check of the edit: $status $(head -c 400 <<<"$body")"
# the edit adds no dead link (a stored document may already carry some, e.g. a converted quest's text links)
new_dead=$(jq -c --argjson old "$old_dead" '[.warnings[] | select(test("dead link"))] | sort | . - $old' <<<"$body")
[ "$new_dead" = "[]" ] && pass "no new dead link: the new rule answers [m9 topic]" ||
	fail "dead links the edit added: $new_dead"

# 3. the editor's save, as the developer; reviewed and published by the owner
gui dev POST changesets "$(jq -nc --arg n "$qname" '{title:("edit quest " + $n),description:"edited in the GUI"}')"
S=$(j '.id // empty')
[ "$status" = 201 ] && [ -n "$S" ] && pass "a new draft ($S) for the developer" || { fail "new draft: $status $body"; exit 1; }
put() { jq -nc --arg n "$qname" --rawfile d "$work/new.json" --arg b "$1" '{table:"hs_quest",key:{name:$n},op:"update",base_hash:$b,row:{document:$d}}'; }
gui dev PUT "changesets/$S/rows" "$(put "$(printf 'ef%.0s' {1..32})")"
[ "$status" = 409 ] && pass "a save on a stale base_hash is 409 (the editor's conflict view)" || fail "stale put: $status $body"
gui dev PUT "changesets/$S/rows" "$(put "$base")"
[ "$status" = 200 ] && pass "the save on the row's base_hash (200)" || { fail "put: $status $body"; exit 1; }
gui dev GET "changesets/$S"
cmp -s <(jq -j '.rows[0].before.document' <<<"$body") "$work/old.json" &&
	cmp -s <(jq -j '.rows[0].after.document' <<<"$body") "$work/new.json" &&
	pass "the change set page's diff: the document before and after" || fail "changeset rows: $(head -c 400 <<<"$body")"
gui dev POST "changesets/$S/publish" '{}'
[ "$status" = 202 ] && [ "$(j .state)" = submitted ] && pass "the developer's \"Save and submit for review\" is a submit (202)" ||
	fail "dev publish: $status $body"
gui owner POST "changesets/$S/approve" '{"note":""}'
[ "$status" = 200 ] && [ "$(j .state)" = approved ] && pass "the owner approves S" || fail "approve: $status $body"
gui owner POST "changesets/$S/publish" '{"reset_quest_timers":false}'
if [ "$status" = 200 ] && [ "$(j .state)" = published ]; then
	published+=("$S")
	pass "the owner publishes S (content version $(j .version))"
else
	fail "publish S: $status $body"
	exit 1
fi
wait_live "$S" && pass "S live" || fail "S not live: $(cs_field "$S" live_state)"
gui owner GET "content/hs_quest/row?key=$qkey"
[ "$(j .base_hash)" = "$new_hash" ] && pass "the hs_quest row is the edited document" || fail "the row after publish: $(j .base_hash), not $new_hash"

# 4. in game
sed -e "s/@ZONE@/$qzone/g" -e "s/@NPC@/$npc/g" "$smoke_dir/gui_quest_data_live.quest" >"$work/gui_quest_data_live.quest"
start_probe gui_quest_data_live "$work/gui_quest_data_live.quest" "$host" "$user" "$passwd" "$char"
finish_probe gui_quest_data_live
grep -q 'QUEST PASS \[[0-9]*\]: chat "GUI M9 topic answer"' "$work/gui_quest_data_live.log" &&
	pass "in game: the greeting shows the edit and the new topic answers" || fail "in game: $(grep -E 'QUEST (PASS|FAIL)' "$work/gui_quest_data_live.log" | tr '\n' ' ')"

# 5. reverted
gui owner POST "changesets/$S/revert" '{}'
R=$(j '.id // empty')
gui owner POST "changesets/$R/publish" '{}'
if [ -n "$R" ] && [ "$status" = 200 ]; then
	published=()
	wait_live "$R" && pass "revert $R of $S published and live" || fail "revert $R of $S not live"
else
	fail "revert of $S: $status $body"
fi
gui owner GET "content/hs_quest/row?key=$qkey"
[ "$(j .base_hash)" = "$base" ] && pass "the hs_quest row is as at the start" || fail "the row after the revert: $(j .base_hash), not $base"
old_sed=$(printf '%s' "$old_piece" | sed -e 's/[\/&]/\\&/g')
sed -e "s/@ZONE@/$qzone/g" -e "s/@NPC@/$npc/g" -e "s/@OLD@/$old_sed/g" "$smoke_dir/gui_quest_data_live_after.quest" >"$work/gui_quest_data_live_after.quest"
start_probe gui_quest_data_live_after "$work/gui_quest_data_live_after.quest" "$host" "$user" "$passwd" "$char"
finish_probe gui_quest_data_live_after

[ "$failed" = 0 ] && echo "gui_quest_data_live.sh: all checks passed" || echo "gui_quest_data_live.sh: some checks FAILED"
exit "$failed"
