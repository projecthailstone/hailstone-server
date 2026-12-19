#!/usr/bin/env bash
# utils/quests/smoke/q8_live.sh against a stand-in playprobe and server (docs/server/quest-data.md 11.7):
#
#   utils/quests/convert/tests/q8_live_test.sh
#
# The stand-in playprobe prints a prepared log for each smoke run (in order) and "Content applied" for
# q8_apply.quest; the stand-in server only records the q8_batch.sh it was asked to run. Checked: a before run that
# answered no hail, or did not finish, imports nothing; a good before and after passes; a hail that regresses fails;
# MIN_PASS raises the bar.
set -u
here=$(cd "$(dirname "$0")" && pwd)
live=$(cd "$here/../../smoke" && pwd)/q8_live.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0
out=$tmp/out
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; sed 's/^/     | /' "$out" | tail -20; failed=$((failed + 1)); }

cat >"$tmp/playprobe" <<'P'
#!/bin/sh
# stand-in playprobe: --quest FILE; smoke runs print $LOGS/<n>.log, n counting up in $LOGS/next
quest=
while [ $# -gt 0 ]; do [ "$1" = --quest ] && quest=$2; shift; done
case "$quest" in
*q8_apply.quest) printf '  QUEST PASS [1]: chat "Content applied"\nQUEST SUMMARY: 1 passed, 0 failed\n' ;;
*) n=$(cat "$LOGS/next" 2>/dev/null || echo 1); echo $((n + 1)) >"$LOGS/next"; cat "$LOGS/$n.log" ;;
esac
P
cat >"$tmp/server" <<'S'
#!/bin/sh
echo "$*" >>"$CALLS"
S
chmod +x "$tmp/playprobe" "$tmp/server"

good='  QUEST PASS [1]: in qeynos
  QUEST PASS [3]: chat "Hail"
  QUEST PASS [5]: chat "Welcome"
  QUEST FAIL [7]: chat "not up"
  QUEST PASS [9]: chat "Greetings"
QUEST SUMMARY: 4 passed, 1 failed, 9 of 9 steps run'
nothing='  QUEST PASS [1]: in qeynos
  QUEST FAIL [3]: chat "Hail"
  QUEST FAIL [5]: chat "Welcome"
  QUEST FAIL [7]: chat "not up"
  QUEST FAIL [9]: chat "Greetings"
QUEST SUMMARY: 1 passed, 4 failed, 9 of 9 steps run'

# run NAME BEFORE AFTER [ENV=VALUE ...]: a fresh batch folder with a 4-hail smoke.quest, then q8_live.sh
run() {
	local name=$1 before=$2 after=$3
	shift 3
	rm -rf "$tmp/q8" "$tmp/logs" "$tmp/calls"
	mkdir -p "$tmp/q8/batch-3" "$tmp/logs"
	printf 'zone qeynos\nhail A\nexpect-chat Hail\nhail B\nexpect-chat Welcome\nhail C\nexpect-chat not up\nhail D\nexpect-chat Greetings\n' \
		>"$tmp/q8/batch-3/smoke.quest"
	printf '%s\n' "$before" >"$tmp/logs/1.log"
	printf '%s\n' "$after" >"$tmp/logs/2.log"
	env Q8_DIR="$tmp/q8" PLAYPROBE="$tmp/playprobe" SERVER="$tmp/server" LOGS="$tmp/logs" CALLS="$tmp/calls" "$@" \
		sh "$live" host user pass Gm 3 >"$out" 2>&1
}
imported() { grep -q 'q8_batch.sh import 3' "$tmp/calls" 2>/dev/null; }

run nothing "$nothing" "$nothing"
if grep -q '^FAIL batch 3: the before run is no baseline' "$out" && ! imported && ! grep -q '^PASS' "$out"; then
	pass "a before run that answered no hail imports nothing"
else
	fail "a before run that answered no hail"
fi

run unfinished "$(printf '%s\n' "$good" | grep -v SUMMARY)" "$good"
if grep -q 'no QUEST SUMMARY' "$out" && ! imported; then
	pass "a before run that did not finish imports nothing"
else
	fail "a before run that did not finish"
fi

run good "$good" "$good"
if grep -q '^PASS batch 3 live' "$out" && imported; then pass "a good batch passes"; else fail "a good batch"; fi

run regress "$good" "$(printf '%s\n' "$good" | sed 's/PASS \[5\]/FAIL [5]/')"
if grep -q '^FAIL batch 3: hails that passed with the Lua fail with the data' "$out" && imported; then
	pass "a hail that regresses fails"
else
	fail "a hail that regresses"
fi

run strict "$good" "$good" MIN_PASS=4
if grep -q 'fewer than 4' "$out" && ! imported; then pass "MIN_PASS raises the bar"; else fail "MIN_PASS"; fi

echo
if [ "$failed" -ne 0 ]; then
	echo "$failed check(s) failed"
	exit 1
fi
echo "all checks passed"
