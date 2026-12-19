#!/usr/bin/env bash
# Live check of `world quest-data:check/show/get/schema` (docs/server/quest-data.md, slice Q2).
#
# Run from the server folder (the one holding eqemu_config.json), with the world binary to test:
#   WORLD=/src/.worktrees/s4-q2/build/bin/world utils/quests/smoke/quest_data_cli.sh   (path of this script)
# The reference checks read items, faction_list, spells_new, tasks, npc_types and information_schema from the content
# database (SELECT only), and step 7 reads the draft tables (Q1); nothing is written. --no-refs runs need no database tables at all.
set -u

here=$(cd "$(dirname "$0")" && pwd)
fixtures=$here/quest_data_cli
world=${WORLD:-./bin/world}
failed=0
out=$(mktemp)
trap 'rm -f "$out"' EXIT

pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; sed 's/^/     | /' "$out" | head -40; failed=$((failed + 1)); }

# run NAME EXPECTED_STATUS ARGS...: runs world, keeps stdout and stderr in $out
run() {
	local name=$1 want=$2
	shift 2
	"$world" "$@" >"$out" 2>&1
	local got=$?
	if [ "$got" -ne "$want" ]; then
		echo "     exit status $got, expected $want"
		fail "$name"
		return 1
	fi
	return 0
}

has() { grep -qF -- "$1" "$out"; }

# 1. schema: JSON Schema with every kind
if run schema 0 quest-data:schema && python3 -c 'import json,sys; s=json.load(open(sys.argv[1])); d=s["$defs"]; assert "action.cash_random" in d and "condition.faction" in d, "kinds missing"; assert [o["type"] for o in d["action.bucket_set"]["properties"]["value"]["oneOf"]] == ["string", "integer"], "scalar"; assert s["properties"]["notes"]["maxLength"] == 65535, "notes"' "$out"; then
	pass "schema is JSON with the kinds"
else
	fail "schema is JSON with the kinds"
fi

# 2. a clean folder, without and with the reference checks
for refs in --no-refs ""; do
	label="check good ${refs:-with refs}"
	if run "$label" 0 quest-data:check --dir="$fixtures/good" $refs \
		&& has "2 quests checked, 0 with errors, 0 errors, 1 warnings" \
		&& has "warning: quest test/Dead_Link say rule 1 action 1: [cats] matches no say rule (a dead link)"; then
		pass "$label"
	else
		fail "$label"
	fi
done

# 3. one quest by name in the folder, and one file
if run "check one name" 0 quest-data:check qeynos/Captain_Tillin --dir="$fixtures/good" --no-refs \
	&& has "1 quests checked, 0 with errors"; then
	pass "check one name"
else
	fail "check one name"
fi
if run "check one file" 0 quest-data:check "$fixtures/good/quest_data/qeynos/Captain_Tillin.json" --no-refs \
	&& has "1 quests checked, 0 with errors"; then
	pass "check one file"
else
	fail "check one file"
fi

# 4. errors refuse, each with where it is; a file with a bad name is that quest's error, the others are still checked
if run "check bad" 1 quest-data:check --dir="$fixtures/bad" --no-refs \
	&& has "error: quest test/Bad say rule 1 keyword 1: pattern \"50%\": malformed pattern (ends with '%')" \
	&& has "error: quest test/Bad say rule 1 action 1: unknown action kind \"dance\"" \
	&& has "error: quest test/Bad trade rule 1: has 5 hand-in items, more than the 4 slots of an NPC trade" \
	&& has "error: quest test/Bad Name: the name may hold only A-Z a-z 0-9 _ # . / -" \
	&& has "3 quests checked, 2 with errors"; then
	pass "check bad"
else
	fail "check bad"
fi
if run "check bad with refs" 1 quest-data:check test/Missing_Item --dir="$fixtures/bad" \
	&& has "error: quest test/Missing_Item trade rule 1 action 1: item 999999999 does not exist" \
	&& has "1 quests checked, 1 with errors, 1 errors"; then
	pass "check bad with refs (item 13915 exists, 999999999 does not)"
else
	fail "check bad with refs (item 13915 exists, 999999999 does not)"
fi

# 5. show: the compiled form
if run show 0 quest-data:show qeynos/Captain_Tillin --dir="$fixtures/good" \
	&& has 'return {format=1,name="qeynos/Captain_Tillin",return_items="always",hooks={},say={{stop=true,kw={{"c","hail"}}' \
	&& has '{"cash_random",form="client",copper=10,silver=10,gold=10,platinum=10}'; then
	pass "show"
else
	fail "show"
fi
if run "show refuses a bad quest" 1 quest-data:show test/Bad --dir="$fixtures/bad" && has "unknown action kind"; then
	pass "show refuses a bad quest"
else
	fail "show refuses a bad quest"
fi

# 6. get: base_hash line, then the JSON byte for byte
file=$fixtures/good/quest_data/test/Dead_Link.json
if run get 0 quest-data:get test/Dead_Link --dir="$fixtures/good" \
	&& [ "$(head -1 "$out")" = "base_hash $(sha256sum "$file" | cut -d' ' -f1)" ] \
	&& tail -n +2 "$out" | cmp -s - "$file"; then
	pass "get"
else
	fail "get"
fi

# 7. with no --dir, names are the content database's drafts (slice Q1's tables; nothing is written): a name with
#    no draft is that quest's error, and no name checks every draft there is
if run "database draft missing" 1 quest-data:check hs_smoke/Not_A_Draft --no-refs \
	&& has "no draft named hs_smoke/Not_A_Draft"; then
	pass "database draft missing"
else
	fail "database draft missing"
fi
if run "database drafts" 0 quest-data:check --no-refs; then
	pass "database drafts ($(grep -o '[0-9]* quests checked' "$out" | head -1))"
fi

if [ "$failed" -ne 0 ]; then
	echo "$failed check(s) failed"
	exit 1
fi
echo "all quest-data CLI checks passed"
