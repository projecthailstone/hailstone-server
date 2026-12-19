#!/usr/bin/env bash
# Quest data in the test runner (docs/server/quest-data.md section 8, slice Q3): hand-made quest_data fixtures run
# through runner.lua's quest.data, the zone's engine (zone/lua/hs_quest_data.lua) and the compiler world publishes
# with (hs_quest_compile in quest_runner_lua).
#
#   utils/quests/runner/fixtures/run.sh            smoke good/ and bad/, check good/ against good/.tests
#   utils/quests/runner/fixtures/run.sh --record   rewrite good/.tests from the current engine (then review the diff)
#
# QUEST_RUNNER_LUA points at the Lua host (default: build/bin/quest_runner_lua of this checkout). Needs python3.
set -u

here=$(cd "$(dirname "$0")" && pwd)
qtest="$here/../qtest.py"
failed=0
out=$(mktemp)
trap 'rm -f "$out"' EXIT

pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; sed 's/^/     | /' "$out" | head -40; failed=$((failed + 1)); }
has() { grep -qF -- "$1" "$out"; }

if [ "${1:-}" = "--record" ]; then
	# the traces runner.lua prints for every case qtest.py makes from each fixture's script and data
	python3 - "$here/good" "$qtest" <<'EOF'
import importlib.util, json, os, sys
root, qtest_path = sys.argv[1], sys.argv[2]
spec = importlib.util.spec_from_file_location("qtest", qtest_path)
q = importlib.util.module_from_spec(spec)
spec.loader.exec_module(q)
for script in q.scripts_of(root, ".lua"):
    src = open(os.path.join(root, script), encoding="latin-1").read()
    results = [{"case": c, "trace": q.run_case("lua", root, script, c)} for c in q.lua_cases(src, root)]
    path = q.test_path(root, script)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump({"script": script, "source": "lua", "results": results}, f, indent=1, sort_keys=True)
        f.write("\n")
    print(f"recorded {len(results)} cases for {script}")
EOF
	exit $?
fi

# 1. the good fixtures load and run every generated case without an error
python3 "$qtest" smoke "$here/good" >"$out" 2>&1
if has "3 scripts, 0 with errors"; then pass "smoke good"; else fail "smoke good"; fi

# 2. and still print the reviewed traces (data cases: keywords, hand-ins, both sides of every condition)
python3 "$qtest" check "$here/good" -v >"$out" 2>&1
if has "3 passed, 0 failed"; then pass "check good"; else fail "check good"; fi

# 3. the cases include the data's: a keyword inside a sentence, a hand-in one item short, the faction bound + 1
python3 "$qtest" cases "$here/good" test/Data_Gates.lua >"$out" 2>&1
if has '"text": "I want to hail now"' && has '"items": [[1001, 1], [1002, 1]]' && has '"faction_level": 6' \
	&& has '"unset": {"client": ["faction_level"]}' && has '"buckets": {"gates_cats": "seen"}'; then
	pass "data cases"
else
	fail "data cases"
fi

# 4. each bad fixture is refused with its message
python3 "$qtest" smoke "$here/bad" >"$out" 2>&1
check_bad() {
	if grep -F -- "$1:" "$out" | grep -qF -- "$2"; then pass "refused $1"; else fail "refused $1 ($2)"; fi
}
check_bad test/player.lua "quest.data is for NPC scripts; player cannot use it"
check_bad test/Say_Twice.lua "say is quest data test/Ok; remove one"
check_bad test/Say_After.lua "say is quest data test/Ok; remove one"
check_bad test/Register_After.lua "say is quest data test/Ok; remove one"
check_bad test/Missing_Hook.lua "quest data test/Hooked names hook ready, which the script does not define"
check_bad test/Not_Published.lua "quest data test/Nowhere is not published"
check_bad test/Bad_Data.lua "quest data test/Broken: "
check_bad test/Wrong_Name.lua "test/Elsewhere: not a compiled quest of format 1 named test/Elsewhere"
check_bad test/Process_Exit.lua "attempt to call a nil value (field 'exit')"
check_bad test/Process_Loadlib.lua "attempt to call a nil value (field 'loadlib')"
if has "10 scripts, 10 with errors"; then pass "smoke bad"; else fail "smoke bad"; fi

echo
if [ "$failed" -ne 0 ]; then
	echo "$failed check(s) failed"
	exit 1
fi
echo "all checks passed"
