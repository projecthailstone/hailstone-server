#!/usr/bin/env bash
# hs-control slice M6b live checks, AA change sets (docs/server/management.md slice 6b; content-registry.md R5 serves
# the AA tables, so change sets edit them): AA rows drafted, judged in the publish by the registry's CheckAa (through
# RunApply kind publish), submitted by a content developer, approved and published by the owner, live in game without
# zoning; then reverted.
#
#   MARIADB='...' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/aa_control_live.sh HOST[:PORT] USER PASS CHAR
#
# Settings: m3_env.sh and m4b_env.sh (M4B_ZONE: the zone, default qeynos2). Run auth.sh once first (the owner); the
# content developer is made on the first run. CHAR must not own the test AA (content-registry.md's aa.sh removes the
# rank it grants). PLAYPROBE needs the N0 verb expect-aa-cost. MARIADB reaches the content database (step 8 adds one
# aa_rank_effects row outside change sets, and removes it again). The test AA is content-registry.md R5's
# (ability 49990 "Registry Test AA", ranks 49990 -> 49991, SPA 69 +50 each): made through hs-control when missing,
# else set back to those values and enabled; left disabled at the end (an applied ability cannot be deleted).
# Takes about 2 minutes.
# Checks:
#   1. world connected; the four AA tables editable; ids 49990 and 49991 free or the test AA's own;
#   2. the owner's change set S: the test AA made (or set back) and enabled; published; live;
#   3. refusals in the publish (`cs validate`, CheckAa and the references): an ability whose first rank does not
#      exist; the delete of an applied ability ("enabled = 0"); an effect of a rank that does not exist; abandoned;
#   4. aa_control_live.quest: the client's AA table has rank 49990 at cost 3 (marker 1);
#   5. the developer's change set T: rank 49990 cost 5 and its effect +60; validates; the developer's publish is a
#      submit; the owner approves and publishes it; live; T's rank row is not a direct edit, nor its grouped effect
#      row (domain 20 key 49990); the probe sees cost 5 (marker 2);
#   6. T reverted and published; the probe sees cost 3;
#   7. the test AA disabled again (change set Z, published); audit: changeset.row rows for T's two rows;
#   8. a direct edit beside a change set (slice M6b's grouped key check): the owner's change set D sets rank 49990's
#      effect slot 1; `cs validate D` has no direct_edit warning and no [20,"49990"] in direct_edit_keys; an effect
#      slot 2 of rank 49990 inserted by SQL: `cs validate D` now warns (kind direct_edit) and lists [20,"49990"];
#      the row deleted by SQL: clean again; D abandoned.
set -u
[ $# -eq 4 ] || { sed -n '8,15p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4
AA=49990 R1=49990 R2=49991

published=()
direct_row=0 # step 8's SQL row is in aa_rank_effects
aa_cleanup() {
	local i id r
	if [ $direct_row = 1 ]; then
		sql -e "DELETE FROM aa_rank_effects WHERE rank_id = $R1 AND slot = 2" &&
			echo "clean-up: rank $R1 effect slot 2 removed" || echo "clean-up: rank $R1 effect slot 2 NOT removed: delete it by hand"
	fi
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
trap aa_cleanup EXIT
jfield() { jq -r "$2" <<<"$1" 2>/dev/null; }
# publish_owner ID WHAT: the owner publishes a change set; passes or stops
publish_owner() {
	local out
	out=$(hsctl cs publish "$1" 2>&1)
	if [ "$(cs_field "$1" state)" = published ]; then
		wait_live "$1" && pass "$2 ($1) published and live" || fail "$2 ($1) not live"
		return 0
	fi
	fail "publish of $2 ($1): $out"
	return 1
}

# 1. the link, the tables, the ids
status=$(hsctl --json status 2>&1)
[ "$(jfield "$status" '.world.connected')" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
tables=$(hsctl --json content tables 2>&1)
[ "$(jfield "$tables" '[.tables[] | select(.section == "aas" and .editable == true)] | length')" = 4 ] &&
	pass "the four AA tables are editable" || { fail "AA tables: $(jq -c '[.tables[] | select(.section == "aas") | {name, editable, read_only_why}]' <<<"$tables")"; exit 1; }
ability=$(hsctl --json content get aa_ability "id=$AA" 2>/dev/null)
name=$(jfield "$ability" '.row.name // empty')
if [ -n "$name" ] && [ "$name" != "Registry Test AA" ]; then
	fail "aa_ability $AA is '$name', not the test AA: free the ids or change them here and in the quest"
	exit 1
fi
for r in $R1 $R2; do
	if [ -z "$name" ] && hsctl content get aa_ranks "id=$r" >/dev/null 2>&1; then
		fail "aa_ranks $r exists without the test AA: free the ids"
		exit 1
	fi
done
# (no apostrophe inside ${name:+...}: bash would read it as an opening quote)
if [ -n "$name" ]; then pass "ids $AA, $R1, $R2: the test AA's own"; else pass "ids $AA, $R1, $R2: free"; fi

# 2. S: the test AA, enabled with its setup values
S=$(hsctl --json cs new "M6b AA live: the test AA" 2>&1 | cs_id)
ok=1
put() { out=$(hsctl cs "$@" 2>&1) || { ok=0; fail "cs $*: $out"; }; }
if [ -z "$name" ]; then
	put insert "$S" aa_ranks "id=$R1" upper_hotkey_sid=-1 lower_hotkey_sid=-1 title_sid=-1 desc_sid=-1 cost=3 level_req=1 \
		spell=-1 spell_type=0 recast_time=0 expansion=0 prev_id=-1 "next_id=$R2"
	put insert "$S" aa_ranks "id=$R2" upper_hotkey_sid=-1 lower_hotkey_sid=-1 title_sid=-1 desc_sid=-1 cost=3 level_req=1 \
		spell=-1 spell_type=0 recast_time=0 expansion=0 "prev_id=$R1" next_id=-1
	put insert "$S" aa_ability "id=$AA" "name=Registry Test AA" category=-1 classes=65535 races=65535 drakkin_heritage=127 \
		deities=131071 status=0 type=1 charges=0 grant_only=0 "first_rank_id=$R1" enabled=1 reset_on_death=0 auto_grant_enabled=0
	put insert "$S" aa_rank_effects "rank_id=$R1" slot=1 effect_id=69 base1=50 base2=0
	put insert "$S" aa_rank_effects "rank_id=$R2" slot=1 effect_id=69 base1=50 base2=0
else
	put set "$S" aa_ability "id=$AA" enabled=1 "first_rank_id=$R1"
	put set "$S" aa_ranks "id=$R1" cost=3
	put set "$S" aa_ranks "id=$R2" cost=3
	put set "$S" aa_rank_effects "rank_id=$R1,slot=1" base1=50
fi
[ $ok = 1 ] || exit 1
publish_owner "$S" "S (the test AA enabled)" || exit 1

# 3. refusals in the publish (ranks that do not exist: stock PEQ holds ids up to 49999, 999 and 49999 included)
NO_RANK=59998 NO_RANK2=59999
if [ "$(sql -e "SELECT COUNT(*) FROM aa_ranks WHERE id IN ($NO_RANK, $NO_RANK2)")" != 0 ]; then
	fail "aa_ranks holds $NO_RANK or $NO_RANK2: the refusal checks need two ids that do not exist"
fi
B=$(hsctl_dev --json cs new "M6b AA refusals (developer)" 2>&1 | cs_id)
hsctl_dev cs set "$B" aa_ability "id=$AA" first_rank_id=$NO_RANK >/dev/null 2>&1
out=$(hsctl_dev cs validate "$B" 2>&1)
[[ $? != 0 && $out == *"422"* && $out == *"rank $NO_RANK does not exist"* ]] &&
	pass "an ability whose first rank does not exist does not validate (CheckAa)" || fail "first rank $NO_RANK: $out"
hsctl_dev cs unset "$B" aa_ability "id=$AA" >/dev/null 2>&1
hsctl_dev cs delete "$B" aa_ability "id=$AA" >/dev/null 2>&1
out=$(hsctl_dev cs validate "$B" 2>&1)
[[ $? != 0 && $out == *"enabled = 0"* ]] && pass "the delete of an applied ability does not validate (disable it instead)" ||
	fail "ability delete: $out"
hsctl_dev cs unset "$B" aa_ability "id=$AA" >/dev/null 2>&1
hsctl_dev cs insert "$B" aa_rank_effects rank_id=$NO_RANK2 slot=1 effect_id=69 base1=1 base2=0 >/dev/null 2>&1
out=$(hsctl_dev cs validate "$B" 2>&1)
[[ $? != 0 && $out == *"aa_ranks"*"$NO_RANK2"* ]] && pass "an effect of a rank that does not exist does not validate" ||
	fail "effect of rank $NO_RANK2: $out"
hsctl_dev cs abandon "$B" >/dev/null 2>&1

# 4-5. in game, and the developer's change set T
quest="$work/aa_control_live.quest"
sed -e "s/@ZONE@/$zone/g" "$smoke_dir/aa_control_live.quest" >"$quest"
start_probe aa_control_live "$quest" "$host" "$user" "$passwd" "$char"
wait_marker aa_control_live "QUEST PASS \[[0-9]*\]: AA rank $R1 costs 3 " 90 && pass "the probe: rank $R1 at cost 3" ||
	fail "aa_control_live: marker 1 never passed"
T=$(hsctl_dev --json cs new "M6b AA live (developer)" -d "rank $R1 cost 5, +60" 2>&1 | cs_id)
ok=1
out=$(hsctl_dev cs set "$T" aa_ranks "id=$R1" cost=5 2>&1) || { ok=0; fail "rank cost: $out"; }
out=$(hsctl_dev cs set "$T" aa_rank_effects "rank_id=$R1,slot=1" base1=60 2>&1) || { ok=0; fail "effect: $out"; }
[ $ok = 1 ] && pass "T ($T): two AA rows drafted by the developer"
out=$(hsctl_dev cs validate "$T" 2>&1)
[ $? = 0 ] && pass "T validates" || fail "T validate: $out"
out=$(hsctl_dev cs publish "$T" 2>&1)
[[ $? == 0 && $out == *"submitted for review"* ]] && pass "the developer's publish of T is a submit" || fail "developer publish of T: $out"
out=$(hsctl cs approve "$T" -m "M6b smoke: AA cost" --publish 2>&1)
if [ "$(cs_field "$T" state)" = published ]; then
	published+=("$T")
	pass "the owner approved and published T"
else
	fail "owner approve --publish of T: $out"
	exit 1
fi
validation=$(hsctl --json cs show "$T" 2>/dev/null | jq -c '.validation')
jq -e --arg r "$R1" '[.direct_edit_keys[]? | select((.[0] == 19 or .[0] == 20) and .[1] == $r)] | length == 0' <<<"$validation" >/dev/null 2>&1 &&
	pass "T's rank and effect rows are its own, not direct edits" || fail "T's direct edits: $(jq -c '.direct_edit_keys' <<<"$validation")"
wait_live "$T" && pass "T live" || fail "T not live: $(cs_field "$T" live_state)"
wait_marker aa_control_live "QUEST PASS \[[0-9]*\]: AA rank $R1 costs 5 " 90 && pass "the probe sees rank $R1 at cost 5" ||
	fail "aa_control_live: marker 2 never passed"

# 6. the revert
R=$(hsctl --json cs revert "$T" 2>&1 | cs_id)
if [ -n "$R" ] && publish_owner "$R" "the revert of T"; then
	published=()
fi
finish_probe aa_control_live

# 7. the test AA disabled again; audit
Z=$(hsctl --json cs new "M6b AA live: the test AA disabled" 2>&1 | cs_id)
hsctl cs set "$Z" aa_ability "id=$AA" enabled=0 >/dev/null 2>&1
publish_owner "$Z" "Z (the test AA disabled)"
sleep 1
rows=$(hsctl --json audit --action changeset.row --since 30m --limit 200 2>/dev/null)
n=$(jq --argjson id "$T" '[.items[] | select(.changeset_id == $id)] | length' <<<"$rows" 2>/dev/null)
[ "$n" = 2 ] && pass "audit: 2 changeset.row rows for T" || fail "audit: $n changeset.row rows for T"

# 8. a direct edit beside a change set: a rank's effects are one journal row (domain 20, key the rank id), so an effect
# row added by SQL makes D's key a direct edit the approver sees
# direct_check WHAT WANT: D validated; WANT 1 = [20,R1] is a direct edit (warned, listed), 0 = it is not
direct_check() {
	local v warned listed
	v=$(hsctl --json cs validate "$D" 2>&1)
	if [ "$(jfield "$v" '.ok')" != true ]; then
		fail "$1: cs validate $D: $(head -c 400 <<<"$v")"
		return
	fi
	warned=$(jq -r --arg m "domain 20 key $R1 " '[.warnings[]? | select(.kind == "direct_edit" and (.message | contains($m)))] | length' <<<"$v")
	listed=$(jq -r --arg r "$R1" '[.direct_edit_keys[]? | select(.[0] == 20 and .[1] == $r)] | length' <<<"$v")
	if [ "$2" = 1 ] && [ "$warned" = 1 ] && [ "$listed" = 1 ]; then
		pass "$1: D validates with a direct_edit warning and [20,\"$R1\"] in direct_edit_keys"
	elif [ "$2" = 0 ] && [ "$warned" = 0 ] && [ "$listed" = 0 ]; then
		pass "$1: D validates with no direct edit of rank $R1's effects"
	else
		fail "$1: warned $warned, listed $listed (want $2): $(jq -c '{warnings, direct_edit_keys}' <<<"$v" | head -c 600)"
	fi
}
if [ -n "$(sql -e "SELECT 1 FROM aa_rank_effects WHERE rank_id = $R1 AND slot = 2")" ]; then
	fail "rank $R1 already has an effect in slot 2 (an earlier run?): remove it first"
else
	D=$(hsctl --json cs new "M6b AA direct edit" 2>&1 | cs_id)
	out=$(hsctl cs set "$D" aa_rank_effects "rank_id=$R1,slot=1" base1=55 2>&1)
	rc=$?
	if [ -z "$D" ] || [ $rc != 0 ]; then
		fail "D: $out"
	else
		direct_check "clean" 0
		if sql -e "INSERT INTO aa_rank_effects (rank_id, slot, effect_id, base1, base2) VALUES ($R1, 2, 69, 1, 0)"; then
			direct_row=1
			direct_check "rank $R1 effect slot 2 inserted by SQL" 1
			sql -e "DELETE FROM aa_rank_effects WHERE rank_id = $R1 AND slot = 2" && direct_row=0 ||
				fail "rank $R1 effect slot 2 could not be deleted"
			[ $direct_row = 0 ] && direct_check "the SQL row deleted" 0
		else
			fail "the SQL insert of rank $R1 effect slot 2"
		fi
	fi
	[ -n "$D" ] && hsctl cs abandon "$D" >/dev/null 2>&1
fi

exit $failed
