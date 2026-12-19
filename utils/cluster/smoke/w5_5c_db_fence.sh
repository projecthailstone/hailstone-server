#!/usr/bin/env bash
# Step 5 slice W5-5c live check (docs/server/world-ha.md 6.4, 16): DbUnitFenceLiveTest, the unit fence against a
# real MariaDB in a test schema of its own.
#
#   SQL='docker exec -i <db-container> mariadb -uroot -p<pass>' utils/cluster/smoke/w5_5c_db_fence.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   SQL        runs SQL from its stdin as a DB user that may CREATE DATABASE and GRANT (never printed). Used only to
#              make the test schema, grant eqemu_config.json's user on it, and drop it at the end
#   TEST_SCHEMA  the schema (default hs_test_w5_5c); it must not exist yet, and is dropped on exit
#   SERVER_CONTAINER  default hailstorm-server
#
# The test connects with /server/eqemu_config.json's host, user and password and selects TEST_SCHEMA, where it makes
# its own hs_character_online and hs_holders (empty copies) and a table hs_test_w5_5c_<pid>. No game table is read
# or written. The schema also holds DbUnitLiveTest's tables when both run (the whole tests binary runs).
#
# Checks (DbUnitFenceLiveTest, 1 test): units fenced on leases of holder test-a commit and bump unit_seq (and save_seq
# with a full save: 2,1 after two units); five units in one tick, character 3's lease moved to test-b: four commit,
# 3's write and its unit_seq are rolled back; a lease taken by a new token refuses the old session's write; a
# character not loaded here commits with no row, is refused while test-b's lease is live, and commits once test-b's
# heartbeat is 60 s old; no transaction is left open. A second connection terminates the test writer's
# own SQL session and takes its lease. After reconnect, the stale full save leaves no row, sequence
# change or commit callback. The new holder can commit.
set -u
[ $# -ge 1 ] && [ -n "${SQL:-}" ] || { sed -n '5,14p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
schema=${TEST_SCHEMA:-hs_test_w5_5c}
bin=/src/.worktrees/$wt/build/bin/tests
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }

[[ $schema =~ ^[A-Za-z0-9_]+$ ]] || { echo "TEST_SCHEMA must be letters, digits and _"; exit 2; }
docker exec "$server" test -x "$bin" || { echo "no $bin in $server: build tests in worktree $wt first"; exit 2; }
db_user=$(docker exec "$server" sh -c 'jq -r .server.database.username /server/eqemu_config.json')
[ -n "$db_user" ] && [ "$db_user" != null ] || { echo "cannot read the DB user from /server/eqemu_config.json"; exit 2; }
[ -z "$(sql "SHOW DATABASES LIKE '$schema'")" ] || { echo "schema $schema exists already: pick another TEST_SCHEMA"; exit 2; }

log=$(mktemp)
cleanup() {
	sql "DROP DATABASE IF EXISTS \`$schema\`" && echo "clean-up: schema $schema dropped"
	rm -f "$log"
}
trap cleanup EXIT

sql "CREATE DATABASE \`$schema\`" || { echo "could not create $schema"; exit 1; }
hosts=$(sql "SELECT host FROM mysql.user WHERE user = '$db_user'")
[ -n "$hosts" ] || { echo "no DB account for the config's user"; exit 1; }
while read -r h; do
	sql "GRANT ALL ON \`$schema\`.* TO '$db_user'@'$h'" || { echo "grant failed"; exit 1; }
done <<<"$hosts"

docker exec -e HS_TEST_DB=1 -e HS_TEST_DB_SCHEMA="$schema" "$server" sh -c "cd /server && $bin" >"$log" 2>&1
grep -q "DbUnitFenceLiveTest: skipped" "$log" && fail "DbUnitFenceLiveTest was skipped (HS_TEST_DB / HS_TEST_DB_SCHEMA not seen?)"
if tr '\r' '\n' <"$log" | grep -qE "^DbUnitFenceLiveTest: 1/1, 100% correct"; then
	pass "DbUnitFenceLiveTest 1/1 (held leases commit and bump unit_seq/save_seq; a moved or retaken lease rolls back; offline checks)"
else
	grep -B1 -A8 -E "Suite: +DbUnitFenceLiveTest" "$log" | head -60
	fail "DbUnitFenceLiveTest"
fi
if tr '\r' '\n' <"$log" | grep -qE "^DbUnitFenceTest: [0-9]+/[0-9]+, 100% correct"; then
	pass "DbUnitFenceTest (scripted connection)"
else
	fail "DbUnitFenceTest"
fi
tr '\r' '\n' <"$log" | grep -E "^DbUnit" | tail -4
exit $failed
