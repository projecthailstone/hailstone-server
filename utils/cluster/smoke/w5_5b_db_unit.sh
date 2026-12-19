#!/usr/bin/env bash
# Step 5 slice W5-5b live check (docs/server/world-ha.md 6.3, 16): DbUnitLiveTest, units against a real MariaDB in
# a test schema of their own.
#
#   SQL='docker exec -i <db-container> mariadb -uroot -p<pass>' utils/cluster/smoke/w5_5b_db_unit.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   SQL        runs SQL from its stdin as a DB user that may CREATE DATABASE and GRANT (never printed). Used only to
#              make the test schema, grant eqemu_config.json's user on it, and drop it at the end
#   TEST_SCHEMA  the schema (default hs_test_w5_5b); it must not exist yet, and is dropped on exit
#   SERVER_CONTAINER  default hailstorm-server
#
# The tests connect with /server/eqemu_config.json's host, user and password, select TEST_SCHEMA, and use only tables
# named hs_test_w5_5b_<pid>* there. No game table is read or written.
#
# Checks (DbUnitLiveTest, 3 tests):
#   LiveTest      a read-only unit leaves no transaction open (@@in_transaction 0); a write begins one; a rollback
#                 inside fails the whole unit (nothing stays); a duplicate key does not fail it, nested strict and
#                 non-strict sections commit with it; DDL inside a begun unit is refused and the unit rolls back
#   LockWaitTest  with the zone preset (innodb_lock_wait_timeout 2), a row held by another session fails the unit in
#                 1.5-10 s, and the unit's earlier insert is rolled back with it
#   LockingReadLiveTest  a SELECT ... FOR UPDATE in a unit that has not written holds its row lock until the unit
#                 ends (another session's update times out with 1205), and releases it then
set -u
[ $# -ge 1 ] && [ -n "${SQL:-}" ] || { sed -n '5,14p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
schema=${TEST_SCHEMA:-hs_test_w5_5b}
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
grep -q "DbUnitLiveTest: skipped" "$log" && fail "DbUnitLiveTest was skipped (HS_TEST_DB / HS_TEST_DB_SCHEMA not seen?)"
if tr '\r' '\n' <"$log" | grep -qE "^DbUnitLiveTest: 3/3, 100% correct"; then
	pass "DbUnitLiveTest 3/3 (lazy begin, rollback, duplicate key, nested sections, DDL refused, 2 s lock wait, locking read)"
else
	grep -B1 -A6 -E "Suite: +DbUnitLiveTest" "$log" | head -60
	fail "DbUnitLiveTest"
fi
if tr '\r' '\n' <"$log" | grep -qE "^DbUnitTest: [0-9]+/[0-9]+, 100% correct"; then
	pass "DbUnitTest (scripted connection)"
else
	fail "DbUnitTest"
fi
tr '\r' '\n' <"$log" | grep -E "^(DbUnit|DbcoreSession)" | tail -4
exit $failed
