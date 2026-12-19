#!/usr/bin/env bash
# hs-control slice M6b live checks, client policy change sets (docs/server/management.md slice 6b): hs_client_policy
# rows drafted, judged by hs::policy at the put and in the publish, submitted by a content developer, approved and
# published by the owner, live through the content feed (domain 6) without a reload; then reverted.
#
#   MARIADB='...' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/policy_live.sh HOST[:PORT] USER PASS CHAR
#
# Settings: m3_env.sh and m4b_env.sh (M4B_ZONE: the zone, default qeynos2). Run auth.sh once first (the owner); the
# content developer is made on the first run. CHAR is any character (no GM status needed). PLAYPROBE needs the N0
# verbs expect-policy / expect-no-policy. MARIADB reaches the content database (step 7 edits one hs_client_policy row
# outside change sets, and removes it again); hs_client_policy (custom migration 15) must exist and no other policy
# draft may be pending. Takes about 2 minutes.
# Checks:
#   1. world connected; hs_client_policy editable; `hsctl policy` answers the schema ([qol] npc_level a boolean) and
#      the current policy (valid);
#   2. refusals and warnings at the put: a bad value of a known key (422, the key named), a section name in capitals
#      (422); a key Hailstone does not know is kept with a warning; three keys of 6,000 bytes each pass their puts but
#      the change set does not validate (the client form over 16,384 bytes); `hsctl policy --changeset` shows that
#      as INVALID; abandoned;
#   3. the developer's change set P: [qol] npc_level flipped, [qol] hs_m6b_probe = on (unknown: a warning);
#      `hsctl policy --changeset P` shows both in the client form after; the developer's publish is a submit; the owner
#      approves and publishes it; the publish's warnings name qol.hs_m6b_probe; live; P's own journal row (domain 6) is
#      not counted as a direct edit;
#   4. policy_live.quest: the probe sees the fed policy without the key (marker 1), then with both keys (marker 2);
#   5. P reverted and published; the probe sees the key gone and npc_level as before; `hsctl policy` as at the start;
#   6. audit: changeset.row rows for P's two rows (target hs_client_policy);
#   7. a direct edit beside a change set (slice M6b's grouped key check): the owner's change set D sets [qol]
#      npc_level; `cs validate D` has no direct_edit warning and no domain 6 key in direct_edit_keys; a row
#      [qol] hs_m6b_direct inserted by SQL (outside change sets): `cs validate D` now warns (kind direct_edit) and
#      direct_edit_keys holds [6,"1"]; the row deleted by SQL: clean again; D abandoned.
set -u
[ $# -eq 4 ] || { sed -n '7,13p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4

published=()
direct_row=0 # step 7's SQL row is in hs_client_policy
policy_cleanup() {
	local i id r
	if [ $direct_row = 1 ]; then
		sql -e "DELETE FROM hs_client_policy WHERE section = 'qol' AND name = 'hs_m6b_direct'" &&
			echo "clean-up: [qol] hs_m6b_direct removed" || echo "clean-up: [qol] hs_m6b_direct NOT removed: delete it by hand"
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
trap policy_cleanup EXIT
jfield() { jq -r "$2" <<<"$1" 2>/dev/null; }

# 1. the link, the table, the policy
status=$(hsctl --json status 2>&1)
[ "$(jfield "$status" '.world.connected')" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
tables=$(hsctl --json content tables 2>&1)
[ "$(jfield "$tables" '.tables[] | select(.name == "hs_client_policy") | .editable')" = true ] &&
	pass "hs_client_policy is editable" || { fail "hs_client_policy: $(echo "$tables" | jq -c '.tables[] | select(.name == "hs_client_policy")')"; exit 1; }
policy=$(hsctl --json policy 2>&1)
jq -e '[.schema.sections[] | select(.name == "qol") | .keys[] | select(.name == "npc_level" and .kind == "boolean")] | length == 1' \
	<<<"$policy" >/dev/null 2>&1 && pass "policy schema: [qol] npc_level is a boolean" || { fail "policy schema: $(head -c 400 <<<"$policy")"; exit 1; }
[ "$(jfield "$policy" '.current.ok')" = true ] && pass "the current policy is valid ($(jfield "$policy" '.current.client_bytes') bytes)" ||
	fail "the current policy does not validate: $(jfield "$policy" '.current.errors')"
start_client=$(jfield "$policy" '.current.client')
old=$(jfield "$policy" '.current.entries[] | select(.section == "qol" and .name == "npc_level") | .value')
if [ "$(jfield "$policy" '[.current.entries[] | select(.section == "qol" and .name == "hs_m6b_probe")] | length')" != 0 ]; then
	fail "[qol] hs_m6b_probe is in hs_client_policy already (an earlier run?): remove it first"
	exit 1
fi
case "$old" in
on | yes | true | 1) new=off ;;
*) new=on ;;
esac
pass "[qol] npc_level is '${old:-unset}'; the test sets it $new"

# 2. refusals and warnings
B=$(hsctl_dev --json cs new "M6b policy refusals (developer)" 2>&1 | cs_id)
if [ -n "$old" ]; then
	out=$(hsctl_dev cs set "$B" hs_client_policy section=qol,name=npc_level value=sometimes 2>&1)
else
	out=$(hsctl_dev cs insert "$B" hs_client_policy section=qol name=npc_level value=sometimes 2>&1)
fi
[[ $? != 0 && $out == *"422"* && $out == *"qol.npc_level"* ]] && pass "a bad value of a known key is refused at the put (422)" ||
	fail "bad value: $out"
out=$(hsctl_dev cs insert "$B" hs_client_policy section=QOL name=npc_level value=on 2>&1)
[[ $? != 0 && $out == *"422"* ]] && pass "a section name in capitals is refused at the put (422)" || fail "capitals: $out"
out=$(hsctl_dev cs insert "$B" hs_client_policy section=qol name=hs_m6b_unknown value=on 2>&1)
[[ $? == 0 && $out == *"warning"*"qol.hs_m6b_unknown"* ]] && pass "an unknown key is kept, with a warning" || fail "unknown key: $out"
hsctl_dev cs unset "$B" hs_client_policy section=qol,name=hs_m6b_unknown >/dev/null 2>&1
ok=1
for i in 1 2 3; do
	out=$(hsctl_dev cs insert "$B" hs_client_policy section=hs_m6b_probe "name=blob_$i" "value=$(head -c 6000 /dev/zero | tr '\0' "$i")" 2>&1) ||
		{ ok=0; fail "6,000-byte key $i: $out"; }
done
[ $ok = 1 ] && pass "three 6,000-byte keys pass their puts"
out=$(hsctl --json policy --changeset "$B" 2>&1)
[ "$(jfield "$out" '.after.ok')" = false ] && [[ "$(jfield "$out" '.after.errors[0]')" == *"more than 16384"* ]] &&
	pass "policy --changeset: the client form after is $(jfield "$out" '.after.client_bytes') bytes, INVALID" ||
	fail "policy --changeset $B: $(jfield "$out" '.after | {ok, errors, client_bytes}')"
out=$(hsctl_dev cs validate "$B" 2>&1)
[[ $? != 0 && $out == *"422"* && $out == *"more than 16384"* ]] && pass "a client form over 16,384 bytes does not validate" ||
	fail "16 KiB: $out"
hsctl_dev cs abandon "$B" >/dev/null 2>&1

# 3. the developer's change set P, reviewed and published by the owner
quest="$work/policy_live.quest"
after_revert="expect-policy [qol] npc_level = $old"
[ -z "$old" ] && after_revert="expect-no-policy [qol] npc_level = $new"
sed -e "s/@ZONE@/$zone/g" -e "s/@NEW@/$new/g" -e "s/@AFTER_REVERT@/$after_revert/" "$smoke_dir/policy_live.quest" >"$quest"
start_probe policy_live "$quest" "$host" "$user" "$passwd" "$char"
wait_marker policy_live 'QUEST PASS \[[0-9]*\]: .*lacks "\[qol\] hs_m6b_probe = on"' 90 &&
	pass "the probe: no hs_m6b_probe in the fed policy yet" || fail "policy_live: marker 1 never passed"

P=$(hsctl_dev --json cs new "M6b policy live (developer)" -d "npc_level $new, an unknown key" 2>&1 | cs_id)
ok=1
if [ -n "$old" ]; then
	out=$(hsctl_dev cs set "$P" hs_client_policy section=qol,name=npc_level "value=$new" 2>&1) || { ok=0; fail "npc_level: $out"; }
else
	out=$(hsctl_dev cs insert "$P" hs_client_policy section=qol name=npc_level "value=$new" 2>&1) || { ok=0; fail "npc_level: $out"; }
fi
out=$(hsctl_dev cs insert "$P" hs_client_policy section=qol name=hs_m6b_probe value=on "note=M6b live test" 2>&1) ||
	{ ok=0; fail "hs_m6b_probe: $out"; }
[ $ok = 1 ] && pass "P ($P): two policy rows drafted by the developer"
preview=$(hsctl --json policy --changeset "$P" 2>&1)
[ "$(jfield "$preview" '.after.ok')" = true ] && [[ "$(jfield "$preview" '.after.client')" == *"hs_m6b_probe = on"* ]] &&
	[[ "$(jfield "$preview" '.after.client')" == *"npc_level = $new"* ]] &&
	[[ "$(jfield "$preview" '.after.warnings | join(" ")')" == *"qol.hs_m6b_probe"* ]] &&
	pass "policy --changeset P: both keys in the client form after, valid, the unknown key warned" ||
	fail "policy --changeset P: $(jfield "$preview" '.after | {ok, warnings, client}')"
out=$(hsctl_dev cs publish "$P" 2>&1)
[[ $? == 0 && $out == *"submitted for review"* ]] && pass "the developer's publish of P is a submit" || fail "developer publish of P: $out"
out=$(hsctl cs approve "$P" -m "M6b smoke: policy looks right" --publish 2>&1)
if [ "$(cs_field "$P" state)" = published ]; then
	published+=("$P")
	pass "the owner approved and published P"
else
	fail "owner approve --publish of P: $out"
	exit 1
fi
validation=$(hsctl --json cs show "$P" 2>/dev/null | jq -c '.validation')
jq -e '[.warnings[]? | select(.message | contains("qol.hs_m6b_probe"))] | length >= 1' <<<"$validation" >/dev/null 2>&1 &&
	pass "P was published with a warning naming qol.hs_m6b_probe" || fail "P's warnings: $(jq -c '.warnings' <<<"$validation")"
jq -e '[.direct_edit_keys[]? | select(.[0] == 6)] | length == 0' <<<"$validation" >/dev/null 2>&1 &&
	pass "P's client form (domain 6) is its own, not a direct edit" || fail "P's direct edits: $(jq -c '.direct_edit_keys' <<<"$validation")"
wait_live "$P" && pass "P live" || fail "P not live: $(cs_field "$P" live_state)"

# 4. in game
wait_marker policy_live "QUEST PASS \[[0-9]*\]: .*has \"\[qol\] npc_level = $new\"" 90 &&
	pass "the probe sees both keys in the fed policy" || fail "policy_live: marker 2 never passed"

# 5. the revert
R=$(hsctl --json cs revert "$P" 2>&1 | cs_id)
out=$(hsctl cs publish "$R" 2>&1)
if [ -n "$R" ] && [ "$(cs_field "$R" state)" = published ]; then
	published=()
	wait_live "$R" && pass "the revert $R published and live" || fail "the revert $R not live"
else
	fail "revert of P: $out"
fi
finish_probe policy_live
[ "$(jfield "$(hsctl --json policy 2>&1)" '.current.client')" = "$start_client" ] &&
	pass "the client form is as it was at the start" || fail "the client form differs from the start"

# 6. audit
sleep 1
rows=$(hsctl --json audit --action changeset.row --target hs_client_policy --since 30m --limit 200 2>/dev/null)
n=$(jq --argjson id "$P" '[.items[] | select(.changeset_id == $id)] | length' <<<"$rows" 2>/dev/null)
[ "$n" = 2 ] && pass "audit: 2 changeset.row rows for P (hs_client_policy)" || fail "audit: $n changeset.row rows for P"

# 7. a direct edit beside a change set: the policy's one journal row (domain 6 key "1") covers every client key, so a
# row edited by SQL makes D's key a direct edit the approver sees
# direct_check WHAT WANT: D validated; WANT 1 = the domain 6 key is a direct edit (warned, listed), 0 = it is not
direct_check() {
	local v warned listed
	v=$(hsctl --json cs validate "$D" 2>&1)
	if [ "$(jfield "$v" '.ok')" != true ]; then
		fail "$1: cs validate $D: $(head -c 400 <<<"$v")"
		return
	fi
	warned=$(jfield "$v" '[.warnings[]? | select(.kind == "direct_edit" and (.message | contains("domain 6 key 1")))] | length')
	listed=$(jfield "$v" '[.direct_edit_keys[]? | select(.[0] == 6 and .[1] == "1")] | length')
	if [ "$2" = 1 ] && [ "$warned" = 1 ] && [ "$listed" = 1 ]; then
		pass "$1: D validates with a direct_edit warning and [6,\"1\"] in direct_edit_keys"
	elif [ "$2" = 0 ] && [ "$warned" = 0 ] && [ "$listed" = 0 ]; then
		pass "$1: D validates with no direct edit of domain 6"
	else
		fail "$1: warned $warned, listed $listed (want $2): $(jfield "$v" '{warnings, direct_edit_keys}' | head -c 600)"
	fi
}
D=$(hsctl --json cs new "M6b policy direct edit" 2>&1 | cs_id)
if [ -n "$old" ]; then
	out=$(hsctl cs set "$D" hs_client_policy section=qol,name=npc_level "value=$new" 2>&1)
else
	out=$(hsctl cs insert "$D" hs_client_policy section=qol name=npc_level "value=$new" 2>&1)
fi
rc=$?
if [ -z "$D" ] || [ $rc != 0 ]; then
	fail "D: $out"
else
	direct_check "clean" 0
	if sql -e "INSERT INTO hs_client_policy (section, name, value, note, updated_by) VALUES ('qol', 'hs_m6b_direct', 'on', 'M6b direct edit', 'sql')"; then
		direct_row=1
		direct_check "[qol] hs_m6b_direct inserted by SQL" 1
		sql -e "DELETE FROM hs_client_policy WHERE section = 'qol' AND name = 'hs_m6b_direct'" && direct_row=0 ||
			fail "[qol] hs_m6b_direct could not be deleted"
		[ $direct_row = 0 ] && direct_check "the SQL row deleted" 0
	else
		fail "the SQL insert of [qol] hs_m6b_direct"
	fi
fi
[ -n "$D" ] && hsctl cs abandon "$D" >/dev/null 2>&1

exit $failed
