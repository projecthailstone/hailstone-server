#!/usr/bin/env bash
# Slice H5-3c live check (docs/server/zone-hosts.md H5-3c, "two threads each construct ... at the same moment
# (100 rounds, TSan)"): DbcoreThreadLiveTest against the real MariaDB, in the normal build and, with TSAN=1, in the
# ThreadSanitizer build (utils/scripts/hs_tsan_tests.sh, which fails on any TSan report).
#
#   utils/hosts/smoke/h5_3c_db_threads.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   TSAN=1     also run every unit test, DbcoreThreadLiveTest included, under TSan (builds build-tsan in the
#              worktree the first time: long)
#   SERVER_CONTAINER  default hailstorm-server
#
# The tests connect with /server/eqemu_config.json's host, user and password and no default schema. They read and
# write no table: SELECT CONNECTION_ID() only (2 x 100 short sessions, plus 3).
set -u
[ $# -ge 1 ] || { sed -n '2,16p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
bin=/src/.worktrees/$wt/build/bin/tests
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }

docker exec "$server" test -x "$bin" || { echo "no $bin in $server: build tests in worktree $wt first"; exit 2; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT

docker exec -e HS_TEST_DB=1 "$server" sh -c "cd /server && $bin" >"$log" 2>&1
clean=$(tr '\r' '\n' <"$log")
grep -q "DbcoreThreadLiveTest: skipped" <<<"$clean" && fail "DbcoreThreadLiveTest was skipped (HS_TEST_DB not seen?)"
if grep -qE "^DbcoreThreadLiveTest: 2/2, 100% correct" <<<"$clean"; then
	pass "DbcoreThreadLiveTest 2/2 (100 rounds of two threads connecting at once, own sessions; thread_local connections)"
else
	fail "DbcoreThreadLiveTest:"; grep -E "DbcoreThread|Assertion|round" <<<"$clean" | head -20 | sed 's/^/  /'
fi
if grep -qE "^DbcoreThreadTest: 5/5, 100% correct" <<<"$clean"; then
	pass "DbcoreThreadTest 5/5"
else
	fail "DbcoreThreadTest:"; grep -E "DbcoreThreadTest" <<<"$clean" | head -10 | sed 's/^/  /'
fi

if [ "${TSAN:-0}" = 1 ]; then
	if docker exec -e HS_TEST_DB=1 -e BUILD_JOBS="${BUILD_JOBS:-4}" "$server" \
		"/src/.worktrees/$wt/utils/scripts/hs_tsan_tests.sh" >"$log" 2>&1; then
		if tr '\r' '\n' <"$log" | grep -qE "^DbcoreThreadLiveTest: 2/2, 100% correct"; then
			pass "TSan: every unit test passes with no report, DbcoreThreadLiveTest included"
		else
			fail "TSan run passed but DbcoreThreadLiveTest did not run in it"
		fi
	else
		fail "TSan run:"; tail -30 "$log" | sed 's/^/  /'
	fi
fi
exit $failed
