#!/usr/bin/env bash
# Step 5 slice W5-4b live DB check (docs/server/world-ha.md 4.1-4.3, 5.6, 5.8): WorldClearsLiveTest, world's clears,
# bazaar rule, housekeeping, cold-start request, mail key save and intents against a real MariaDB, in a test schema.
#
#   SQL='docker exec -i <db-container> mariadb -uroot -p<pass>' utils/world_ha/smoke/w5_4b_db.sh WORKTREE
#
#   WORKTREE   the worktree whose build/bin/tests runs (as hst-build-wt names it; /src/.worktrees/WORKTREE in the
#              server container); build `tests` there first
#   SQL        runs SQL from its stdin as a DB user that may CREATE DATABASE and GRANT (never printed). Used only to
#              make the test schema (with empty copies of the player schema's character_data and character_bind),
#              grant eqemu_config.json's user on it, and drop it at the end
#   TEST_SCHEMA  the schema (default hs_test_w5_4b); it must not exist yet, and is dropped on exit
#   SERVER_CONTAINER  default hailstorm-server
#
# The test connects with /server/eqemu_config.json's host, user and password and selects TEST_SCHEMA. It makes its own
# hs_character_online, hs_holders, hs_counters and minimal group, raid, guild, trader and buyer tables. No table of
# the player schema is read or written (its two tables are copied empty, by structure only).
#
# Checks (WorldClearsLiveTest, 1 test): the online set is live holders' leases (heartbeat inside holder_dead_s, so
# stale leases inside the grace are kept), transit rows not expired and reported characters; groups, raids, guild
# flags, trader and buyer rows of everyone else go, a group with one online player stays whole; the bazaar link-loss
# rule keeps every character with a lease row; housekeeping expires transit rows, holders dead 300 s and restarted
# holders' old epochs, and spares a lease retaken in between; the cold-start request is taken once and only while
# fresh; a zone save keeps the mail key world set; go-home and login intents move the character and clear its group.
set -u
[ $# -ge 1 ] && [ -n "${SQL:-}" ] || { sed -n '5,15p' "$0"; exit 2; }
wt=$1
server=${SERVER_CONTAINER:-hailstorm-server}
schema=${TEST_SCHEMA:-hs_test_w5_4b}
bin=/src/.worktrees/$wt/build/bin/tests
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }

[[ $schema =~ ^[A-Za-z0-9_]+$ ]] || { echo "TEST_SCHEMA must be letters, digits and _"; exit 2; }
docker exec "$server" test -x "$bin" || { echo "no $bin in $server: build tests in worktree $wt first"; exit 2; }
db_user=$(docker exec "$server" sh -c 'jq -r .server.database.username /server/eqemu_config.json')
player_db=$(docker exec "$server" sh -c 'jq -r .server.database.db /server/eqemu_config.json')
[[ $player_db =~ ^[A-Za-z0-9_]+$ ]] || { echo "cannot read the player DB name from /server/eqemu_config.json"; exit 2; }
[ -n "$db_user" ] && [ "$db_user" != null ] || { echo "cannot read the DB user from /server/eqemu_config.json"; exit 2; }
[ -z "$(sql "SHOW DATABASES LIKE '$schema'")" ] || { echo "schema $schema exists already: pick another TEST_SCHEMA"; exit 2; }

log=$(mktemp)
cleanup() {
	sql "DROP DATABASE IF EXISTS \`$schema\`" && echo "clean-up: schema $schema dropped"
	rm -f "$log"
}
trap cleanup EXIT

sql "CREATE DATABASE \`$schema\`" || { echo "could not create $schema"; exit 1; }
for t in character_data character_bind; do
	sql "CREATE TABLE \`$schema\`.\`$t\` LIKE \`$player_db\`.\`$t\`" || { echo "could not copy $t's structure"; exit 1; }
done
hosts=$(sql "SELECT host FROM mysql.user WHERE user = '$db_user'")
[ -n "$hosts" ] || { echo "no DB account for the config's user"; exit 1; }
while read -r h; do
	sql "GRANT ALL ON \`$schema\`.* TO '$db_user'@'$h'" || { echo "grant failed"; exit 1; }
done <<<"$hosts"

docker exec -e HS_TEST_DB=1 -e HS_TEST_DB_SCHEMA="$schema" "$server" sh -c "cd /server && $bin" >"$log" 2>&1
grep -q "WorldClearsLiveTest: skipped" "$log" && fail "WorldClearsLiveTest was skipped (HS_TEST_DB / HS_TEST_DB_SCHEMA not seen?)"
grep -q "mail key and intent checks skipped" "$log" && fail "character_data/character_bind were not in the test schema"
if tr '\r' '\n' <"$log" | grep -qE "^WorldClearsLiveTest: 1/1, 100% correct"; then
	pass "WorldClearsLiveTest 1/1 (online set, precise clears, bazaar rule, housekeeping, cold request, mail key, intents)"
else
	grep -B1 -A12 -E "Suite: +WorldClearsLiveTest" "$log" | head -80
	fail "WorldClearsLiveTest"
fi
if tr '\r' '\n' <"$log" | grep -qE "^WorldClearsTest: [0-9]+/[0-9]+, 100% correct"; then
	pass "WorldClearsTest"
else
	fail "WorldClearsTest"
fi
tr '\r' '\n' <"$log" | grep -E "^WorldClears" | tail -4
exit $failed
