#!/usr/bin/env bash
# hs-control slice M5 live checks, quest tests from hs-control (docs/server/management.md slice 5): `hsctl quests
# test` runs the shipped test runner (bin/quest_runner_lua, tools/quest-runner/qtest.py) on an overlay of the quests
# folder, as a job whose output and result come back through GET jobs/{id}.
#
#   utils/control/smoke/quest_test.sh
#
# Settings: m3_env.sh and m4b_env.sh (the owner, the content developer probe_m4b_dev), plus QUESTS_DIR, the quests
# folder hs-control exports to and copies for a test, in the container (default /server/quests-git; hailstorm.json
# control.quests_git, else the configured quests folder) and M5_PATH, the test script's path (default
# qeynos2/HS_M5_Probe.lua: an NPC script no NPC is named after). No game client: the scripts are only run by the runner.
# Checks:
#   1. hs-control answers and the runner is shipped beside its binary;
#   2. v1 of the test script is published, and its cases are recorded with `qtest.py record-lua` (on a copy of the
#      quests folder holding v1) into QUESTS_DIR/.tests;
#   3. `hsctl quests test M5_PATH` passes: its recorded cases match, no Lua errors; the content developer may test
#      published scripts too (quests.test); the job is audited (quests.test);
#   4. a draft change set whose script answers "runner" differently: `hsctl quests test M5_PATH --draft D` fails,
#      naming the case ("runner") with what was expected and what it got;
#   5. the same with the content developer's token is refused (403: testing a draft's scripts needs quests.edit), and
#      the developer cannot read the owner's job (404);
#   6. a draft with a Lua error: `--draft E` with no path tests the scripts E writes and fails on the error;
#   7. clean-up: D and E abandoned, the script removed (published), its recorded cases deleted.
set -u
[ $# -eq 0 ] || { sed -n '5,9p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
qdir=${QUESTS_DIR:-/server/quests-git}
path=${M5_PATH:-qeynos2/HS_M5_Probe.lua}
recorded=".tests/${path%.lua}.json"
D= E=

# the recorded cases go first: no export (the clean-up's publish starts one) may commit them into the repository
m5_cleanup() {
	docker exec "$container" sh -c "rm -rf '$qdir/$recorded' /tmp/m5_rec /tmp/m4b_m5_v1.lua /tmp/m4b_m5_v2.lua /tmp/m4b_m5_v3.lua;
		rmdir -p \"\$(dirname '$qdir/$recorded')\" 2>/dev/null; true"
	[ -n "$D" ] && hsctl cs abandon "$D" >/dev/null 2>&1
	[ -n "$E" ] && hsctl cs abandon "$E" >/dev/null 2>&1
	if hsctl quests cat "$path" >/dev/null 2>&1; then
		hsctl quests rm "$path" -m "quest_test clean-up" >/dev/null 2>&1 && echo "removed $path" ||
			echo "FAIL clean-up: remove it with hsctl quests rm $path"
	fi
	m3_cleanup
}
trap m5_cleanup EXIT

# probe_body REPLY [EXTRA]: the test script; REPLY is what it says to "runner"; EXTRA is Lua put in its say handler
probe_body() {
	cat <<EOF
-- hs-control live test (utils/control/smoke/quest_test.sh, slice M5): removed again by the test
function event_say(e)
	if e.message:findi("hail") then
		e.self:Say("Hail, " .. e.other:GetName() .. ". The quest test runner hears you.")
	elseif e.message:findi("runner") then
		${2:-}
		e.self:Say("$1")
	end
end
EOF
}

# 1. hs-control and the shipped runner
status=$(hsctl --json status 2>&1)
[ "$(echo "$status" | jq -r '.build' 2>/dev/null)" != null ] && pass "hs-control answers (build $(echo "$status" | jq -r '.build'))" ||
	{ fail "hs-control status: $status"; exit 1; }
if docker exec "$container" sh -c 'test -x /server/bin/quest_runner_lua && test -f /server/bin/../tools/quest-runner/qtest.py &&
	test -f /server/bin/../tools/quest-runner/lua/hs_quest_data.lua && command -v python3 >/dev/null'; then
	pass "the runner is shipped: bin/quest_runner_lua, tools/quest-runner/ (qtest.py, lua/), python3"
else
	fail "the runner is not beside hs-control's bin/ (build the quest_runner_lua target) or python3 is missing"
	exit 1
fi
if hsctl quests cat "$path" >/dev/null 2>&1; then
	fail "$path is already stored (an earlier run?): remove it with hsctl quests rm $path"
	exit 1
fi

# 2. v1 published, its cases recorded
put_file m5_v1.lua "$(probe_body "The runner records what I say.")"
put_file m5_v2.lua "$(probe_body "The runner hears something else now.")"
put_file m5_v3.lua "$(probe_body "unreached" 'local broken = nil; broken.call()')"
out=$(hsctl --json quests put "$path" /tmp/m4b_m5_v1.lua -m "m5 v1" 2>&1)
[ -n "$(echo "$out" | cs_id)" ] && pass "v1 of $path published ($(echo "$out" | cs_id))" || { fail "publishing v1: $out"; exit 1; }
docker exec "$container" sh -c "rm -rf /tmp/m5_rec && mkdir -p /tmp/m5_rec && cd '$qdir' && tar --exclude=./.git -cf - . | tar -xf - -C /tmp/m5_rec &&
	mkdir -p \"/tmp/m5_rec/\$(dirname '$path')\" && cp /tmp/m4b_m5_v1.lua '/tmp/m5_rec/$path' && rm -f '/tmp/m5_rec/$recorded'"
out=$(docker exec -e QUEST_RUNNER_LUA=/server/bin/quest_runner_lua "$container" \
	python3 /server/bin/../tools/quest-runner/qtest.py record-lua /tmp/m5_rec "$path" 2>&1)
cases=$(docker exec "$container" sh -c "jq '.results | length' '/tmp/m5_rec/$recorded'" 2>/dev/null)
if [ "${cases:-0}" -ge 2 ] && [[ $out == *" 0 scripts with Lua errors"* ]] && docker exec "$container" sh -c "mkdir -p \"\$(dirname '$qdir/$recorded')\" && cp '/tmp/m5_rec/$recorded' '$qdir/$recorded'"; then
	pass "recorded $cases cases of v1 into $qdir/$recorded"
else
	fail "record-lua: $out (cases: ${cases:-none})"
	exit 1
fi

# 3. the published script passes
out=$(hsctl quests test "$path" 2>&1); rc=$?
[ $rc = 0 ] && [[ $out == *"PASS $path: "*" recorded case(s) match"* ]] && pass "hsctl quests test $path passes" ||
	fail "quests test (published): exit $rc: $out"
out=$(hsctl_dev quests test "$path" 2>&1); rc=$?
[ $rc = 0 ] && [[ $out == *"PASS $path"* ]] && pass "the content developer tests a published script (quests.test)" ||
	fail "developer test of the published script: exit $rc: $out"
row=$(last_audit quests.test)
[ "$(echo "$row" | jq -r '.target_type' 2>/dev/null)" = quests ] && [[ $(echo "$row" | jq -r '.target_key') == *"$path"* ]] &&
	pass "the test is audited (quests.test)" || fail "audit quests.test: $row"

# 4. a draft that breaks the "runner" reply fails, naming the case
out=$(hsctl --json cs new "m5 broken reply" 2>&1); D=$(echo "$out" | cs_id)
[ -n "$D" ] || { fail "cs new: $out"; exit 1; }
out=$(hsctl quests put "$path" /tmp/m4b_m5_v2.lua --draft "$D" 2>&1) || { fail "draft row: $out"; exit 1; }
out=$(hsctl quests test "$path" --draft "$D" 2>&1); rc=$?
if [ $rc = 1 ] && [[ $out == *"FAIL $path: 1 of "*" recorded case(s) differ"* ]] &&
	echo "$out" | grep -q '^  case .*runner' && echo "$out" | grep -q '^  expected .*The runner records what I say' &&
	echo "$out" | grep -q '^  got .*The runner hears something else now'; then
	pass "the draft's test fails, naming the \"runner\" case, expected and got"
else
	fail "quests test --draft $D: exit $rc: $out"
fi
# the job's result as the API gives it (hsctl --json prints the finished job)
res=$(hsctl --json quests test "$path" --draft "$D" 2>/dev/null)
job=$(echo "$res" | jq -r '.id' 2>/dev/null)
[ "$(echo "$res" | jq -r '.state')" = failed ] && [ "$(echo "$res" | jq -r '.result.scripts[0].failed_count')" = 1 ] &&
	[[ $(echo "$res" | jq -c '.result.scripts[0].failed[0].case') == *runner* ]] &&
	pass "the job's result: state failed, one failed case with its inputs" || fail "job result: $res"

# 5. the content developer: the draft refused, the owner's job hidden
out=$(hsctl_dev quests test "$path" --draft "$D" 2>&1); rc=$?
[ $rc = 1 ] && [[ $out == *"403"* && $out == *"quests.edit"* ]] && pass "the content developer cannot test the draft (403)" ||
	fail "developer draft test: exit $rc: $out"
api GET "jobs/$job" "" -H "Authorization: Bearer $dev_token"
[ "$status" = 404 ] && pass "the content developer cannot read the owner's job (404)" || fail "developer GET jobs/$job: $status $body"
api GET "jobs/$job" "" -H "Authorization: Bearer $token"
[ "$status" = 200 ] && [ "$(j .state)" = failed ] && pass "the owner reads the job back (GET jobs/$job)" ||
	fail "owner GET jobs/$job: $status $body"

# 6. a Lua error in a draft, the draft's own scripts tested
out=$(hsctl --json cs new "m5 lua error" 2>&1); E=$(echo "$out" | cs_id)
hsctl quests put "$path" /tmp/m4b_m5_v3.lua --draft "$E" >/dev/null 2>&1
out=$(hsctl quests test --draft "$E" 2>&1); rc=$?
[ $rc = 1 ] && [[ $out == *"FAIL $path"* && $out == *"Lua error(s)"* ]] && pass "a draft with a Lua error fails (no paths: the draft's scripts)" ||
	fail "quests test --draft $E: exit $rc: $out"

# 7. clean-up (the trap): D and E abandoned, the script removed, the recorded cases deleted
exit $failed
