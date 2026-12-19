#!/usr/bin/env bash
# Units, slice W5-5b live check (docs/server/world-ha.md 6, 16; step5-plan.md W5-5b): BOTS playprobe sessions for
# DURATION_S with Hailstorm:UnitMode 1, then UnitMode back to FINAL_MODE (0, the default). Run on the Docker host of
# the test server, with world and zones built from the W5-5b branch.
#
#   GM=user:pass:char BOTS_FILE=<file> MERCHANT=<text> BUY_ITEM=<text> \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/w5_5b_units.sh HOST[:PORT]
#
#   GM          a GM of status 255 (#rules setdb, #reload rules global). Never printed
#   BOTS_FILE   one "account:password:character" per line ('#' comments), at least BOTS lines, each its own account,
#               the characters camped in ZONE near MERCHANT with some platinum and an item to trade in a general slot.
#               Never printed
#   BOTS        how many sessions play at once (default 30)
#   DURATION_S  how long (default 3600)
#   SESSION_S   each login's length (default 330: more than the autosave's 300 s, so every session autosaves once)
#   MERCHANT    text in the name of a merchant in ZONE; BUY_ITEM text of an item it sells cheaply
#   HANDIN_NPC, HANDIN_ITEM   optional: an NPC and an item id the hand-in bots give it (a quest hand-in)
#   FIGHT_LEVEL optional: the fighters' --fight-nearest level (default 5)
#   ZONE        the zone the characters are in (default: whatever they are camped in; used only for the report)
#   SQL         optional: runs SQL on its stdin against the player DB (never printed). With it, open transactions
#               are sampled every 30 s from information_schema.innodb_trx: one older than 30 s is a FAIL (a unit that
#               never committed)
#   HSC_CONTAINER  the server container (default hailstorm-server); the zones' logs are /server/logs/zone/*.log
#   FINAL_MODE  Hailstorm:UnitMode left in the DB at the end, also after a failure or Ctrl-C (default 0)
#   UNIT_MODE   Hailstorm:UnitMode during the run: 1 (default) or 2 (W5-5d's corpse check: the fence on, so a corpse
#               save that only the catch-all covered would be fenced as the tick's; check 3b must still pass)
#   W55B_LOGS   where the probe logs are copied at the end (default /tmp/w5_5b_units)
#   utils/world_ha/load_setup.sh makes BOTS_FILE and the GM, and sets MERCHANT, BUY_ITEM and ZONE (its load.env)
#
# Roles, by line number in BOTS_FILE (each bot loops its role, one login per SESSION_S, until DURATION_S ends):
#   0 mod 6  merchant: --shop MERCHANT --buy BUY_ITEM --sell-back 1 (a buy and a sell, one unit each)
#   1 and 2  a player trade pair: 1 --trade-with <2's character> --trade-coin 1, 2 --trade-accept 1 --trade-coin 1
#   3        fighter: --fight-nearest FIGHT_LEVEL --loot 1 (kills, a corpse, loot clicks)
#   4        hand-in: --handin HANDIN_NPC --handin-item HANDIN_ITEM (a fighter when not set)
#   5        idle: logs in, autosaves, camps (~Client, OnDisconnect)
#
# Checks (PASS/FAIL lines; exit 1 if any failed):
#   1. Hailstorm:UnitMode 1 was set and reloaded (the GM's quest passed)
#   2. units ran: the zones logged "[units] last 60s:" lines since the start, with "began" above 0 in total
#   3. no unit failed: no "[units] Unit [...] failed", no "catch-all unit failed", no "Refused DDL" in the zone logs
#   3b. no item-moving character write ran in only the tick's catch-all: a "written with no action unit open" site
#      in an inventory, shared bank or corpse save (SaveInventory, SaveCursor, UpdateSharedBankSlot,
#      SaveCharacterCorpse, UpdateCharacterCorpse) is a FAIL. Other sites are reported only
#   4. with SQL: no transaction stayed open more than 30 s
#   5. at least BOTS*DURATION_S/SESSION_S/2 sessions logged in (the bots really played)
#   6. Hailstorm:UnitMode is FINAL_MODE again
# Reported, not checked: quest time inside begun units (total and max per minute, from the summary lines), the
# longest transaction hold, the slow-unit lines (over 250 ms), and every "written with no action unit open" site (a
# character write only the tick's catch-all covers: each is a bug to give its own unit before UnitMode 2).
#
# Notes: units open as soon as the rule is reloaded, and the reload gives the zone connection its unit options (2 s
# lock wait, 10 s read and write timeouts: DBcoreOptions::ZoneUnits; the zones log "[units] Units on ... after the
# rules reload"). A zone that had them already (an earlier run, or booted with units on) logs nothing new.
set -u
[ $# -ge 1 ] && [ -n "${GM:-}" ] && [ -n "${BOTS_FILE:-}" ] && [ -n "${MERCHANT:-}" ] && [ -n "${BUY_ITEM:-}" ] ||
	{ sed -n '5,33p' "$0"; exit 2; }
host=$1
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
bots=${BOTS:-30}
duration=${DURATION_S:-3600}
session=${SESSION_S:-330}
fight_level=${FIGHT_LEVEL:-5}
final_mode=${FINAL_MODE:-0}
logs=${W55B_LOGS:-/tmp/w5_5b_units}
work=$(mktemp -d)
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }

command -v "$probe" >/dev/null || [ -x "$probe" ] || { echo "playprobe not found (set PLAYPROBE)"; exit 2; }
mapfile -t specs < <(grep -v '^[[:space:]]*#' "$BOTS_FILE" | grep -v '^[[:space:]]*$')
[ "${#specs[@]}" -ge "$bots" ] || { echo "BOTS_FILE has ${#specs[@]} characters, BOTS is $bots"; exit 2; }

user_of() { echo "${1%%:*}"; }
pass_of() { local s=${1#*:}; echo "${s%%:*}"; }
char_of() { local s=${1#*:}; echo "${s#*:}"; }

# zone log lines stamped at or after $1 (unix seconds); the stamp is "[MM-DD-YYYY HH:MM:SS]" in UTC
zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}

set_mode() {
	local q="$work/mode$1.quest"
	printf '%s\n' "# W5-5b: Hailstorm:UnitMode $1 in the DB, reloaded in world and every zone" \
		"say #rules setdb Hailstorm:UnitMode $1" "wait 2" "say #reload rules global" "wait 3" "camp" >"$q"
	timeout 210 stdbuf -oL "$probe" "$host" "$(user_of "$GM")" "$(pass_of "$GM")" --char "$(char_of "$GM")" \
		--seconds 60 --quest "$q" >"$work/mode$1.log" 2>&1
	grep -q 'QUEST FAIL' "$work/mode$1.log" && return 1
	grep -q 'QUEST' "$work/mode$1.log" || return 1
	echo "   Hailstorm:UnitMode $1"
}

pids=()
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
	pkill -P $$ 2>/dev/null
	echo "== Hailstorm:UnitMode back to $final_mode"
	if set_mode "$final_mode"; then
		pass "Hailstorm:UnitMode $final_mode again"
	else
		echo "!! set it by hand: #rules setdb Hailstorm:UnitMode $final_mode; #reload rules global"
		code=1
	fi
	mkdir -p "$logs" && cp -r "$work"/. "$logs"/ 2>/dev/null && echo "logs: $logs"
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

start=$(date +%s)
run_mode=${UNIT_MODE:-1}
case $run_mode in 1 | 2) ;; *) echo "UNIT_MODE must be 1 or 2"; exit 2 ;; esac
echo "== Hailstorm:UnitMode $run_mode"
set_mode "$run_mode" && pass "Hailstorm:UnitMode $run_mode set and reloaded" ||
	{ fail "could not set Hailstorm:UnitMode $run_mode"; exit 1; }

# bot I: loops its role until the end
bot() {
	local i=$1 spec=${specs[$1]} role=$(($1 % 6)) n=0 args end=$((start + duration))
	local partner=""
	while [ "$(date +%s)" -lt $((end - 60)) ]; do
		case $role in
			0) args=(--shop "$MERCHANT" --buy "$BUY_ITEM" --sell-back 1) ;;
			1) partner=$(char_of "${specs[$((i + 1))]:-}"); args=(--trade-with "$partner" --trade-coin 1) ;;
			2) args=(--trade-accept 1 --trade-coin 1) ;;
			3) args=(--fight-nearest "$fight_level" --loot 1) ;;
			4) if [ -n "${HANDIN_NPC:-}" ] && [ -n "${HANDIN_ITEM:-}" ]; then
				args=(--handin "$HANDIN_NPC" --handin-item "$HANDIN_ITEM")
			else
				args=(--fight-nearest "$fight_level" --loot 1)
			fi ;;
			*) args=() ;;
		esac
		[ $role = 1 ] && [ -z "$partner" ] && args=() # the last line has no partner: idle
		n=$((n + 1))
		timeout $((session + 150)) stdbuf -oL "$probe" "$host" "$(user_of "$spec")" "$(pass_of "$spec")" \
			--char "$(char_of "$spec")" --seconds "$session" "${args[@]}" >"$work/bot$i.$n.log" 2>&1
		sleep $((5 + RANDOM % 10))
	done
}

echo "== $bots bots for $duration s (sessions of $session s)"
for ((i = 0; i < bots; i++)); do
	bot "$i" &
	pids+=($!)
	sleep 1
done

# sample long-open transactions while they play
long_trx=0
while [ "$(date +%s)" -lt $((start + duration)) ]; do
	if [ -n "${SQL:-}" ]; then
		v=$(sql "SELECT COUNT(*) FROM information_schema.innodb_trx WHERE trx_started < NOW() - INTERVAL 30 SECOND")
		if [ -n "$v" ] && [ "$v" -gt 0 ] 2>/dev/null; then
			long_trx=$((long_trx + 1))
			sql "SELECT trx_mysql_thread_id, trx_started, trx_rows_modified FROM information_schema.innodb_trx WHERE trx_started < NOW() - INTERVAL 30 SECOND" >>"$work/long_trx.txt"
		fi
	fi
	sleep 30
done
wait "${pids[@]}" 2>/dev/null
pids=()

zone_logs_since "$start" >"$work/zone.log"
echo "== results"
summaries=$(grep -c '\[units\] last 60s:' "$work/zone.log")
began=$(grep -o '\[units\] last 60s: opened [0-9]*, began [0-9]*' "$work/zone.log" | awk '{ s += $NF } END { print s + 0 }')
if [ "$summaries" -gt 0 ] && [ "$began" -gt 0 ]; then
	pass "units ran: $summaries summary lines, $began action units began a transaction"
else
	fail "units did not run (summary lines $summaries, began $began): is the zone built from W5-5b and the rule reloaded?"
fi
grep -q '\[units\] Units on' "$work/zone.log" && echo "   zones turned units on in the run (2 s lock wait, 10 s timeouts)" ||
	echo "   no zone logged 'Units on' in the run: they had the unit options from an earlier reload or boot"

unit_failed=$(grep -c '\[units\] Unit \[.*\] failed' "$work/zone.log")
catch_failed=$(grep -c "catch-all unit failed" "$work/zone.log")
ddl=$(grep -c '\[units\] Refused DDL' "$work/zone.log")
if [ "$unit_failed" -eq 0 ] && [ "$catch_failed" -eq 0 ] && [ "$ddl" -eq 0 ]; then
	pass "no unit failed (action 0, catch-all 0, DDL refused 0)"
else
	fail "unit failures: action $unit_failed, catch-all $catch_failed, DDL refused $ddl"
	grep -E '\[units\] (Unit \[.*\] failed|The tick|Refused DDL)' "$work/zone.log" | head -20
fi

item_sites=$(grep -o 'written with no action unit open (only the tick.s catch-all) at \[[^]]*\] in \[[^]]*\]' "$work/zone.log" |
	grep -E 'Inventory|SaveCursor|SharedBank|Corpse' | sed 's/.* at /     /' | sort -u)
if [ -z "$item_sites" ]; then
	pass "no inventory or corpse write ran with only the tick's catch-all open"
else
	fail "inventory or corpse writes ran with only the tick's catch-all open (no action unit):"
	echo "$item_sites"
fi

if [ -n "${SQL:-}" ]; then
	[ "$long_trx" -eq 0 ] && pass "no transaction stayed open over 30 s" ||
		fail "$long_trx samples saw a transaction open over 30 s (long_trx.txt)"
fi

logins=$(grep -l -E '^  in [a-z0-9_]+ \(.*\): [0-9]+ spawns' "$work"/bot*.log 2>/dev/null | wc -l) # playprobe's zone-in line
sessions=$(ls "$work"/bot*.log 2>/dev/null | wc -l)
need=$((bots * duration / session / 2))
[ "$logins" -ge "$need" ] && pass "$logins of $sessions sessions reached the zone (at least $need)" ||
	fail "only $logins of $sessions sessions reached the zone (wanted $need); see the bot logs"

echo "== report"
grep -o '\[units\] last 60s:.*' "$work/zone.log" |
	sed -n 's/.*quest time inside begun units \([0-9]*\) ms (max \([0-9]*\) ms in \[\([^]]*\)\]); longest hold \([0-9]*\) ms in \[\([^]]*\)\].*/\1 \2 \3 \4 \5/p' |
	awk '{ q += $1; if ($2 > qm) { qm = $2; ql = $3 } if ($4 > hm) { hm = $4; hl = $5 } }
	     END { printf "   quest time inside begun units: %d ms in all, longest %d ms in [%s]; longest hold %d ms in [%s]\n", q, qm, ql, hm, hl }'
echo "   slow units (held over 250 ms): $(grep -c '\[units\] Unit \[.*\] held its transaction' "$work/zone.log")"
grep '\[units\] Unit \[.*\] held its transaction' "$work/zone.log" | sed 's/.*\[units\]/  /' | sort | uniq -c | sort -rn | head -10
echo "   character writes with no action unit open (sites, each a bug before UnitMode 2):"
grep -o 'written with no action unit open (only the tick.s catch-all) at \[[^]]*\] in \[[^]]*\]' "$work/zone.log" |
	sed 's/.* at /     /' | sort -u
exit $failed
