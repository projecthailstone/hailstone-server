#!/usr/bin/env bash
# Units fenced at commit, slice W5-5c live check (docs/server/world-ha.md 6.4, 16; step5-plan.md W5-5c): TRADES
# player trades by PAIRS playprobe pairs with Hailstorm:UnitMode 2 and Hailstorm:LeaseMode 2, a kill -9 of the zone
# process in the middle of a trade, and the item count over every pair's characters is the same before and after: no
# item duplicated or lost. Then UnitMode goes back to FINAL_UNIT_MODE (0, the default) and LeaseMode back to what it
# was. Run on the Docker host of the test server, with world and zones built from the W5-5c branch.
#
#   GM=user:pass:char BOTS_FILE=<file> SQL='docker exec -i <db> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/w5_5c_trades.sh HOST[:PORT]
#
#   GM          a GM of status 255 (#rules setdb, #reload rules global), not one of the traders. Never printed
#   BOTS_FILE   one "account:password:character" per line ('#' comments), 2*PAIRS lines, each its own account. Lines
#               2i and 2i+1 are pair i: both camped next to each other in one zone, each with a tradeable item in a
#               general slot and a few copper. Never printed
#   SQL         runs SQL on its stdin against the player DB (never printed): the item and coin counts, the leases, the
#               rules
#   PAIRS       trading pairs at once (default 10). TRADES / PAIRS rounds of SESSION_S + ~10 s each: 1,000 trades with
#               10 pairs is about an hour
#   TRADES      completed trades wanted (default 1000). A round is one trade: the giver (--trade-with) offers its first
#               tradeable general-slot item and 1 copper, the receiver (--trade-accept) offers 1 copper; the roles swap
#               every round, so the item goes back and forth
#   SESSION_S   each login's length (default 25)
#   KILL_AT     the completed-trade count at which the kill comes (default: random between 30% and 70% of TRADES). The
#               kill is a random 0-6 s after the count is reached, so it lands in a round, most often mid-trade
#   HSC_CONTAINER  the server container (default hailstorm-server); zone logs /server/logs/zone/*.log
#   FINAL_UNIT_MODE  Hailstorm:UnitMode at the end, also after a failure or Ctrl-C (default 0, the default)
#   FINAL_LEASE_MODE Hailstorm:LeaseMode at the end (default: its value in rule_values at the start, else 0)
#   W55C_LOGS   where the probe logs are copied at the end (default /tmp/w5_5c_trades)
#   MAX_S       wall-clock limit of the trading, from the start (default 7200). When it is hit the pairs and the killer
#               stop, check 2 fails, and the checks and the cleanup still run
#   MAX_UNFINISHED  a pair whose rounds failed this many times in a row stops all trading (default 30): the zone did
#               not come back or logins keep being refused. Same outcome as MAX_S
#   ZOMBIE      1 (default): the zombie phase below runs first; 0 skips it
#   CONTENT_DB  schema of `items` when it is not in the player DB SQL reaches (check 5 reads the food and drink ids)
#
#   utils/world_ha/smoke/w5_5c_trades.sh self-test   # check 5's item comparison on made-up counts (no server)
#
# utils/world_ha/load_setup.sh makes the traders (bots.txt, its first 2*PAIRS lines) and the GM (load.env)
#
# The killed process: the zone holder of a trader's live lease (hs_character_online -> hs_holders.pid), so it is the
# zone process the trades run in. The launcher (or world, for a dynamic zone) starts it again; logins in the next
# holder_dead_s (15 s) are refused ("still logged in elsewhere") and those rounds simply do not count.
#
# The zombie phase (ZOMBIE=1), before the trades, with pair 0: the fence must refuse a zone that lost its leases. Pair 0
# logs in for one trade; once both hold live leases of one zone, that zone process is frozen (kill -STOP), both
# characters' inventory and coin rows are read, both leases are taken by hand (holder_id set to "w5-5c-zombie", a
# holder with no hs_holders row, as if another zone had taken them over), and the process is let go (kill -CONT). The
# zone does not know: the trade, the autosaves and the logouts' final saves run in its memory, and every unit that
# writes for them must be rolled back by the fence. The hand-made rows are deleted afterwards (and in the cleanup).
#   Z1. the zone logged "[units] Unit [...] failed (fence: character <id> is no longer held by this session" for a
#       pair 0 character after the CONT
#   Z2. both characters' inventory (slot, item, charges, guid) and coin rows are exactly as they were at the freeze
#
# Checks (PASS/FAIL lines; exit 1 if any failed):
#   1. Hailstorm:UnitMode 2 and Hailstorm:LeaseMode 2 set (rule_values) and reloaded
#   2. TRADES trades completed (both probes logged "the trade ended"), some before and some after the kill
#   3. the kill: a zone process holding a trader's lease was killed with SIGKILL while trades ran
#   4. the fence ran: the zones' "[units] last 60s:" lines show fence checks above 0; after the kill a zone booted
#      with "[units] Fence on", or (the launcher gave the zone to an idle process) fence checks above 0 since the kill
#   5. items: for every item id, the count of rows and the sum of charges over all the pairs' characters (every slot:
#      worn, bags, cursor, bank, trade) are the same before and after: nothing duplicated or lost. Food and drink
#      (items.itemtype 14 and 15) may only fall: playprobe eats and drinks when its character is hungry or thirsty
#      (an eaten charge, or the stack's row when the last goes); what was eaten is reported. They must never grow.
#      That is only sound if no trade moves food or drink, so the run refuses to start (exit 2) when a trader has
#      food or drink directly in a general slot, where --trade-with may offer it (load_setup.sh puts it in a bag)
#   6. no item instance (inventory.guid, non-zero) is in two rows
#   7. coin (platinum, gold, silver, copper on hand, cursor and bank, in copper) did not grow. It may fall by the
#      coin that sat in an open trade window at the kill: stock EQEmu takes offered coin out of the purse and saves
#      the purse at the offer (Client::OPMoveCoin's SaveCurrency), so coin in a window dies with the process. Reported
#   8. no live lease of a trader is left after the last logout (each logout released its lease)
#   9. Hailstorm:UnitMode is FINAL_UNIT_MODE and Hailstorm:LeaseMode FINAL_LEASE_MODE again (rule_values)
# Reported: units rolled back by the fence (each with its reason; the zombie phase's are expected, the kill -9 adds
# none: the dead process writes nothing more), refused logins, rounds that did not finish, an early stop (MAX_S,
# MAX_UNFINISHED).
set -u
# item_diff BEFORE AFTER FOOD: compares two "item_id<TAB>rows<TAB>charges" files (item_counts) and prints one line per
# item id that changed: "bad ID rows R1 -> R2, charges C1 -> C2" for a change that is a lost or duplicated item, "eaten
# ID ..." for food or drink (an id in the file FOOD, one per line) that only fell. An id missing on one side counts 0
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

item_self_test() {
	local tmp failed=0 out
	tmp=$(mktemp -d)
	t() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: got '$2', want '$3'"; failed=1; fi; }
	printf '13006\n13008\n' >"$tmp/food"
	printf '5013\t20\t20\n13006\t20\t400\n13008\t20\t400\n' >"$tmp/before"
	printf '5013\t20\t20\n13006\t20\t400\n13008\t20\t400\n' >"$tmp/after"
	t "nothing changed" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" ""
	printf '5013\t20\t20\n13006\t19\t371\n13008\t20\t388\n' >"$tmp/after"
	out=$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")
	t "food and drink eaten" "$out" "$(printf 'eaten 13006 rows 20 -> 19, charges 400 -> 371\neaten 13008 rows 20 -> 20, charges 400 -> 388')"
	t "eaten is no failure" "$(echo "$out" | grep -c '^bad')" 0
	printf '5013\t19\t19\n13006\t20\t400\n13008\t20\t400\n' >"$tmp/after"
	t "a lost trade item" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "bad 5013 rows 20 -> 19, charges 20 -> 19"
	printf '5013\t21\t21\n13006\t20\t400\n13008\t20\t400\n' >"$tmp/after"
	t "a duplicated trade item" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "bad 5013 rows 20 -> 21, charges 20 -> 21"
	printf '5013\t20\t20\n13006\t20\t401\n13008\t20\t400\n' >"$tmp/after"
	t "food that grew" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "bad 13006 rows 20 -> 20, charges 400 -> 401"
	printf '5013\t20\t20\n13006\t21\t390\n13008\t20\t400\n' >"$tmp/after"
	t "food in more rows (a split stack: a duplicate)" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "bad 13006 rows 20 -> 21, charges 400 -> 390"
	printf '5013\t20\t20\n13008\t20\t400\n' >"$tmp/after"
	t "food all eaten (no row left)" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "eaten 13006 rows 20 -> 0, charges 400 -> 0"
	printf '5013\t20\t20\n13006\t20\t400\n13008\t20\t400\n77\t1\t1\n' >"$tmp/after"
	t "a new item id" "$(item_diff "$tmp/before" "$tmp/after" "$tmp/food")" "bad 77 rows 0 -> 1, charges 0 -> 1"
	printf '13006\t19\t371\n13008\t20\t400\n' >"$tmp/after"
	t "no food list: everything counts" "$(item_diff "$tmp/before" "$tmp/after" /dev/null | cut -d' ' -f1-2 | tr '\n' ' ')" "bad 5013 bad 13006 "
	rm -rf "$tmp"
	[ $failed = 0 ] && echo "self-test: all passed" || echo "self-test: FAILED"
	return $failed
}
[ "${1:-}" = self-test ] && { item_self_test; exit $?; }

[ $# -ge 1 ] && [ -n "${GM:-}" ] && [ -n "${BOTS_FILE:-}" ] && [ -n "${SQL:-}" ] || { sed -n '7,39p' "$0"; exit 2; }
host=$1
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
pairs=${PAIRS:-10}
trades=${TRADES:-1000}
session=${SESSION_S:-25}
final_unit=${FINAL_UNIT_MODE:-0}
max_s=${MAX_S:-7200}
max_unfinished=${MAX_UNFINISHED:-30}
zombie=${ZOMBIE:-1}
logs=${W55C_LOGS:-/tmp/w5_5c_trades}
work=$(mktemp -d)
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }

command -v "$probe" >/dev/null || [ -x "$probe" ] || { echo "playprobe not found (set PLAYPROBE)"; exit 2; }
mapfile -t specs < <(grep -v '^[[:space:]]*#' "$BOTS_FILE" | grep -v '^[[:space:]]*$')
[ "${#specs[@]}" -ge $((2 * pairs)) ] || { echo "BOTS_FILE has ${#specs[@]} characters, PAIRS $pairs needs $((2 * pairs))"; exit 2; }
kill_at=${KILL_AT:-$((trades * 3 / 10 + RANDOM % (trades * 4 / 10 + 1)))}

user_of() { echo "${1%%:*}"; }
pass_of() { local s=${1#*:}; echo "${s%%:*}"; }
char_of() { local s=${1#*:}; echo "${s#*:}"; }

# the characters' ids
ids=()
for ((i = 0; i < 2 * pairs; i++)); do
	c=$(char_of "${specs[$i]}")
	[[ $c =~ ^[A-Za-z]+$ ]] || { echo "line $((i + 1)) of BOTS_FILE: the character name must be letters only"; exit 2; }
	id=$(sql "SELECT id FROM character_data WHERE name = '$c' AND deleted_at IS NULL")
	[[ $id =~ ^[0-9]+$ ]] || { echo "no character [$c] (or SQL cannot reach the player database)"; exit 2; }
	ids+=("$id")
done
idlist=$(IFS=,; echo "${ids[*]}")

# items.itemtype must be readable for check 5 (the food and drink ids)
content=${CONTENT_DB:+\`$CONTENT_DB\`.}
n=$(sql "SELECT COUNT(*) FROM ${content}items WHERE itemtype IN (14, 15)")
[[ $n =~ ^[0-9]+$ ]] || { echo "cannot read ${content}items through SQL (set CONTENT_DB to the content schema)"; exit 2; }
# check 5 lets food and drink fall (eaten), so none may be tradeable: --trade-with offers the first droppable non-bag
# item of the general slots (23-32), also on a retry after a trade whose commit went uncounted. Food in a bag is safe
n=$(sql "SELECT COUNT(*) FROM inventory v JOIN ${content}items i ON i.id = v.item_id
	WHERE v.character_id IN ($idlist) AND v.slot_id BETWEEN 23 AND 32 AND i.itemtype IN (14, 15)")
[ "$n" = 0 ] || { echo "${n:-?} food or drink rows lie in the traders' general slots, where a trade may move them" \
	"(check 5 would count one lost in the kill as eaten): put them in a bag (utils/world_ha/load_setup.sh prepare)"; exit 2; }

rule() { sql "SELECT rule_value FROM rule_values WHERE rule_name = '$1' ORDER BY ruleset_id LIMIT 1"; }
start_lease=$(rule Hailstorm:LeaseMode)
final_lease=${FINAL_LEASE_MODE:-${start_lease:-0}}

zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}

# set_modes UNIT LEASE: both rules in the DB, reloaded in world and every zone, by the GM
set_modes() {
	local q="$work/modes$1$2.quest"
	printf '%s\n' "# W5-5c: Hailstorm:UnitMode $1, Hailstorm:LeaseMode $2, reloaded in world and every zone" \
		"say #rules setdb Hailstorm:UnitMode $1" "wait 2" "say #rules setdb Hailstorm:LeaseMode $2" "wait 2" \
		"say #reload rules global" "wait 3" "camp" >"$q"
	timeout 210 stdbuf -oL "$probe" "$host" "$(user_of "$GM")" "$(pass_of "$GM")" --char "$(char_of "$GM")" \
		--seconds 60 --quest "$q" >"$work/modes$1$2.log" 2>&1
	[ "$(rule Hailstorm:UnitMode)" = "$1" ] && [ "$(rule Hailstorm:LeaseMode)" = "$2" ]
}

# item_counts: "item_id rows charges" per item id over the pairs' characters; coin: total copper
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

pids=()
zombie_pid=
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
	pkill -P $$ 2>/dev/null
	# the zombie phase: never leave the zone frozen or the hand-made lease rows behind
	[ -n "$zombie_pid" ] && docker exec "$container" kill -CONT "$zombie_pid" 2>/dev/null
	sql "DELETE FROM hs_character_online WHERE holder_id = 'w5-5c-zombie'" >/dev/null
	echo "== Hailstorm:UnitMode back to $final_unit, Hailstorm:LeaseMode back to $final_lease"
	if set_modes "$final_unit" "$final_lease"; then
		pass "Hailstorm:UnitMode $final_unit and Hailstorm:LeaseMode $final_lease again"
	else
		echo "!! set them by hand: #rules setdb Hailstorm:UnitMode $final_unit; #rules setdb Hailstorm:LeaseMode $final_lease;" \
			"#reload rules global"
		code=1
	fi
	mkdir -p "$logs" && cp -r "$work"/. "$logs"/ 2>/dev/null && echo "logs: $logs"
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

echo "== before: $((2 * pairs)) characters, $trades trades, the kill at trade $kill_at"
[ "$(live_leases)" = 0 ] || { echo "a trader is in game (a live lease): camp them all first"; exit 2; }
item_counts >"$work/items.before"
coin_before=$(coin_total)
[ -s "$work/items.before" ] && [[ $coin_before =~ ^[0-9]+$ ]] || { echo "could not read the items or the coin"; exit 2; }
echo "   $(wc -l <"$work/items.before") item ids, $coin_before copper"

start=$(date +%s)
echo "== Hailstorm:UnitMode 2, Hailstorm:LeaseMode 2"
set_modes 2 2 && pass "Hailstorm:UnitMode 2 and Hailstorm:LeaseMode 2 set and reloaded" ||
	{ fail "could not set the modes (see modes22.log)"; exit 1; }

# ---- the zombie phase: pair 0's zone loses its leases while frozen; the fence must refuse what it writes after ----
char_rows() { # $1: character ids
	sql "SELECT character_id, slot_id, item_id, charges, guid FROM inventory WHERE character_id IN ($1)
	     ORDER BY character_id, slot_id"
	sql "SELECT * FROM character_currency WHERE id IN ($1) ORDER BY id"
}
zombie_phase() {
	local a=${specs[0]} b=${specs[1]} za=${ids[0]} zb=${ids[1]} row pid holder cont_t i
	echo "== zombie: $(char_of "$a") and $(char_of "$b") lose their leases while their zone is frozen"
	timeout $((session + 150)) stdbuf -oL "$probe" "$host" "$(user_of "$b")" "$(pass_of "$b")" --char "$(char_of "$b")" \
		--seconds $((session + 20)) --trade-accept 1 --trade-coin 1 >"$work/zombie.take.log" 2>&1 &
	local tp=$!
	sleep 4
	timeout $((session + 150)) stdbuf -oL "$probe" "$host" "$(user_of "$a")" "$(pass_of "$a")" --char "$(char_of "$a")" \
		--seconds "$session" --trade-with "$(char_of "$b")" --trade-coin 1 >"$work/zombie.give.log" 2>&1 &
	local gp=$!
	for i in $(seq 1 60); do # both in game, live leases of one zone process
		row=$(sql "SELECT MIN(h.pid), MIN(h.holder_id), COUNT(*), COUNT(DISTINCT h.holder_id) FROM hs_character_online c
		           JOIN hs_holders h ON h.holder_id = c.holder_id AND h.epoch = c.holder_epoch
		           WHERE c.character_id IN ($za, $zb) AND c.state = 1 AND h.kind = 2
		           AND h.heartbeat_at > NOW(3) - INTERVAL 5 SECOND")
		[ "$(cut -f3 <<<"$row")" = 2 ] && [ "$(cut -f4 <<<"$row")" = 1 ] && break
		row=
		sleep 0.5
	done
	pid=$(cut -f1 <<<"$row") holder=$(cut -f2 <<<"$row")
	if ! [[ $pid =~ ^[0-9]+$ ]]; then
		fail "zombie: pair 0 never held two live leases of one zone (see zombie.*.log)"
		wait "$tp" "$gp"
		return
	fi
	docker exec "$container" kill -STOP "$pid" || { fail "zombie: kill -STOP $pid failed"; wait "$tp" "$gp"; return; }
	zombie_pid=$pid
	char_rows "$za,$zb" >"$work/zombie.frozen"
	sql "UPDATE hs_character_online SET holder_id = 'w5-5c-zombie' WHERE character_id IN ($za, $zb) AND state = 1
	     AND holder_id = '$holder'; SELECT ROW_COUNT()" >"$work/zombie.taken"
	sleep 2
	cont_t=$(date +%s)
	docker exec "$container" kill -CONT "$pid"
	zombie_pid=
	echo "   zone process $pid ($holder) frozen, $(tail -1 "$work/zombie.taken") lease(s) taken by hand, let go"
	[ "$(tail -1 "$work/zombie.taken")" = 2 ] || fail "zombie: the hand-made take changed $(tail -1 "$work/zombie.taken") rows, not 2"
	wait "$tp" "$gp"
	sleep 10 # the logouts' final units
	grep -q 'SHOP: the trade ended' "$work/zombie.give.log" && echo "   the trade ended in the zone's memory"
	zone_logs_since "$cont_t" >"$work/zombie.zone.log"
	local refused
	refused=$(grep -cE "failed \(fence: character ($za|$zb) is no longer held by this session" "$work/zombie.zone.log")
	[ "$refused" -gt 0 ] && pass "zombie: the fence rolled back $refused unit(s) of the zone that lost the leases" ||
		fail "zombie: no unit of pair 0 was rolled back by the fence after the leases were taken"
	char_rows "$za,$zb" >"$work/zombie.after"
	if [ -s "$work/zombie.frozen" ] && diff "$work/zombie.frozen" "$work/zombie.after" >"$work/zombie.diff"; then
		pass "zombie: pair 0's inventory and coin rows are as they were at the freeze"
	else
		fail "zombie: pair 0's rows changed after their leases were taken (< frozen, > after):"
		head -20 "$work/zombie.diff"
	fi
	sql "DELETE FROM hs_character_online WHERE holder_id = 'w5-5c-zombie'" >/dev/null
}
[ "$zombie" = 1 ] && zombie_phase

: >"$work/done"
done_count() { wc -l <"$work/done"; }
deadline=$((start + max_s))
# all trading stops when the wall-clock limit is hit or a pair keeps failing (the reason is in $work/stop)
stopped() {
	[ -e "$work/stop" ] && return 0
	if [ "$(date +%s)" -ge "$deadline" ]; then
		echo "MAX_S ($max_s s) reached" >"$work/stop"
		return 0
	fi
	return 1
}

# pair P: rounds until TRADES are done; the giver alternates
pair() {
	local p=$1 a=${specs[$((2 * $1))]} b=${specs[$((2 * $1 + 1))]} r=0 giver taker gl tl miss=0
	while [ "$(done_count)" -lt "$trades" ] && ! stopped; do
		if ((r % 2 == 0)); then giver=$a taker=$b; else giver=$b taker=$a; fi
		gl="$work/p$p.r$r.give.log" tl="$work/p$p.r$r.take.log"
		timeout $((session + 120)) stdbuf -oL "$probe" "$host" "$(user_of "$taker")" "$(pass_of "$taker")" \
			--char "$(char_of "$taker")" --seconds "$session" --trade-accept 1 --trade-coin 1 >"$tl" 2>&1 &
		local tp=$!
		sleep 4
		timeout $((session + 120)) stdbuf -oL "$probe" "$host" "$(user_of "$giver")" "$(pass_of "$giver")" \
			--char "$(char_of "$giver")" --seconds "$session" --trade-with "$(char_of "$taker")" --trade-coin 1 >"$gl" 2>&1
		wait "$tp"
		if grep -q 'SHOP: the trade ended' "$gl" && grep -q 'SHOP: the trade ended' "$tl"; then
			echo "$p $r $(date +%s)" >>"$work/done"
			r=$((r + 1)) # the item moved: swap the roles
			miss=0
		else
			echo "$p $r $(date +%s)" >>"$work/unfinished"
			miss=$((miss + 1))
			if [ "$miss" -ge "$max_unfinished" ]; then
				echo "pair $p: $miss rounds in a row did not finish" >>"$work/stop"
				break
			fi
			sleep 5 # a refused login (a dead holder's lease) or a zone restarting: try the same direction again
		fi
		sleep 2
	done
}

# the kill: once KILL_AT trades are done, a random 0-6 s later, SIGKILL the zone holding a trader's live lease
killer() {
	while [ "$(done_count)" -lt "$kill_at" ]; do
		stopped && { echo "trading stopped before the kill: $(head -1 "$work/stop")" >"$work/kill"; return; }
		sleep 1
	done
	sleep $((RANDOM % 7))
	local row pid holder
	for _ in $(seq 1 30); do
		row=$(sql "SELECT h.pid, h.holder_id FROM hs_character_online c JOIN hs_holders h ON h.holder_id = c.holder_id
		           AND h.epoch = c.holder_epoch WHERE c.character_id IN ($idlist) AND c.state = 1 AND h.kind = 2
		           AND h.heartbeat_at > NOW(3) - INTERVAL 5 SECOND LIMIT 1")
		[ -n "$row" ] && break
		sleep 1
	done
	pid=$(cut -f1 <<<"$row") holder=$(cut -f2 <<<"$row")
	[[ $pid =~ ^[0-9]+$ ]] || { echo "no live zone lease to kill" >"$work/kill"; return; }
	if docker exec "$container" kill -9 "$pid"; then
		printf '%s\t%s\t%s\t%s\n' "$pid" "$holder" "$(done_count)" "$(date +%s)" >"$work/kill"
		echo "   kill -9 of zone process $pid ($holder) after $(done_count) trades"
	else
		echo "kill of $pid failed" >"$work/kill"
	fi
}

echo "== $pairs pairs trading"
killer &
pids+=($!)
for ((i = 0; i < pairs; i++)); do
	pair "$i" &
	pids+=($!)
	sleep 1
done
wait "${pids[@]}" 2>/dev/null
pids=()

echo "== after the last trade: waiting for every trader's lease to be released"
for _ in $(seq 1 60); do
	[ "$(live_leases)" = 0 ] && break
	sleep 2
done
[ "$(live_leases)" = 0 ] && pass "no trader holds a live lease after the last logout" ||
	fail "$(live_leases) trader(s) still hold a live lease 120 s after the last logout"

echo "== results"
n=$(done_count)
[ "$n" -ge "$trades" ] && pass "$n trades completed" || fail "only $n of $trades trades completed"
[ -e "$work/stop" ] && echo "   trading stopped early: $(head -1 "$work/stop")"
if [ -f "$work/kill" ] && [[ $(cut -f1 "$work/kill") =~ ^[0-9]+$ ]]; then
	kill_t=$(cut -f4 "$work/kill")
	before_kill=$(awk -v t="$kill_t" '$3 < t' "$work/done" | wc -l)
	after_kill=$(awk -v t="$kill_t" '$3 > t + 1' "$work/done" | wc -l)
	pass "kill -9 of zone process $(cut -f1 "$work/kill") ($(cut -f2 "$work/kill")) with trades running"
	[ "$before_kill" -gt 0 ] && [ "$after_kill" -gt 0 ] && pass "$before_kill trades before the kill, $after_kill after it" ||
		fail "trades before the kill $before_kill, after it $after_kill"
else
	fail "no kill: $(cat "$work/kill" 2>/dev/null)"
	kill_t=$start
fi
echo "   rounds that did not finish (refused logins, the restart): $(wc -l <"$work/unfinished" 2>/dev/null || echo 0)"

zone_logs_since "$start" >"$work/zone.log"
checks=$(grep -o 'fence checks [0-9]*' "$work/zone.log" | awk '{ s += $3 } END { print s + 0 }')
fence_rb=$(grep -o 'rolled back by the fence [0-9]*' "$work/zone.log" | awk '{ s += $NF } END { print s + 0 }')
[ "$checks" -gt 0 ] && pass "the fence ran: $checks participant checks in the [units] summaries" ||
	fail "no fence checks in the zones' [units] summaries: is the zone built from W5-5c, and UnitMode 2 reloaded?"
# The zone that serves the traders after the kill: a process booted after it logs "Fence on" (in its file log only when
# it boots the zone itself), or the launcher gave the zone to an idle process booted before the kill, whose
# [units] summaries since then show fence checks (the fence reads the rule at each commit)
after_checks=$(zone_logs_since "$kill_t" | grep -o 'fence checks [0-9]*' | awk '{ s += $3 } END { print s + 0 }')
if zone_logs_since "$kill_t" | grep -q '\[units\] Fence on'; then
	pass "a zone booted after the kill with the fence on"
elif [ "$after_checks" -gt 0 ]; then
	pass "the fence ran after the kill: $after_checks participant checks in the zones' [units] summaries since then"
else
	fail "no zone logged \"[units] Fence on\" or fence checks after the kill (did the killed zone come back?)"
fi
echo "   units rolled back by the fence: $fence_rb"
grep -o '\[units\] Unit \[[^]]*\] failed (fence: .*' "$work/zone.log" | sort | uniq -c | sort -rn | head -10
echo "   refused logins: $(grep -c 'refused after' "$work/zone.log")"

item_counts >"$work/items.after"
diff "$work/items.before" "$work/items.after" >"$work/items.diff"
all_ids=$(cut -f1 "$work/items.before" "$work/items.after" | grep -E '^[0-9]+$' | sort -un | paste -sd,)
sql "SELECT id FROM ${content}items WHERE id IN (${all_ids:-0}) AND itemtype IN (14, 15)" >"$work/food_ids"
item_diff "$work/items.before" "$work/items.after" "$work/food_ids" >"$work/items.changes"
if ! grep -q '^bad' "$work/items.changes"; then
	pass "items: every item id has the same rows and charges over the $((2 * pairs)) characters ($(wc -l <"$work/items.after") ids), food and drink only eaten"
else
	fail "items changed (food and drink that only fell are not counted):"
	grep '^bad' "$work/items.changes" | head -20
fi
eaten=$(grep '^eaten' "$work/items.changes" | sed 's/.*charges \([0-9]*\) -> \([0-9]*\)/\1 \2/' | awk '{ s += $1 - $2 } END { print s + 0 }')
echo "   food and drink eaten (charges): $eaten over $(grep -c '^eaten' "$work/items.changes") item ids"
grep '^eaten' "$work/items.changes" | sed 's/^eaten /     /' | head -10
d=$(dup_guids)
[ -z "$d" ] && pass "no item instance (guid) is in two rows" || { fail "item instances in two rows:"; echo "$d" | head; }
coin_after=$(coin_total)
if [[ $coin_after =~ ^[0-9]+$ ]] && [ "$coin_after" -le "$coin_before" ]; then
	pass "coin did not grow: $coin_before copper before, $coin_after after (lost in open trade windows at the kill: $((coin_before - coin_after)))"
else
	fail "coin grew or could not be read: $coin_before copper before, ${coin_after:-?} after"
fi
exit $failed
