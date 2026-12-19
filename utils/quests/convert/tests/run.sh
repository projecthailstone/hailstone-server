#!/usr/bin/env bash
# The quest converter (docs/server/quest-data.md section 7, slice Q4), end to end with the quest runner:
#
#   utils/quests/convert/tests/run.sh
#
# 1. the converter fixtures (test_lua2data.py: expected JSON and scripts, refusals, Tillin, the stub)
# 2. lua2data.py --write on a copy of tests/root: every converted script is kept except Class_Spelling, whose class
#    case qtest.py diff finds different, and which is put back as it was
# 3. qtest.py diff of the original fixtures against the written copy: 0 differences
# 4. record-lua on the originals, then check on the converted copy: the Lua's own traces pass on the data form
# 5. --report on the fixtures prints the expected numbers
# 6. (slice Q8) batches.py: its unit tests, and a batch of the fixtures with every gate passing
# 7. (slice Q8) q8_batch_test.sh: q8_batch.sh plan, prepare, import (--expect, resumed), revert, revert-all against
#    a stand-in world
# 8. (slice Q8) q8_live_test.sh: q8_live.sh imports nothing without a baseline before run, and catches a regression
#
# QUEST_RUNNER_LUA points at the quest runner's Lua host (default: build/bin/quest_runner_lua of this checkout).
# Needs python3. Writes only to a temporary folder.
set -u

here=$(cd "$(dirname "$0")" && pwd)
convert="$here/../lua2data.py"
qtest="$here/../../runner/qtest.py"
root="$here/root"
failed=0
tmp=$(mktemp -d)
out="$tmp/out"
trap 'rm -rf "$tmp"' EXIT

pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; sed 's/^/     | /' "$out" | head -40; failed=$((failed + 1)); }
has() { grep -qF -- "$1" "$out"; }

# 1
python3 "$here/test_lua2data.py" >"$out" 2>&1
if tail -1 "$out" | grep -q '^OK'; then pass "converter fixtures"; else fail "converter fixtures"; fi

# 2
cp -r "$root" "$tmp/after"
python3 "$convert" "$tmp/after" --write -v >"$out" 2>&1
if has "wrote 13 scripts (9 entirely data), put back 1 whose traces differ" && has "put back refuse/Class_Spelling.lua"; then
	pass "--write keeps 13, puts back Class_Spelling"
else
	fail "--write"
fi
if cmp -s "$tmp/after/refuse/Class_Spelling.lua" "$root/refuse/Class_Spelling.lua" && \
	[ ! -e "$tmp/after/quest_data/refuse/Class_Spelling.json" ]; then
	pass "Class_Spelling put back as it was"
else
	fail "Class_Spelling put back as it was"
fi
ok=1
for f in $(cd "$here/expected/scripts" && find . -name '*.lua' | sed 's|^\./||'); do
	[ "$f" = refuse/Class_Spelling.lua ] && continue
	cmp -s "$here/expected/scripts/$f" "$tmp/after/$f" || { echo "differs: $f" >"$out"; ok=0; }
	j="quest_data/${f%.lua}.json"
	cmp -s "$here/expected/$j" "$tmp/after/$j" || { echo "differs: $j" >"$out"; ok=0; }
done
if [ $ok = 1 ]; then pass "written files are the expected ones"; else fail "written files are the expected ones"; fi
if grep -q '^function event_signal(e)' "$tmp/after/qeynos/Captain_Tillin.lua" && \
	! grep -q 'event_say\|event_trade' "$tmp/after/qeynos/Captain_Tillin.lua"; then
	pass "Tillin converts with only event_signal left"
else
	fail "Tillin"
fi

# 3
python3 "$qtest" diff "$root" "$tmp/after" -v >"$out" 2>/dev/null
if has " 0 differences in 0 scripts"; then pass "diff: 0 differences"; else fail "diff: 0 differences"; fi
# the HANDIN-and-condition rule's data case with the condition false ran on both sides (and ate the items on both)
python3 "$qtest" cases "$tmp/after" conv/Perl_Gates.lua >"$out" 2>&1
if has '"items": [[20022, 1]], "money": {}, "state": {"client": {"level": 29}}'; then
	pass "cond_when after: condition-false case generated"
else
	fail "cond_when after: condition-false case generated"
fi

# the and-joined hand-ins (which stay Lua) get a case for each hand-in alone, whatever the item ids' order
python3 "$qtest" cases "$root" refuse/And_Handins.lua >"$out" 2>&1
if has '"items": [[20051, 1]], "money": {}' && has '"items": [[20050, 1]], "money": {}'; then
	pass "and-joined hand-ins: a case for each alone"
else
	fail "and-joined hand-ins: a case for each alone"
fi

# 4
cp -r "$root" "$tmp/before"
python3 "$qtest" record-lua "$tmp/before" >"$out" 2>&1
if has "recorded " && grep -q '"source": "lua"' "$tmp/before/.tests/qeynos/Captain_Tillin.json"; then
	pass "record-lua"
else
	fail "record-lua"
fi
python3 "$qtest" record-lua "$tmp/before" qeynos/Captain_Tillin.lua >"$out" 2>&1
if has "recorded 0 cases for 0 scripts (1 already recorded)"; then pass "record-lua keeps traces"; else fail "record-lua keeps traces"; fi
cp -r "$tmp/before/.tests" "$tmp/after/.tests"
python3 "$qtest" check "$tmp/after" -v >"$out" 2>&1
if tail -1 "$out" | grep -q ' 0 failed$'; then pass "check: recorded Lua traces pass on the data"; else fail "check"; fi

# 5
python3 "$convert" "$root" --report >"$out" 2>&1
if has "NPC scripts with say or trade: 31" && has "entirely data:                              10" && \
	has "trade: plugin.try_tome_handins"; then
	pass "--report"
else
	fail "--report"
fi

# 6 (slice Q8) the batch tool: its unit tests, then a real batch of the fixtures with the Lua's own traces (step 4)
# as the recorded ones: every gate passes, Class_Spelling is put back, the fixtures are only read
python3 "$here/test_batches.py" >"$out" 2>&1
if tail -1 "$out" | grep -q '^OK'; then pass "batch tool unit tests"; else fail "batch tool unit tests"; fi
python3 "$here/../batches.py" run "$root" "$tmp/batch" conv qeynos qeynos2 refuse "--tests=$tmp/before/.tests" \
	>"$out" 2>&1
if has "batch -: all gates pass (13 scripts, 9 entirely data, 1 put back" && \
	grep -q '"refuse/Class_Spelling.lua"' "$tmp/batch/status.json" && \
	grep -q '^hail Captain_Tillin$' "$tmp/batch/smoke.quest" && [ ! -e "$root/quest_data" ]; then
	pass "batch of the fixtures: every gate passes"
else
	fail "batch of the fixtures"
fi

# 7 (slice Q8) q8_batch.sh plan, prepare, import (--expect, resumed), revert and revert-all against a stand-in world
"$here/q8_batch_test.sh" >"$out" 2>&1
if tail -1 "$out" | grep -q '^all checks passed'; then pass "q8_batch.sh against a stand-in world"; else fail "q8_batch.sh"; fi

# 8 (slice Q8) q8_live.sh against a stand-in playprobe and server: no import without a baseline before run
"$here/q8_live_test.sh" >"$out" 2>&1
if tail -1 "$out" | grep -q '^all checks passed'; then pass "q8_live.sh against a stand-in playprobe"; else fail "q8_live.sh"; fi

echo
if [ "$failed" -ne 0 ]; then
	echo "$failed check(s) failed"
	exit 1
fi
echo "all checks passed"
