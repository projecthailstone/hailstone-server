#!/usr/bin/env bash
# Step 5 slice S5-13 live DB check (docs/server/zone-state.md 9.2, 16.15): ZoneOwnerLiveTest, zone ownership (the
# epoch and the lease in hs_zone_owner) against a real MariaDB in a test schema of its own.
#
#   SQL='docker exec -i <db-container> mariadb -uroot -p<pass>' utils/zone_state/smoke/s5_13_owner_db.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   SQL        runs SQL from its stdin as a DB user that may CREATE DATABASE and GRANT (never printed). Used only to
#              make the test schema, grant eqemu_config.json's user on it, and drop it at the end
#   TEST_SCHEMA  the schema (default hs_test_s5_13); it must not exist yet, and is dropped on exit
#   SERVER_CONTAINER  default hailstorm-server
#
# The test makes hs_zone_owner in TEST_SCHEMA from the migration's SQL, and a table hs_test_s5_13_<pid>. No game
# table is read or written.
#
# Checks (ZoneOwnerLiveTest): a take makes the row (epoch 1, an era from the DB clock, a live lease); the owner
# renews; a unit that wrote a zone-owned table commits at the zone's epoch; a second host's take (epoch 2) is seen as
# moved by the old owner's renewal, and the old owner's next zone-table unit rolls back (its row is not there, no
# transaction left open); a 500 ms lease lapses; the renewer's verdict expires a lease it could not renew (stop at
# UnitMode 2, would stop at 1), renews the owner, and sees a take by hand as moved; a release keeps the epoch and the
# next take is at once; the era raise.
set -u
[ $# -ge 1 ] && [ -n "${SQL:-}" ] || { sed -n '5,13p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
schema=${TEST_SCHEMA:-hs_test_s5_13}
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
grep -q "ZoneOwnerLiveTest: skipped" "$log" && fail "ZoneOwnerLiveTest was skipped (HS_TEST_DB / HS_TEST_DB_SCHEMA not seen?)"
if tr '\r' '\n' <"$log" | grep -qE "^ZoneOwnerLiveTest: 1/1, 100% correct"; then
	pass "ZoneOwnerLiveTest 1/1 (take, renew, moved, the stale epoch's unit rolled back, lapse, renewer, release, era)"
else
	fail "ZoneOwnerLiveTest did not pass:"
	tr '\r' '\n' <"$log" | grep -A30 "ZoneOwnerLiveTest" | head -40
fi
if tr '\r' '\n' <"$log" | grep -qE "^ZoneOwnerTest: [0-9]+/[0-9]+, 100% correct"; then
	pass "ZoneOwnerTest (scripted)"
else
	fail "ZoneOwnerTest"
fi
exit $failed
