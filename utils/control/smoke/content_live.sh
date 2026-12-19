#!/usr/bin/env bash
# hs-control slice M6 live checks, content change sets (docs/server/management.md slice 6): content rows drafted,
# validated (column types, references, orphans), submitted by a content developer, approved and published by the
# owner (the review rule, step4-plan.md section 5), live in game without a reload by hand: a fed row (spells_new
# through the feed), loot (the Loot reload), a new and then a changed NPC type (NPC type invalidation), a new spawn
# point with a repop; then every change reverted.
#
#   MARIADB='...' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/content_live.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh and m4b_env.sh (M4B_ZONE: the zone, default qeynos2). Run auth.sh once first (the owner); the
# content developer is made on the first run. GMCHAR has GM status (#npctypespawn). Optional: CL_BASE (default
# 990600), the id of the new loot table, loot drop, NPC type, spawn group and spawn point (none may exist); CL_ITEM
# (default 1001), the item the new loot drops; CL_TEMPLATE, the NPC type the new one copies (default: the NPC of the
# zone's first spawn point); CL_SPAWN_TEMPLATE, the spawn point the new one copies (default: that first one).
# Needs no SQL. Takes about 5 minutes.
# Checks:
#   1. world connected; content tables listed (npc_types and, since slice M6b, aa_ability editable); the template NPC type, the
#      spawn point and the item found through `hsctl content find/get`; the ids free;
#   2. refusals: a column value of the wrong type (422 at the put), a row naming an item that does not exist
#      (`cs validate`: 422, the reference named); abandoned (AA rows: aa_control_live.sh);
#   3. the developer's change set A: spells_new 3 renamed, loottable, lootdrop, loottable_entries, lootdrop_entries
#      and an npc_types row (--like the template) inserted; validates; the developer's publish is a submit (202); the
#      developer cannot approve it (403); the owner approves and publishes it (`cs approve --publish`); live; its
#      effects name the Loot reload and the NPC type; `content refs loottable` names the new NPC type;
#   4. an orphan: the owner's change set deleting only the new loot table refuses to validate (the NPC type still
#      names it); abandoned;
#   5. content_live.quest: the new spell name, #npctypespawn, kill, loot the item (marker 1);
#   6. C: the NPC type renamed (owner, direct); live; the probe spawns and kills it by its new name (marker 2);
#   7. D: spawngroup, spawnentry and a spawn2 row (--like the template point) inserted; validate warns of the repop;
#      --repop without --yes shows the players in the zone and publishes nothing; published with --repop --yes;
#      live; the probe kills the NPC the repop stood there (marker 3);
#   8. reverts of D (--repop), C and A, each a draft published by the owner; live; the probe sees the old spell name;
#      the new rows are gone (`content get` 404);
#   9. audit: changeset.approve of A by the owner, changeset.row rows for A's 6 rows, changeset.publish of D.
set -u
[ $# -eq 4 ] || { sed -n '7,15p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4
base=${CL_BASE:-990600}
item=${CL_ITEM:-1001}
LT=$base LD=$base NPC=$base SG=$base SP=$base

# published change sets not yet reverted, newest last ("ID" or "ID repop"); reverted on an early exit
published=()
content_cleanup() {
	local i entry id flag r
	for ((i = ${#published[@]} - 1; i >= 0; i--)); do
		entry=${published[$i]}
		id=${entry%% *}
		flag=
		[[ $entry == *repop ]] && flag="--repop --yes"
		r=$(hsctl --json cs revert "$id" 2>/dev/null | cs_id)
		if [ -n "$r" ] && hsctl cs publish "$r" $flag </dev/null >/dev/null 2>&1; then
			echo "clean-up: change set $id reverted by $r"
		else
			echo "clean-up: change set $id NOT reverted: revert and publish it by hand"
		fi
	done
	m3_cleanup
}
trap content_cleanup EXIT

# start_probe with room for this quest (about 4 minutes)
start_probe_long() {
	name=$1 quest=$2
	shift 2
	timeout 600 stdbuf -oL "$probe" "$1" "$2" "$3" --char "$4" --seconds 360 --quest "$quest" >"$work/$name.log" 2>&1 &
	probe_pid=$!
}
# jfield JSON FILTER
jfield() { jq -r "$2" <<<"$1" 2>/dev/null; }

# 1. the link, the tables, the templates
status=$(hsctl --json status 2>&1)
[ "$(jfield "$status" '.world.connected')" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
tables=$(hsctl --json content tables 2>&1)
[ "$(jfield "$tables" '.tables[] | select(.name == "npc_types") | .editable')" = true ] &&
	[ "$(jfield "$tables" '.tables[] | select(.name == "aa_ability") | .editable')" = true ] &&
	pass "content tables: npc_types and aa_ability editable" ||
	{ fail "content tables: $(echo "$tables" | head -c 400)"; exit 1; }
point=${CL_SPAWN_TEMPLATE:-$(jfield "$(hsctl --json content find spawn2 --zone "$zone" --limit 1)" '.items[0].key.id // empty')}
group=$(jfield "$(hsctl --json content get spawn2 "id=$point" 2>/dev/null)" '.row.spawngroupID // empty')
template=${CL_TEMPLATE:-$(jfield "$(hsctl --json content find spawnentry "spawngroupID=$group" --limit 1)" '.items[0].key.npcID // empty')}
[ -n "$point" ] && [ -n "$template" ] && pass "templates: spawn point $point, NPC type $template" ||
	{ fail "no spawn point or NPC type found in $zone (set CL_SPAWN_TEMPLATE and CL_TEMPLATE)"; exit 1; }
hsctl content get items "id=$item" >/dev/null 2>&1 && pass "item $item exists" || { fail "no item $item (set CL_ITEM)"; exit 1; }
for t in loottable lootdrop npc_types spawngroup spawn2; do
	if hsctl content get "$t" "id=$base" >/dev/null 2>&1; then
		fail "$t $base exists already (an earlier run?): set CL_BASE to free ids"
		exit 1
	fi
done
pass "ids $base free"

# 2. refusals
B=$(hsctl_dev --json cs new "M6 refusals (developer)" 2>&1 | cs_id)
out=$(hsctl_dev cs insert "$B" loottable "id=$LT" name=bad mincash=lots 2>&1)
[[ $? != 0 && $out == *"422"* && $out == *"mincash"* ]] && pass "a value of the wrong type is refused at the put (422)" ||
	fail "wrong type: $out"
out=$(hsctl_dev cs insert "$B" lootdrop_entries "lootdrop_id=$LD" item_id=999999999 chance=100 2>&1)
[ $? = 0 ] || fail "lootdrop_entries put: $out"
out=$(hsctl_dev cs validate "$B" 2>&1)
[[ $? != 0 && $out == *"422"* && $out == *"items id 999999999, which does not exist"* ]] &&
	pass "a row naming an item that does not exist does not validate" || fail "reference check: $out"
hsctl_dev cs abandon "$B" >/dev/null 2>&1

# 3. the developer's change set A, reviewed and published by the owner
A=$(hsctl_dev --json cs new "M6 content live (developer)" -d "spell 3, a loot table, an NPC type" 2>&1 | cs_id)
ok=1
# dev_put ARGS...: one row into A as the developer
dev_put() { out=$(hsctl_dev cs "$@" 2>&1) || { ok=0; fail "cs $*: $out"; }; }
dev_put set "$A" spells_new id=3 "name=Control Test Spell"
dev_put insert "$A" loottable "id=$LT" name=control_live_loot
dev_put insert "$A" lootdrop "id=$LD" name=control_live_drop
dev_put insert "$A" loottable_entries "loottable_id=$LT" "lootdrop_id=$LD" probability=100 multiplier=1 droplimit=1 mindrop=1
dev_put insert "$A" lootdrop_entries "lootdrop_id=$LD" "item_id=$item" chance=100 item_charges=1 multiplier=1
# a plain NPC: the template is often a merchant, and a merchant leaves no corpse (Merchant:AllowCorpse) to loot; a
# merchant's special abilities (qeynos2's 24,1^35,1) with isquest left no corpse either on the test server
out=$(hsctl_dev cs insert "$A" npc_types --like "id=$template" "id=$NPC" name=Control_Loot_Test "loottable_id=$LT" \
	npc_spells_id=0 npc_faction_id=0 armortint_id=0 merchant_id=0 class=1 isquest=0 special_abilities= 2>&1)
[ $? = 0 ] || { ok=0; fail "npc_types insert: $out"; }
# a set on a row the draft inserts changes that draft: it stays an insert and keeps what the insert gave
dev_put set "$A" npc_types "id=$NPC" "lastname=Control Probe"
row=$(hsctl_dev --json cs show "$A" 2>/dev/null | jq -c --arg n "$NPC" '.rows[] | select(.table == "npc_types" and .key.id == $n)')
jq -e '.op == "insert" and .after.name == "Control_Loot_Test" and .after.lastname == "Control Probe"' <<<"$row" >/dev/null 2>&1 &&
	pass "a set on A's drafted NPC type keeps it an insert with its name" || { ok=0; fail "A's npc_types draft: $row"; }
[ $ok = 1 ] && pass "A ($A): 6 rows drafted by the developer"
out=$(hsctl_dev cs validate "$A" 2>&1)
[ $? = 0 ] && pass "A validates: $(echo "$out" | head -1)" || fail "A validate: $out"
out=$(hsctl_dev cs publish "$A" 2>&1)
[[ $? == 0 && $out == *"submitted for review"* ]] && [ "$(cs_field "$A" state)" = submitted ] &&
	pass "the developer's publish of A is a submit (202)" || fail "developer publish of A: $out"
out=$(hsctl_dev cs approve "$A" 2>&1)
[[ $out == *"403"* ]] && pass "the developer cannot approve A (403)" || fail "developer approve of A: $out"
out=$(hsctl cs approve "$A" -m "M6 smoke: content looks right" --publish 2>&1)
if [ "$(cs_field "$A" state)" = published ]; then
	published+=("$A")
	pass "the owner approved and published A"
else
	fail "owner approve --publish of A: $out"
	exit 1
fi
wait_live "$A" && pass "A live" || fail "A not live: $(cs_field "$A" live_state)"
# spells_new 3 is A's own row: journaled by its publish, not a row edited outside change sets
validation=$(hsctl --json cs show "$A" 2>/dev/null | jq -c '.validation')
jq -e '[.direct_edit_keys[]? | select(.[0] == 2 and .[1] == "3")] | length == 0' <<<"$validation" >/dev/null 2>&1 &&
	[[ $out != *"spells_new"*"outside change sets"* ]] &&
	pass "A's spell 3 is not counted as a direct edit ($(jq -r '.direct_edits' <<<"$validation") direct edits)" ||
	fail "A's validation lists its own spell as a direct edit: $validation"
effects=$(hsctl --json cs show "$A" 2>/dev/null | jq -c .effects)
jq -e --argjson n "$NPC" '(.reloads | map(ascii_downcase) | index("loot")) != null and (.npc_types | index($n)) != null' <<<"$effects" >/dev/null 2>&1 &&
	pass "A's effects: the Loot reload and NPC type $NPC" || fail "A's effects: $effects"
refs=$(hsctl --json content refs loottable "id=$LT" 2>&1)
jq -e --arg n "$NPC" '[.refs[] | select(.table == "npc_types") | .items[] | select(.key.id == $n)] | length == 1' <<<"$refs" \
	>/dev/null 2>&1 && pass "content refs: npc_types $NPC names loot table $LT" || fail "content refs: $refs"

# 4. an orphan
E=$(hsctl --json cs new "M6 orphan" 2>&1 | cs_id)
hsctl cs delete "$E" loottable "id=$LT" >/dev/null 2>&1
out=$(hsctl cs validate "$E" 2>&1)
[[ $? != 0 && $out == *"npc_types row still names it"* ]] && pass "deleting a loot table an NPC type names does not validate" ||
	fail "orphan check: $out"
hsctl cs abandon "$E" >/dev/null 2>&1

# 5-7. in game
quest="$work/content_live.quest"
sed -e "s/@ZONE@/$zone/g" -e "s/@NPC@/$NPC/g" -e "s/@ITEM@/$item/g" "$smoke_dir/content_live.quest" >"$quest"
start_probe_long content_live "$quest" "$host" "$user" "$passwd" "$char"
if wait_marker content_live "QUEST PASS \[[0-9]*\]: item $item in the inventory" 150; then
	C=$(hsctl --json cs new "M6 NPC rename" 2>&1 | cs_id)
	hsctl cs set "$C" npc_types "id=$NPC" name=Control_Loot_Renamed >/dev/null 2>&1
	out=$(hsctl cs publish "$C" 2>&1)
	if [ "$(cs_field "$C" state)" = published ]; then
		published+=("$C")
		wait_live "$C" && pass "C ($C, the NPC type renamed) published and live" || fail "C not live"
	else
		fail "publish of C: $out"
	fi
else
	fail "content_live: marker 1 (the item looted) never passed"
fi
if wait_marker content_live 'QUEST PASS \[[0-9]*\]: killed 1 Control_Loot_Renamed' 120; then
	D=$(hsctl --json cs new "M6 spawn point" 2>&1 | cs_id)
	ok=1
	out=$(hsctl cs insert "$D" spawngroup "id=$SG" name=control_live_spawns 2>&1) || { ok=0; fail "spawngroup: $out"; }
	out=$(hsctl cs insert "$D" spawnentry "spawngroupID=$SG" "npcID=$NPC" chance=100 2>&1) || { ok=0; fail "spawnentry: $out"; }
	out=$(hsctl cs insert "$D" spawn2 --like "id=$point" "id=$SP" "spawngroupID=$SG" pathgrid=0 2>&1) || { ok=0; fail "spawn2: $out"; }
	out=$(hsctl cs validate "$D" 2>&1)
	[[ $? == 0 && $out == *"$zone"*"next boot"* ]] && pass "D validates and warns that $zone's spawn changes wait for a boot or a repop" ||
		fail "D validate: $out"
	# the probe's character is in the zone: without --yes (and no terminal) hsctl shows who is there and publishes nothing
	out=$(hsctl cs publish "$D" --repop </dev/null 2>&1)
	[[ $? != 0 && $out == *"Repop of $zone"* && $out == *"--yes"* ]] && [ "$(cs_field "$D" state)" != published ] &&
		pass "--repop without --yes: $(echo "$out" | grep 'Repop of'); nothing published" || fail "D --repop without --yes: $out"
	out=$(hsctl cs publish "$D" --repop --yes </dev/null 2>&1)
	if [ "$(cs_field "$D" state)" = published ]; then
		published+=("$D repop")
		[[ $out == *"Repop of $zone"* ]] && pass "D published with --repop --yes: $(echo "$out" | grep 'Repop of')" || fail "D repop output: $out"
		wait_live "$D" && pass "D live" || fail "D not live"
		effects=$(hsctl --json cs show "$D" 2>/dev/null | jq -c .effects)
		jq -e --arg z "$zone" --argjson g "$SG" '.spawns == "repop" and (.spawn_zones | index($z)) != null and (.spawn_groups | index($g)) != null' \
			<<<"$effects" >/dev/null 2>&1 && pass "D's effects: repop $zone, spawn group $SG" || fail "D's effects: $effects"
	else
		fail "publish of D: $out"
	fi
else
	fail "content_live: marker 2 (the renamed NPC killed) never passed"
fi
if wait_marker content_live 'QUEST PASS \[[0-9]*\]: killed 1 control_loot_ren' 120; then
	pass "the repop stood the new NPC at the new spawn point"
else
	fail "content_live: marker 3 (the NPC at the new spawn point killed) never passed"
fi

# 8. revert D, C, A (newest first)
reverts=()
left=()
for ((i = ${#published[@]} - 1; i >= 0; i--)); do
	entry=${published[$i]}
	id=${entry%% *}
	flag=
	[[ $entry == *repop ]] && flag="--repop --yes"
	r=$(hsctl --json cs revert "$id" 2>&1 | cs_id)
	out=$(hsctl cs publish "$r" $flag </dev/null 2>&1)
	if [ -n "$r" ] && [ "$(cs_field "$r" state)" = published ]; then
		reverts+=("$r")
	else
		left=("$entry" "${left[@]}")
		fail "revert of $id: $out"
	fi
done
published=("${left[@]}")
[ ${#reverts[@]} -gt 0 ] && wait_live "${reverts[@]}" && pass "reverts ${reverts[*]} published and live" || fail "reverts not live"
finish_probe content_live
gone=1
for t in loottable lootdrop npc_types spawngroup spawn2; do
	hsctl content get "$t" "id=$base" >/dev/null 2>&1 && { gone=0; fail "$t $base still there after the reverts"; }
done
[ $gone = 1 ] && pass "the new rows are gone"
[ "$(jfield "$(hsctl --json content get spells_new id=3)" '.row.name')" = "Summon Corpse" ] &&
	pass "spells_new 3 is Summon Corpse again" || fail "spells_new 3: $(hsctl --json content get spells_new id=3 | jq -r .row.name)"

# 9. audit
sleep 1
rows=$(hsctl --json audit --action changeset.approve --since 30m --limit 50 2>/dev/null)
jq -e --argjson id "$A" --arg o "$owner" '[.items[] | select(.changeset_id == $id and .admin_name == $o)] | length >= 1' <<<"$rows" \
	>/dev/null 2>&1 && pass "audit: changeset.approve of A by $owner" || fail "audit: no changeset.approve of A"
rows=$(hsctl --json audit --action changeset.row --since 30m --limit 200 2>/dev/null)
n=$(jq --argjson id "$A" '[.items[] | select(.changeset_id == $id)] | length' <<<"$rows" 2>/dev/null)
[ "$n" = 6 ] && pass "audit: 6 changeset.row rows for A" || fail "audit: $n changeset.row rows for A"
[ -n "${D:-}" ] && { last=$(hsctl --json audit --action changeset.publish --since 30m --limit 50 2>/dev/null);
	jq -e --argjson id "$D" '[.items[] | select(.changeset_id == $id)] | length == 1' <<<"$last" >/dev/null 2>&1 &&
	pass "audit: changeset.publish of D" || fail "audit: no changeset.publish of D"; }

exit $failed
