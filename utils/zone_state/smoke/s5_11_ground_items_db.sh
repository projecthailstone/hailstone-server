#!/usr/bin/env bash
# Step 5 slice S5-11 live DB check (docs/server/zone-state.md 10.2, 16): GroundItemsLiveTest, the hs_ground_items
# calls against a real MariaDB in a test schema of their own.
#
#   SQL='docker exec -i <db-container> mariadb -uroot -p<pass>' utils/zone_state/smoke/s5_11_ground_items_db.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   SQL        runs SQL from its stdin as a DB user that may CREATE DATABASE and GRANT (never printed). Used only to
#              make the test schema, grant eqemu_config.json's user on it, and drop it at the end
#   TEST_SCHEMA  the schema (default hs_test_s5_11); it must not exist yet, and is dropped on exit
#   SERVER_CONTAINER  default hailstorm-server
#
# The test makes hs_ground_items in TEST_SCHEMA from the migration's SQL. No game table is read or written.
#
# Checks (GroundItemsLiveTest): a drop in a unit that fails leaves no row; a committed drop loads back with its place
# (exact through the DOUBLE columns), item bytes and the DB's time left; other zones and instances do not see it; a
# pickup deletes it once (the second finds it gone); a pickup in a failed unit leaves it; a decayed row is purged at
# the load; an instance's rows load however old, and deleting or reusing its id deletes them (only them); the pickup's
# lock finds a row that is there and holds it against another connection, and finds a gone one gone; world's sweep
# deletes only rows decayed over a day ago, bounded per run.
set -u
[ $# -ge 1 ] && [ -n "${SQL:-}" ] || { sed -n '5,13p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
schema=${TEST_SCHEMA:-hs_test_s5_11}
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
grep -q "GroundItemsLiveTest: skipped" "$log" && fail "GroundItemsLiveTest was skipped (HS_TEST_DB / HS_TEST_DB_SCHEMA not seen?)"
if tr '\r' '\n' <"$log" | grep -qE "^GroundItemsLiveTest: 1/1, 100% correct"; then
	pass "GroundItemsLiveTest 1/1 (failed unit, load with DB time left, pickup once, lock, decay purge, instance end, sweep)"
else
	fail "GroundItemsLiveTest did not pass:"
	tr '\r' '\n' <"$log" | grep -A30 "GroundItemsLiveTest" | head -40
fi
exit $failed
