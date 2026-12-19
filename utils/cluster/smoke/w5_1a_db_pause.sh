#!/usr/bin/env bash
# Step 5 slice W5-1a live check (docs/server/world-ha.md 16): DBcore's timeouts and init command against a real
# MariaDB, including a paused DB.
#
#   utils/cluster/smoke/w5_1a_db_pause.sh WORKTREE [PAUSE_S]
#
#   WORKTREE   the worktree name whose build/bin/tests runs (as hst-build-wt names it, seen in the server container as
#              /src/.worktrees/WORKTREE); build `tests` there first
#   PAUSE_S    how long the DB container stays paused (default 15; at least 10, so that a call without a timeout
#              would block longer than the 7 s the test allows)
#
# Settings: SERVER_CONTAINER (default hailstorm-server), DB_CONTAINER (default hailstorm-db). Run on the test server's
# machine. The tests connect to /server/eqemu_config.json's DB server, user and password with no default schema (they
# read and write no table; a named lock hs_test_w5_1a_<pid>; KILL of their own connections only). HS_TEST_DB_SCHEMA,
# when set, names a test schema to select instead and is passed through.
#
# WARNING: step 2 pauses the DB container for PAUSE_S seconds. Every process using the DB stalls meanwhile (world,
# zones, hs-control, Spire); nobody should be playing. The DB is unpaused on exit whatever happens.
#
# Checks:
#   1. HS_TEST_DB=1: DbcoreSessionTest's SessionKillTest, NoRetryTest and LockLiveTest pass (KILL then reconnect keeps
#      innodb_lock_wait_timeout 2; the lock connection preset does not retry and keeps wait_timeout 10; the named lock
#      is Lost after a reconnect with retake off, and taken back with it on);
#   2. PauseTest: while the DB is paused, queries on the lock connection preset fail within 7 s each (3 s read, 3 s
#      connect timeouts) instead of hanging, and the connection comes back after the unpause with wait_timeout 10.
set -u
[ $# -ge 1 ] || { sed -n '5,13p' "$0"; exit 2; }
wt=$1 pause_s=${2:-15}
server=${SERVER_CONTAINER:-hailstorm-server} db=${DB_CONTAINER:-hailstorm-db}
schema_env=() # HS_TEST_DB_SCHEMA passed through when set
[ -n "${HS_TEST_DB_SCHEMA:-}" ] && schema_env=(-e "HS_TEST_DB_SCHEMA=$HS_TEST_DB_SCHEMA")
[ "$pause_s" -ge 10 ] 2>/dev/null || { echo "PAUSE_S must be a number of at least 10"; exit 2; }
bin=/src/.worktrees/$wt/build/bin/tests
mark=/tmp/w5_1a_pause_ready.$$
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }

paused=0
cleanup() {
	if [ $paused = 1 ]; then docker unpause "$db" >/dev/null 2>&1 && echo "clean-up: $db unpaused"; fi
	docker exec "$server" rm -f "$mark" >/dev/null 2>&1
	[ -n "${log:-}" ] && rm -f "$log"
}
trap cleanup EXIT
docker exec "$server" test -x "$bin" || { echo "no $bin in $server: build tests in worktree $wt first"; exit 2; }

# 1. the session tests (no pause)
log=$(mktemp)
docker exec -e HS_TEST_DB=1 "${schema_env[@]}" "$server" sh -c "cd /server && $bin" >"$log" 2>&1
grep -q "DbcoreSessionTest: skipped" "$log" && fail "DbcoreSessionTest was skipped (HS_TEST_DB not seen?)"
suite_ok_n() { tr '\r' '\n' <"$log" | grep -qE "^$1: $2/$2, 100% correct"; }
suite_ok_n DbcoreSessionTest 3 || fail "DbcoreSessionTest did not run its 3 session tests"
# cpptest prints "<Suite>: n/n, 100% correct ..." per suite and a "Suite:   <name>" block per failed assertion.
suite_ok() { tr '\r' '\n' <"$log" | grep -qE "^$1: [0-9]+/[0-9]+, 100% correct"; }
if suite_ok DbcoreSessionTest && suite_ok HsNamedLockTest; then
	pass "SessionKillTest, NoRetryTest, LockLiveTest (KILL + reconnect keeps the init command; Lost with retake off)"
else
	grep -B1 -A4 -E "Suite: +(DbcoreSessionTest|HsNamedLockTest)" "$log" | head -60
	fail "session / lock tests"
fi
tail -3 "$log"

# 2. the pause
docker exec "$server" rm -f "$mark"
docker exec -e HS_TEST_DB=1 -e HS_TEST_DB_PAUSE_MARK="$mark" "${schema_env[@]}" "$server" sh -c "cd /server && $bin" >"$log" 2>&1 &
tests_pid=$!
for _ in $(seq 1 600); do # the suites before it run first: up to 5 minutes
	docker exec "$server" test -f "$mark" && break
	kill -0 $tests_pid 2>/dev/null || break
	sleep 0.5
done
if docker exec "$server" test -f "$mark"; then
	sleep 1
	docker pause "$db" >/dev/null && paused=1 && echo "$db paused for ${pause_s} s"
	sleep "$pause_s"
	docker unpause "$db" >/dev/null && paused=0 && echo "$db unpaused"
else
	fail "PauseTest never got ready"
fi
wait $tests_pid
grep "PauseTest:" "$log"
if ! suite_ok DbcoreSessionTest; then
	grep -B1 -A4 -E "Suite: +DbcoreSessionTest" "$log" | head -40
	fail "PauseTest (see above: every call under 7 s, at least one failure, back with wait_timeout 10)"
elif grep -q "PauseTest: back (wait_timeout 10)" "$log"; then
	pass "a paused DB fails queries fast and the connection comes back with its init command"
else
	fail "PauseTest did not report its result"
fi
tail -3 "$log"
[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
