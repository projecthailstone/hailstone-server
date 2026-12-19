#!/usr/bin/env bash
# Quest data as change set rows, live (docs/server/quest-data.md section 9, slice Q9): the hs_quest document
# descriptor in hs-control's change sets, the review rule for a content developer's quest, a stale base_hash refused
# at the put and at the publish, and a change set holding a quest and an item published both or neither.
#
#   MARIADB='...' utils/control/smoke/quest_data_cs.sh
#
# Settings: m3_env.sh and m4b_env.sh (run auth.sh once first: the owner; the content developer is made on the first
# run). Optional: Q9_ITEM (default 1001), an existing item the change sets rename and the quest rewards. MARIADB
# (the content database) is used for hs_quest_published only; without it those checks are skipped. world's CLI runs
# in the container (/server/bin/world, from this build). No game client. Takes about a minute.
#
# Everything it publishes is reverted at the end (and on an early exit). Checks:
#   1. world connected; `content tables` lists hs_quest: a document descriptor, editable, live "document";
#   2. the developer's change set: a new quest (`cs doc`, a document not in canonical form) validates; the
#      developer's publish is a submit (review); the developer cannot approve it; the owner approves and publishes
#      it; `content get hs_quest` gives the canonical JSON with a base_hash equal to `world quest-data:get`'s;
#      hs_quest_published holds it; changeset.row audit row names it;
#   3. stale: a put based on another hash is refused (409); a change set drafted on the current hash whose draft
#      is then changed by `world quest-data:put` is refused at publish (409, nothing written); the draft put back;
#   4. all or nothing: an owner change set renaming item Q9_ITEM and updating the quest to reward it publishes both;
#      a second one renaming the item again with a quest naming item 999999999 is refused (422) and neither changes;
#   5. the published change sets reverted (newest first): the item's name is back, the quest is gone.
set -u
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
item=${Q9_ITEM:-1001}
name=hs_probe/Q9_CS
key="name=$name"

published=()
q9_cleanup() {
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
	published=()
	m3_cleanup
}
trap q9_cleanup EXIT

jfield() { jq -r "$2" <<<"$1" 2>/dev/null; }
world_cli() { docker exec -w /server "$container" /server/bin/world "$@"; }
doc_hash() { jfield "$(hsctl --json content get hs_quest "$key" 2>/dev/null)" '.base_hash // empty'; }
item_name() { jfield "$(hsctl --json content get items "id=$item" 2>/dev/null)" '.row.Name // empty'; }
# quest_doc TEXT [ITEM]: the probe quest, saying TEXT, rewarding ITEM for a Gnoll Fang (one line, keys out of order)
quest_doc() {
	local reward=""
	[ -n "${2:-}" ] && reward=", \"trade\": [{\"items\": [{\"item\": 13915}], \"actions\": [{\"kind\": \"item\", \"form\": \"client\", \"item\": $2}]}]"
	printf '{"name": "%s", "format": 1, "say": [{"keywords": [{"text": "hail"}], "actions": [{"kind": "say", "form": "say", "text": "%s"}]}]%s}' \
		"$name" "$1" "$reward"
}

# 1. the descriptor
status=$(hsctl --json status 2>&1)
[ "$(jfield "$status" '.world.connected')" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
tables=$(hsctl --json content tables 2>&1)
[ "$(jfield "$tables" '.tables[] | select(.name == "hs_quest") | "\(.document) \(.editable) \(.live) \(.section)"')" = "true true document quests" ] &&
	pass "content tables: hs_quest is an editable document descriptor" ||
	{ fail "hs_quest descriptor: $(jfield "$tables" '.tables[] | select(.name == "hs_quest")')"; exit 1; }
if hsctl content get hs_quest "$key" >/dev/null 2>&1; then
	fail "quest $name exists (an earlier run?): remove it first"
	exit 1
fi
orig_name=$(item_name)
[ -n "$orig_name" ] && pass "item $item: $orig_name" || { fail "no item $item (set Q9_ITEM)"; exit 1; }

# 2. the developer's quest, reviewed
put_file q9_v1.json "$(quest_doc 'Hail, {name}. Q9 change set one.')"
A=$(hsctl_dev --json cs new "Q9 quest data (developer)" 2>&1 | cs_id)
out=$(hsctl_dev cs doc "$A" hs_quest "$key" /tmp/m4b_q9_v1.json 2>&1)
[[ $? == 0 && $out == insert* ]] && pass "the developer drafts a new quest (insert)" || fail "cs doc: $out"
out=$(hsctl_dev cs validate "$A" 2>&1)
[ $? = 0 ] && pass "it validates" || fail "validate: $out"
out=$(hsctl_dev --json cs publish "$A" 2>&1)
[ "$(cs_field "$A" state)" = submitted ] && pass "the developer's publish is a submit (review)" || fail "developer publish: $out"
out=$(hsctl_dev cs approve "$A" 2>&1)
[[ $? != 0 && $out == *403* ]] && pass "the developer cannot approve it (403)" || fail "developer approve: $out"
out=$(hsctl cs approve "$A" --publish 2>&1)
if [ "$(cs_field "$A" state)" = published ]; then
	published+=("$A")
	pass "the owner approves and publishes it"
else
	fail "owner approve --publish: $out"; exit 1
fi
H1=$(doc_hash)
cli_hash=$(world_cli quest-data:get "$name" 2>/dev/null | sed -n '1s/^base_hash //p')
[ -n "$H1" ] && [ "$H1" = "$cli_hash" ] && pass "content get and quest-data:get agree: base_hash $H1" ||
	fail "base_hash: content get '$H1', quest-data:get '$cli_hash'"
hsctl content get hs_quest "$key" 2>/dev/null | tail -n +2 >"$work/doc1.json"
if [ "$(sha256sum <"$work/doc1.json" | cut -d' ' -f1)" = "$H1" ] && grep -q '"keywords": \[{"match": "contains", "text": "hail"}\]' "$work/doc1.json"; then
	pass "content get prints the canonical document"
else
	cat "$work/doc1.json"; fail "content get prints the canonical document"
fi
if [ -n "${MARIADB:-}" ]; then
	row=$(echo "SELECT deleted, has_say FROM hs_quest_published WHERE name = '$name'" | sql 2>/dev/null | tr '\t' ' ')
	[ "$row" = "0 1" ] && pass "hs_quest_published holds it" || fail "hs_quest_published: '$row'"
else
	echo "SKIP hs_quest_published (set MARIADB)"
fi
audit=$(hsctl --json audit --action changeset.row --since 10m --limit 20 2>/dev/null |
	jq -r --arg k "{\"name\":\"$name\"}" '[.items[] | select(.target_type == "hs_quest" and .target_key == $k)] | length')
[ "${audit:-0}" -ge 1 ] && pass "changeset.row audit row for the quest" || fail "changeset.row audit row: $audit"

# 3. stale bases
put_file q9_v2.json "$(quest_doc 'Hail, {name}. Q9 change set two.')"
S=$(hsctl --json cs new "Q9 stale" 2>&1 | cs_id)
stale=$(printf 'not the quest' | sha256sum | cut -d' ' -f1)
out=$(hsctl cs doc "$S" hs_quest "$key" /tmp/m4b_q9_v2.json --base "$stale" 2>&1)
[[ $? != 0 && $out == *409* ]] && pass "a put based on another hash is refused (409)" || fail "stale put: $out"
out=$(hsctl cs doc "$S" hs_quest "$key" /tmp/m4b_q9_v2.json --base "$H1" 2>&1)
[[ $? == 0 && $out == update* ]] && pass "a put on the current hash is drafted (update)" || fail "put on H1: $out"
# the draft changes underneath, outside the change set
quest_doc 'Hail, {name}. Q9 changed underneath.' | docker exec -i "$container" sh -c 'cat >/tmp/m4b_q9_direct.json'
out=$(world_cli quest-data:put /tmp/m4b_q9_direct.json --base="$H1" 2>&1)
H_direct=$(sed -n 's/^base_hash //p' <<<"$out")
[ -n "$H_direct" ] && pass "quest-data:put changed the draft underneath" || fail "quest-data:put: $out"
out=$(hsctl cs publish "$S" 2>&1)
if [[ $? != 0 && $out == *409* && $(cs_field "$S" state) != published && $(doc_hash) == "$H_direct" ]]; then
	pass "the change set is refused at publish (409), nothing written"
else
	fail "stale publish: $out"
fi
# the draft back to what is published (no direct edit left for the next publishes)
docker exec -i "$container" sh -c "cat >/tmp/m4b_q9_back.json" <"$work/doc1.json"
out=$(world_cli quest-data:put /tmp/m4b_q9_back.json --base="$H_direct" 2>&1)
[ "$(doc_hash)" = "$H1" ] && pass "the draft put back" || fail "put back: $out"
hsctl cs abandon "$S" >/dev/null 2>&1

# 4. a quest and an item: both or neither
put_file q9_v3.json "$(quest_doc 'Hail, {name}. Take this.' "$item")"
M=$(hsctl --json cs new "Q9 quest and item" 2>&1 | cs_id)
out1=$(hsctl cs set "$M" items "id=$item" "Name=Q9 Reward" 2>&1)
out2=$(hsctl cs doc "$M" hs_quest "$key" /tmp/m4b_q9_v3.json --base "$H1" 2>&1)
out=$(hsctl cs publish "$M" 2>&1)
if [ "$(cs_field "$M" state)" = published ]; then
	published+=("$M")
	H3=$(doc_hash)
	if [ "$(item_name)" = "Q9 Reward" ] && [ -n "$H3" ] && [ "$H3" != "$H1" ] &&
		hsctl content get hs_quest "$key" 2>/dev/null | grep -q "\"item\": $item"; then
		pass "a change set with an item and a quest published both"
	else
		fail "after publishing M: item '$(item_name)', quest $H3"
	fi
else
	fail "publish of the item and quest: $out1 / $out2 / $out"
fi
put_file q9_bad.json "$(quest_doc 'Hail, {name}. Take this.' 999999999)"
N=$(hsctl --json cs new "Q9 quest and item, refused" 2>&1 | cs_id)
hsctl cs set "$N" items "id=$item" "Name=Q9 Never" >/dev/null 2>&1
hsctl cs doc "$N" hs_quest "$key" /tmp/m4b_q9_bad.json >/dev/null 2>&1
out=$(hsctl cs publish "$N" 2>&1)
if [[ $? != 0 && $out == *999999999* && $(cs_field "$N" state) != published && $(item_name) == "Q9 Reward" && $(doc_hash) == "${H3:-x}" ]]; then
	pass "a quest naming a missing item refuses the whole change set: neither the item nor the quest changed"
else
	fail "refused mixed publish: $out (item '$(item_name)', quest $(doc_hash))"
fi
hsctl cs abandon "$N" >/dev/null 2>&1

# 5. revert everything
for ((i = ${#published[@]} - 1; i >= 0; i--)); do
	id=${published[$i]}
	r=$(hsctl --json cs revert "$id" 2>/dev/null | cs_id)
	out=$(hsctl cs publish "$r" </dev/null 2>&1)
	[ "$(cs_field "$r" state)" = published ] || fail "revert of $id: $out"
done
published=()
if [ "$(item_name)" = "$orig_name" ] && ! hsctl content get hs_quest "$key" >/dev/null 2>&1; then
	pass "reverted: item $item is '$orig_name' again, the quest is gone"
else
	fail "after the reverts: item '$(item_name)', quest $(doc_hash)"
fi

[ "$failed" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
[ "$failed" = 0 ]
