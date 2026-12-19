#!/usr/bin/env bash
# Poison and audit, slice W5-5d live check (docs/server/world-ha.md 6.5, 6.12, 16; step5-plan.md W5-5d): a player
# trade with the database paused mid-click under Hailstorm:UnitMode 3 and Hailstorm:LeaseMode 2. The unit that runs
# while the DB does not answer fails (the zone connection's 10 s read timeout), both traders are poisoned and kicked,
# neither inventory nor the coin changed from before the trade, and one hs_audit_log row records what the unit tried
# to move. Then (with BUSY_MERCHANT) the busy refusal: with the DB paused and the heartbeat failed, a GM opening a
# merchant is told "The server is busy, try again in a moment." Afterwards UnitMode, LeaseMode and BusyRefusal go back.
# Run on the Docker host of the test server, with world and zones built from the W5-5d branch.
#
#   GM=user:pass:char BOTS_FILE=<file> SQL='docker exec -i <db> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/w5_5d_poison.sh HOST[:PORT]
#
#   GM          a GM of status 255 (#rules setdb, #reload rules global), not one of the traders. Never printed
#   BOTS_FILE   "account:password:character" lines ('#' comments); lines 1 and 2 are the pair, camped next to each
#               other in one zone, line 1 with a tradeable item in a general slot (utils/world_ha/load_setup.sh
#               prepare makes them so). Never printed
#   SQL         runs SQL on its stdin against the player DB (never printed)
#   DB_CONTAINER   the MariaDB container paused with docker pause (default hailstorm-db)
#   HSC_CONTAINER  the server container (default hailstorm-server); zone logs /server/logs/zone/*.log
#   LOGS_DB     the schema of hs_audit_log when it is not the one SQL reaches (the logs DB, databases.md)
#   CONTENT_DB  the schema of `items` when it is not the player DB (the food and drink ids, as w5_5c_trades.sh)
#   PAUSE_AFTER_MS  how long after the giver's trade window opened the DB is paused (default 1000: after the item
#               went into the window, before the giver presses Trade 3 s after it opened)
#   PAUSE_S     how long the DB stays paused (default 40: the read timeout is 10 s, and the connector may try a read
#               more than once)
#   BUSY_MERCHANT, BUSY_ZONE   text in the name of a merchant and the short name of its zone: the busy-refusal phase
#               runs with the GM there (it moves with #goto; it is zoned to BUSY_ZONE first). Not set: skipped
#   FINAL_UNIT_MODE  Hailstorm:UnitMode at the end, also after a failure or Ctrl-C (default 0)
#   FINAL_LEASE_MODE Hailstorm:LeaseMode at the end (default: its value at the start, else 0)
#   W55D_LOGS   where the probe logs and the zone log excerpt are copied (default /tmp/w5_5d_poison)
#
# Checks (PASS/FAIL; exit 1 if any failed):
#   1. Hailstorm:UnitMode 3, Hailstorm:LeaseMode 2 and Hailstorm:BusyRefusal false set and reloaded (the backstop is
#      what is tested in phase A: with the refusal on, a trade started after the heartbeat failed is refused instead)
#   2. the trade window opened and the DB was paused with it open
#   3. a unit of the pair failed while the DB was paused, and both traders were poisoned ("[units] Unit [...] failed
#      (...): characters [...] poisoned" naming each); the units named are reported (expected: OP_TradeAcceptClick)
#   4. both sessions ended ("Character [id] is no longer poisoned (its session ended)" for each): kicked, their
#      OnDisconnect and ~Client ran
#   5. items: every item id's rows and charges over the pair (every slot) as before; food and drink may only fall
#      (playprobe eats), as w5_5c_trades.sh check 5
#   6. no item instance (guid) in two rows
#   7. coin (carried, cursor, bank, in copper) exactly as before (no coin is offered in this trade)
#   8. one new hs_audit_log row (action unit.poison) whose target_key names both traders (waits up to 90 s: it is
#      written on the lease worker's connection after the DB answers again)
#   9. no live lease of the pair is left
#  10. (BUSY_MERCHANT) the GM's merchant request with the DB paused got "The server is busy", and the zone logged
#      "[units] Refused [merchant]"
#  11. the three rules are back (FINAL_UNIT_MODE, FINAL_LEASE_MODE, BusyRefusal true)
# Reported: whether the probes saw the kick message ("chat: Your last action could not be saved").
#
# The DB is always unpaused on exit (docker unpause in the cleanup, also after Ctrl-C).
set -u
[ $# -ge 1 ] && [ -n "${GM:-}" ] && [ -n "${BOTS_FILE:-}" ] && [ -n "${SQL:-}" ] || { sed -n '9,47p' "$0"; exit 2; }
host=$1
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
db_container=${DB_CONTAINER:-hailstorm-db}
pause_after_ms=${PAUSE_AFTER_MS:-1000}
pause_s=${PAUSE_S:-40}
final_unit=${FINAL_UNIT_MODE:-0}
logs=${W55D_LOGS:-/tmp/w5_5d_poison}
work=$(mktemp -d)
failed=0
paused=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }

# item_diff BEFORE AFTER FOOD: as w5_5c_trades.sh ("bad ..." lines are a lost or duplicated item, "eaten ..." food or
# drink that only fell)
item_diff() {
	awk -F'\t' '
		FILENAME == ARGV[1] { food[$1] = 1; next }
		FILENAME == ARGV[2] { br[$1] = $2 + 0; bc[$1] = $3 + 0; ids[$1] = 1; next }
		{ ar[$1] = $2 + 0; ac[$1] = $3 + 0; ids[$1] = 1 }
		END {
			for (id in ids) {
				r1 = br[id] + 0; r2 = ar[id] + 0; c1 = bc[id] + 0; c2 = ac[id] + 0
				if (r1 == r2 && c1 == c2) continue
				kind = (id in food) && r2 <= r1 && c2 <= c1 ? "eaten" : "bad"
				printf "%s %s rows %d -> %d, charges %d -> %d\n", kind, id, r1, r2, c1, c2
			}
		}' "$3" "$1" "$2" | sort -k1,1 -k2,2n
}

command -v "$probe" >/dev/null || [ -x "$probe" ] || { echo "playprobe not found (set PLAYPROBE)"; exit 2; }
docker inspect "$db_container" >/dev/null 2>&1 || { echo "no container $db_container (set DB_CONTAINER)"; exit 2; }
mapfile -t specs < <(grep -v '^[[:space:]]*#' "$BOTS_FILE" | grep -v '^[[:space:]]*$')
[ "${#specs[@]}" -ge 2 ] || { echo "BOTS_FILE needs 2 characters"; exit 2; }
user_of() { echo "${1%%:*}"; }
pass_of() { local s=${1#*:}; echo "${s%%:*}"; }
char_of() { local s=${1#*:}; echo "${s#*:}"; }
giver=${specs[0]} taker=${specs[1]}

ids=()
for spec in "$giver" "$taker"; do
	c=$(char_of "$spec")
	[[ $c =~ ^[A-Za-z]+$ ]] || { echo "the character names must be letters only"; exit 2; }
	id=$(sql "SELECT id FROM character_data WHERE name = '$c' AND deleted_at IS NULL")
	[[ $id =~ ^[0-9]+$ ]] || { echo "no character [$c] (or SQL cannot reach the player database)"; exit 2; }
	ids+=("$id")
done
idlist="${ids[0]},${ids[1]}"
content=${CONTENT_DB:+\`$CONTENT_DB\`.}
audit=${LOGS_DB:+\`$LOGS_DB\`.}hs_audit_log
sql "SELECT id FROM ${content}items WHERE itemtype IN (14, 15)" >"$work/food" || true
n=$(sql "SELECT COUNT(*) FROM $audit WHERE action = 'unit.poison'")
[[ $n =~ ^[0-9]+$ ]] || { echo "cannot read $audit through SQL (set LOGS_DB to the logs schema)"; exit 2; }
audit_before=$n

rule() { sql "SELECT rule_value FROM rule_values WHERE rule_name = '$1' ORDER BY ruleset_id LIMIT 1"; }
start_lease=$(rule Hailstorm:LeaseMode)
final_lease=${FINAL_LEASE_MODE:-${start_lease:-0}}

zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}

# set_modes UNIT LEASE BUSY: the three rules in the DB, reloaded in world and every zone, by the GM
set_modes() {
	local q="$work/modes$1$2$3.quest"
	printf '%s\n' "# W5-5d: Hailstorm:UnitMode $1, Hailstorm:LeaseMode $2, Hailstorm:BusyRefusal $3" \
		"say #rules setdb Hailstorm:UnitMode $1" "wait 2" "say #rules setdb Hailstorm:LeaseMode $2" "wait 2" \
		"say #rules setdb Hailstorm:BusyRefusal $3" "wait 2" "say #reload rules global" "wait 3" "camp" >"$q"
	timeout 210 stdbuf -oL "$probe" "$host" "$(user_of "$GM")" "$(pass_of "$GM")" --char "$(char_of "$GM")" \
		--seconds 60 --quest "$q" >"$work/modes$1$2$3.log" 2>&1
	[ "$(rule Hailstorm:UnitMode)" = "$1" ] && [ "$(rule Hailstorm:LeaseMode)" = "$2" ] &&
		[ "$(rule Hailstorm:BusyRefusal)" = "$3" ]
}

item_counts() {
	sql "SELECT item_id, COUNT(*), SUM(charges) FROM inventory WHERE character_id IN ($idlist) GROUP BY item_id ORDER BY item_id"
}
coin_total() {
	sql "SELECT SUM((platinum + platinum_bank + platinum_cursor) * 1000 + (gold + gold_bank + gold_cursor) * 100 +
	     (silver + silver_bank + silver_cursor) * 10 + copper + copper_bank + copper_cursor)
	     FROM character_currency WHERE id IN ($idlist)"
}
dup_guids() {
	sql "SELECT guid, COUNT(*) FROM inventory WHERE character_id IN ($idlist) AND guid <> 0 GROUP BY guid HAVING COUNT(*) > 1"
}
live_leases() {
	sql "SELECT COUNT(*) FROM hs_character_online c JOIN hs_holders h ON h.holder_id = c.holder_id AND h.epoch = c.holder_epoch
	     WHERE c.character_id IN ($idlist) AND c.state = 1 AND h.heartbeat_at > NOW(3) - INTERVAL 15 SECOND"
}
db_pause() { docker pause "$db_container" >/dev/null && paused=1; }
db_unpause() { [ "$paused" = 1 ] && docker unpause "$db_container" >/dev/null && paused=0; }

pids=()
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	db_unpause
	[ "$paused" = 1 ] && { echo "!! the DB is still paused: docker unpause $db_container"; code=1; }
	for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
	pkill -P $$ 2>/dev/null
	echo "== Hailstorm:UnitMode back to $final_unit, LeaseMode back to $final_lease, BusyRefusal back to true"
	sleep 5 # the zones reconnect after the pause
	if set_modes "$final_unit" "$final_lease" true; then
		pass "the rules are back (UnitMode $final_unit, LeaseMode $final_lease, BusyRefusal true)"
	else
		echo "!! set them by hand: #rules setdb Hailstorm:UnitMode $final_unit; #rules setdb Hailstorm:LeaseMode" \
			"$final_lease; #rules setdb Hailstorm:BusyRefusal true; #reload rules global"
		code=1
	fi
	mkdir -p "$logs" && cp -r "$work"/. "$logs"/ 2>/dev/null && echo "logs: $logs"
	rm -rf "$work"
	[ "$failed" = 1 ] && [ "$code" = 0 ] && code=1
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

echo "== before: $(char_of "$giver") gives, $(char_of "$taker") takes"
[ "$(live_leases)" = 0 ] || { echo "a trader is in game (a live lease): camp them first"; exit 2; }
item_counts >"$work/items.before"
coin_before=$(coin_total)
[ -s "$work/items.before" ] && [[ $coin_before =~ ^[0-9]+$ ]] || { echo "could not read the items or the coin"; exit 2; }

echo "== Hailstorm:UnitMode 3, Hailstorm:LeaseMode 2, Hailstorm:BusyRefusal false"
set_modes 3 2 false && pass "UnitMode 3, LeaseMode 2 and BusyRefusal false set and reloaded" ||
	{ fail "could not set the rules (see modes32false.log)"; exit 1; }

# ---- phase A: the trade with the DB paused mid-click ----
start=$(date +%s)
timeout 300 stdbuf -oL "$probe" "$host" "$(user_of "$taker")" "$(pass_of "$taker")" --char "$(char_of "$taker")" \
	--seconds 120 --trade-accept 1 >"$work/taker.log" 2>&1 &
pids+=($!)
sleep 4
timeout 300 stdbuf -oL "$probe" "$host" "$(user_of "$giver")" "$(pass_of "$giver")" --char "$(char_of "$giver")" \
	--seconds 120 --trade-with "$(char_of "$taker")" >"$work/giver.log" 2>&1 &
pids+=($!)
for i in $(seq 1 600); do
	grep -q 'SHOP: trade window open' "$work/giver.log" && break
	sleep 0.1
done
if grep -q 'SHOP: trade window open' "$work/giver.log"; then
	sleep "$(awk -v ms="$pause_after_ms" 'BEGIN { printf "%.3f", ms / 1000 }')"
	pause_t=$(date +%s)
	db_pause && pass "the trade window opened and the DB was paused ($db_container) with it open" ||
		fail "docker pause $db_container failed"
	sleep "$pause_s"
	db_unpause
	echo "   the DB answered again after ${pause_s} s"
else
	fail "the trade window never opened (see giver.log, taker.log)"
	pause_t=$(date +%s)
fi
wait "${pids[@]}" 2>/dev/null
pids=()
# the sessions end, the audit row is written by the lease worker after the DB answers
for i in $(seq 1 90); do
	n=$(sql "SELECT COUNT(*) FROM $audit WHERE action = 'unit.poison'")
	[[ $n =~ ^[0-9]+$ ]] && [ "$n" -gt "$audit_before" ] && [ "$(live_leases)" = 0 ] && break
	sleep 1
done
sleep 3
zone_logs_since "$start" >"$work/zone.log"

poison_lines=$(grep -E '\[units\] Unit \[[^]]*\] failed \(.*\): characters \[[0-9,]*\] poisoned' "$work/zone.log")
echo "$poison_lines" | sed -n 's/.*\[units\] Unit \[\([^]]*\)\] failed (\(.*\)): characters \[\([0-9,]*\)\].*/   unit [\1] failed (\2): poisoned [\3]/p'
both=1
for id in "${ids[@]}"; do
	echo "$poison_lines" | grep -qE "characters \[([0-9]+,)*$id(,[0-9]+)*\] poisoned" || both=0
done
[ -n "$poison_lines" ] && [ $both = 1 ] && pass "a unit failed with the DB paused and both traders were poisoned" ||
	fail "both traders were not poisoned (zone.log: $(echo "$poison_lines" | grep -c .) poison line(s))"

ended=1
for id in "${ids[@]}"; do
	grep -q "Character \[$id\] is no longer poisoned (its session ended)" "$work/zone.log" || ended=0
done
[ $ended = 1 ] && pass "both poisoned sessions ended (kicked; OnDisconnect and ~Client ran)" ||
	fail "a poisoned session did not end (no 'is no longer poisoned' line for it)"
for spec in "$giver" "$taker"; do
	f=$work/$([ "$spec" = "$giver" ] && echo giver || echo taker).log
	grep -q 'chat: Your last action could not be saved' "$f" &&
		echo "   $(char_of "$spec") saw the kick message" || echo "   $(char_of "$spec") did not see the kick message"
done

item_counts >"$work/items.after"
item_diff "$work/items.before" "$work/items.after" "$work/food" >"$work/items.diff"
grep '^eaten' "$work/items.diff" | sed 's/^/   /'
if [ -s "$work/items.after" ] && ! grep -q '^bad' "$work/items.diff"; then
	pass "items: every item id's rows and charges over the pair as before the trade"
else
	fail "items changed: $(grep '^bad' "$work/items.diff" | tr '\n' ';')"
fi
d=$(dup_guids)
[ -z "$d" ] && pass "no item instance (guid) in two rows" || fail "guids in two rows: $(echo "$d" | tr '\n' ' ')"
coin_after=$(coin_total)
[ "$coin_after" = "$coin_before" ] && pass "coin as before ($coin_after copper)" ||
	fail "coin $coin_before -> $coin_after copper"

rows=$(sql "SELECT target_key FROM $audit WHERE action = 'unit.poison' ORDER BY id DESC LIMIT $((n - audit_before))")
named=0
while IFS= read -r k; do
	[[ ",$k," == *",${ids[0]},"* ]] && [[ ",$k," == *",${ids[1]},"* ]] && named=1
done <<<"$rows"
echo "   $((n - audit_before)) new unit.poison row(s): $(echo "$rows" | tr '\n' ' ')"
[ "$((n - audit_before))" -ge 1 ] && [ $named = 1 ] && pass "an hs_audit_log row (unit.poison) names both traders" ||
	fail "no new unit.poison audit row naming both traders"
sql "SELECT \`before\` FROM $audit WHERE action = 'unit.poison' ORDER BY id DESC LIMIT 1" >"$work/audit.before.json"

for i in $(seq 1 30); do [ "$(live_leases)" = 0 ] && break; sleep 1; done
[ "$(live_leases)" = 0 ] && pass "no live lease of the pair is left" || fail "a trader still holds a live lease"

# ---- phase B: the busy refusal (owner answer 4.24) ----
if [ -n "${BUSY_MERCHANT:-}" ] && [ -n "${BUSY_ZONE:-}" ]; then
	echo "== busy refusal: Hailstorm:BusyRefusal true, the GM opens [$BUSY_MERCHANT] in $BUSY_ZONE with the DB paused"
	set_modes 3 2 true || fail "could not set BusyRefusal true"
	q=$work/busy.quest
	printf '%s\n' "# W5-5d: the busy refusal" "zone $BUSY_ZONE" "near $BUSY_MERCHANT" "wait 30" \
		"merchant $BUSY_MERCHANT" "wait 2" "expect-chat server is busy" "wait 20" "camp" >"$q"
	busy_t=$(date +%s)
	timeout 300 stdbuf -oL "$probe" "$host" "$(user_of "$GM")" "$(pass_of "$GM")" --char "$(char_of "$GM")" \
		--seconds 150 --quest "$q" >"$work/busy.log" 2>&1 &
	bp=$!
	pids+=($bp)
	# the pause comes 15 s after the GM's first zone-in: past a #zone to BUSY_ZONE and its zone-in writes, and the
	# #goto beside the merchant. The heartbeat fails within ~4 s of it (2 s beat, 2 s read timeout), well before the
	# merchant request, which comes 30 s after the GM stood beside the merchant
	for i in $(seq 1 1200); do
		grep -q 'zone: safe' "$work/busy.log" && break
		sleep 0.1
	done
	sleep 15
	db_pause || fail "docker pause $db_container failed"
	sleep 35
	db_unpause
	wait "$bp" 2>/dev/null
	pids=()
	sleep 3
	if grep -qi 'chat: The server is busy' "$work/busy.log" &&
		zone_logs_since "$busy_t" | grep -q '\[units\] Refused \[merchant\]'; then
		pass "the merchant request with the DB paused was refused: 'The server is busy'"
	else
		fail "no busy refusal (see busy.log; the GM may have been poisoned by a write during the pause instead)"
	fi
else
	echo "-- busy refusal skipped (set BUSY_MERCHANT and BUSY_ZONE)"
fi

exit $failed
