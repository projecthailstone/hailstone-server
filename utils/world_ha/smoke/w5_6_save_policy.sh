#!/usr/bin/env bash
# The save policy, slice W5-6 live check (docs/server/world-ha.md 7, 13; step5-plan.md W5-6). Run on the Docker
# host of the test server, with world and zones built from the W5-6 branch (the custom migration 31 applied: rule rows
# still at 300 are 45 now).
#
#   GM=user:pass:char PLAYER=user:pass:char SQL='docker exec -i <db> mariadb -u<user> -p<pass> <player db>' \
#   MERCHANT=<text> BUY_ITEM=<text> FILLER_ITEM=<id> AA_RANK=<id> \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/world_ha/smoke/w5_6_save_policy.sh HOST[:PORT] [CHECKS]
#
#   CHECKS      any of: rules handin aa buy durations (default: all of them, in that order)
#   GM          a GM of status 255 (#rules setdb, #reload rules global, #rq), not PLAYER. Never printed
#   PLAYER      a test character (not a GM) camped in ZONE near MERCHANT, with no container in a general slot, and
#               logged out. The script changes its rows while it is offline (see below) and puts them back. Never printed
#   SQL         runs SQL on its stdin against the player DB (never printed)
#   CONTENT_SQL the same against the content DB (quest_scripts, items, spawns); default SQL (one schema)
#   ZONE        PLAYER's zone (default qeynos2)
#   MERCHANT    text in the name of a merchant in ZONE; BUY_ITEM text of an item it sells that is not FILLER_ITEM
#   FILLER_ITEM an item id that does not stack and is no container (the buy check fills the free general slots and
#               the cursor with it)
#   AA_RANK     an AA rank id PLAYER can buy (class, level, expansion); AA_POINTS (default 20) unspent points are
#               given to PLAYER first when it has fewer
#   HANDIN_ITEM the item the hand-in gives (default 13073, Bone Chips); HANDIN_EXP the experience each of the
#               probe quest's two rewards gives (default 500)
#   BOTS_FILE   for durations: one "account:password:character" per line (utils/world_ha/load_setup.sh's bots.txt);
#               BOTS sessions (default 30) stay in for DURATION_S (default 600; 45 s autosave: about 13 saves each)
#   UNIT_MODE   Hailstorm:UnitMode for the run (default 1: units, so a save is in its action's transaction);
#               FINAL_MODE the one left at the end, also after a failure or Ctrl-C (default 0)
#   HSC_CONTAINER  the server container (default hailstorm-server); zone logs /server/logs/zone/*.log
#   W56_LOGS    where the logs are copied at the end (default /tmp/w5_6_save_policy)
#
#   utils/world_ha/smoke/w5_6_save_policy.sh self-test   # the duration statistics on made-up log lines (no server)
#
# Checks (PASS/FAIL lines; exit 1 if any failed):
#   rules     R1. rule_values has Character:AutosaveIntervalS 45 (the migration moved the stock 300) in the rule set
#                 the server uses, or the server's own value when an operator set another one (reported)
#             R2. Hailstorm:UnitMode UNIT_MODE set and reloaded
#   handin    A probe quest (quest_scripts hs_probe/w5_6_handin.lua) on an NPC of ZONE with no quest of its own gives
#             two experience rewards for any hand-in. PLAYER gets HANDIN_ITEM, hands it in, and the moment the item is
#             gone from its inventory rows the zone process is killed (kill -9).
#             H1. PLAYER's character_data.exp after the kill is above the one before: the reward was saved in the
#                 hand-in's unit (stock left it to the autosave, lost with the process)
#             H2. the zone logged one "Save for [PLAYER] took [...] ms [quest exp]" for the hand-in: two rewards, one
#                 save
#   aa        PLAYER buys AA_RANK (playprobe --aa 1 --aa-buy); the moment its character_alternate_abilities rows change
#             the zone process is killed.
#             A1. the rank is in character_alternate_abilities and character_data.aa_points fell by what aa_points_spent
#                 rose (above 0): the unspent points were saved with the rank (stock saved the rank and left the
#                 points to the autosave: after a crash the points came back with the rank kept)
#             A2. after login again, playprobe shows the rank owned (reported)
#   buy       PLAYER's free general slots and cursor are filled with FILLER_ITEM (rows added while offline), then it
#             buys BUY_ITEM from MERCHANT.
#             B1. PLAYER's coin (character_currency, all four) is what it was: the room check came before the money
#             B2. no BUY_ITEM row was added and the filler rows are all there
#             The filler rows are deleted afterwards (also on a failure).
#   durations BOTS sessions stay in ZONE for DURATION_S; the zone logs' "Save for [...] took [N] ms [reason]" lines
#             of the run give count, p50, p95, p99 and max per reason (autosave, quest exp, aa purchase, ...).
#             D1. at least one autosave per session (the 45 s timer ran)
#             Reported: the p99 against world-ha.md 13's ceiling (20 ms: autosave moves to the write queue)
#
# What the script changes: PLAYER's inventory (the hand-in item, the filler; both removed), its standing with
# MERCHANT's primary faction during the buy (put back), its aa_points (raised to
# AA_POINTS when lower; not put back) and its AA ranks (the bought one stays), one quest_scripts row (removed), and
# Hailstorm:UnitMode (back to FINAL_MODE). The kills take ZONE's process down twice; the launcher starts it again.
set -u

# stats: reads "reason<TAB>ms" lines, prints one line per reason: count p50 p95 p99 max (nearest rank)
stats() {
	sort -t$'\t' -k1,1 -k2,2n | awk -F'\t' '
		function out(   i, p50, p95, p99) {
			if (n == 0) return
			p50 = v[int((n - 1) * 0.50) + 1]; p95 = v[int((n - 1) * 0.95) + 1]; p99 = v[int((n - 1) * 0.99) + 1]
			printf "%s\t%d\t%.3f\t%.3f\t%.3f\t%.3f\n", r, n, p50, p95, p99, v[n]
		}
		$1 != r { out(); r = $1; n = 0; delete v }
		{ v[++n] = $2 + 0 }
		END { out() }'
}
# save_lines: zone log lines in, "reason<TAB>ms<TAB>name" out
save_lines() {
	sed -n 's/.*Save for \[\([^]]*\)\] took \[\([0-9.]*\)\] ms \[\([^]]*\)\].*/\3\t\2\t\1/p'
}

if [ "${1:-}" = "self-test" ]; then
	bad=0
	got=$(printf '%s\n' \
		'[12-14-2026 10:00:00] [Zone] [Info] Save for [Abc] took [2.500] ms [autosave]' \
		'[12-14-2026 10:00:01] [Zone] [Info] Save for [Abd] took [1.000] ms [autosave]' \
		'[12-14-2026 10:00:02] [Zone] [Info] Save for [Abe] took [30.250] ms [autosave]' \
		'[12-14-2026 10:00:03] [Zone] [Info] Save for [Abc] took [4.000] ms [quest exp, quest aa points]' \
		'[12-14-2026 10:00:04] [Zone] [Info] Save for [Abc] took [0.0123] old format line' |
		save_lines | cut -f1,2 | stats)
	want=$(printf 'autosave\t3\t2.500\t2.500\t2.500\t30.250\nquest exp, quest aa points\t1\t4.000\t4.000\t4.000\t4.000')
	[ "$got" = "$want" ] && echo "PASS stats" || { echo "FAIL stats:"; echo "$got"; bad=1; }
	one=$(printf 'x\t%s\n' $(seq 1 100) | stats | cut -f2-6)
	[ "$one" = "$(printf '100\t50.000\t95.000\t99.000\t100.000')" ] && echo "PASS percentiles" ||
		{ echo "FAIL percentiles: $one"; bad=1; }
	exit $bad
fi

[ $# -ge 1 ] && [ -n "${GM:-}" ] && [ -n "${PLAYER:-}" ] && [ -n "${SQL:-}" ] || { sed -n '5,30p' "$0"; exit 2; }
host=$1
shift
checks=${*:-rules handin aa buy durations}
probe=${PLAYPROBE:-playprobe}
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
handin_item=${HANDIN_ITEM:-13073}
handin_exp=${HANDIN_EXP:-500}
aa_points=${AA_POINTS:-20}
unit_mode=${UNIT_MODE:-1}
final_mode=${FINAL_MODE:-0}
bots=${BOTS:-30}
duration=${DURATION_S:-600}
logs=${W56_LOGS:-/tmp/w5_6_save_policy}
content_sql=${CONTENT_SQL:-$SQL}
work=$(mktemp -d)
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }
csql() { printf '%s\n' "$1" | sh -c "$content_sql -N -B" 2>>"$work/sql.err"; }
q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/\\\\/\\\\\\\\/g; s/'/\\\\'/g")"; }
user_of() { echo "${1%%:*}"; }
pass_of() { local s=${1#*:}; echo "${s%%:*}"; }
char_of() { local s=${1#*:}; echo "${s#*:}"; }
has() { [[ " $checks " == *" $1 "* ]]; }

command -v "$probe" >/dev/null || [ -x "$probe" ] || { echo "playprobe not found (set PLAYPROBE)"; exit 2; }
pname=$(char_of "$PLAYER")
cid=$(sql "SELECT id FROM character_data WHERE name = $(q "$pname") AND deleted_at IS NULL")
[[ $cid =~ ^[0-9]+$ ]] || { echo "PLAYER's character not found"; exit 2; }

# zone log lines stamped at or after $1 (unix seconds); the stamp is "[MM-DD-YYYY HH:MM:SS]" in UTC
zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}

# the zone process PLAYER is in: its live lease's holder (Hailstorm:LeaseMode 1 or 2), else the newest log file of
# ZONE whose pid (the file name's last part) is alive
zone_pid() {
	local pid f
	pid=$(sql "SELECT h.pid FROM hs_character_online c JOIN hs_holders h ON h.holder_id = c.holder_id
	           AND h.epoch = c.holder_epoch WHERE c.character_id = $cid AND c.state = 1 AND h.kind = 2
	           AND h.heartbeat_at > NOW(3) - INTERVAL 5 SECOND LIMIT 1" 2>/dev/null)
	if [[ $pid =~ ^[0-9]+$ ]]; then echo "$pid"; return; fi
	for f in $(docker exec "$container" sh -c "ls -t /server/logs/zone/${zone}_version_*_inst_id_0_port_*_*.log 2>/dev/null"); do
		pid=${f##*_}
		pid=${pid%.log}
		if [[ $pid =~ ^[0-9]+$ ]] && docker exec "$container" kill -0 "$pid" 2>/dev/null; then
			echo "$pid"
			return
		fi
	done
}

offline() { # waits up to 60 s until PLAYER has no live lease and no probe of ours runs for it
	local i n
	for i in $(seq 1 60); do
		n=$(sql "SELECT COUNT(*) FROM hs_character_online WHERE character_id = $cid AND state = 1" 2>/dev/null)
		[ "${n:-0}" = "0" ] && return 0
		sleep 1
	done
	return 1
}

gm_quest() { # NAME LINES...: runs a GM quest; fails when a check failed or it never ran
	local name=$1 qf="$work/$1.quest"
	shift
	printf '%s\n' "$@" >"$qf"
	timeout 240 stdbuf -oL "$probe" "$host" "$(user_of "$GM")" "$(pass_of "$GM")" --char "$(char_of "$GM")" \
		--seconds 90 --quest "$qf" >"$work/$name.log" 2>&1
	grep -q 'QUEST FAIL' "$work/$name.log" && return 1
	grep -q 'QUEST' "$work/$name.log"
}
set_mode() {
	gm_quest "mode$1" "# W5-6: Hailstorm:UnitMode $1 in the DB, reloaded in world and every zone" \
		"say #rules setdb Hailstorm:UnitMode $1" "wait 2" "say #reload rules global" "wait 3" "camp"
}

player() { # LOGNAME SECONDS ARGS...: one PLAYER session in the background; its pid in $ppid
	local name=$1 secs=$2
	shift 2
	timeout $((secs + 150)) stdbuf -oL "$probe" "$host" "$(user_of "$PLAYER")" "$(pass_of "$PLAYER")" \
		--char "$pname" --seconds "$secs" "$@" >"$work/$name.log" 2>&1 &
	ppid=$!
}

kill_zone() { # LABEL: kill -9 of PLAYER's zone process now
	local pid
	pid=$(zone_pid)
	if [[ $pid =~ ^[0-9]+$ ]] && docker exec "$container" kill -9 "$pid"; then
		echo "   kill -9 of zone process $pid ($1)"
		return 0
	fi
	fail "$1: no zone process of PLAYER to kill"
	return 1
}

probe_path=hs_probe/w5_6_handin.lua
filled=""
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	pkill -P $$ 2>/dev/null
	csql "DELETE FROM quest_scripts WHERE path = '$probe_path'" >/dev/null
	if [ -n "$filled" ]; then
		offline || echo "!! PLAYER still online: the filler rows are deleted anyway"
		sql "DELETE FROM inventory WHERE character_id = $cid AND slot_id IN ($filled) AND item_id = ${FILLER_ITEM:-0}"
	fi
	sql "DELETE FROM inventory WHERE character_id = $cid AND item_id = $handin_item AND slot_id BETWEEN 23 AND 33" >/dev/null
	echo "== Hailstorm:UnitMode back to $final_mode"
	if set_mode "$final_mode"; then
		pass "Hailstorm:UnitMode $final_mode again"
	else
		echo "!! set it by hand: #rules setdb Hailstorm:UnitMode $final_mode; #reload rules global"
		code=1
	fi
	mkdir -p "$logs" && cp -r "$work"/. "$logs"/ 2>/dev/null && echo "logs: $logs"
	rm -rf "$work"
	[ "$failed" = 1 ] && code=1
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

offline || { echo "PLAYER is online; camp it first"; exit 2; }

# ---- rules -----------------------------------------------------------------------------------------------------------
echo "== rules"
rs=$(sql "SELECT value FROM variables WHERE varname = 'RuleSet'")
rs_id=$(sql "SELECT ruleset_id FROM rule_sets WHERE name = $(q "${rs:-default}")")
v=$(sql "SELECT rule_value FROM rule_values WHERE rule_name = 'Character:AutosaveIntervalS' AND ruleset_id = ${rs_id:-1}")
if [ "$v" = "45" ] || [ -z "$v" ]; then
	pass "Character:AutosaveIntervalS is 45 (${v:+row }${v:-no row: the 45 s default})"
elif [ "$v" = "300" ]; then
	fail "Character:AutosaveIntervalS still 300: custom migration 31 did not run"
else
	pass "Character:AutosaveIntervalS is $v (an operator's value, kept by the migration)"
fi
if has rules || has handin || has aa; then
	set_mode "$unit_mode" && pass "Hailstorm:UnitMode $unit_mode set and reloaded" ||
		{ fail "could not set Hailstorm:UnitMode $unit_mode"; exit 1; }
fi

free_general() { # the empty general slots (23-32) of PLAYER, comma separated
	local used s out=""
	used=" $(sql "SELECT slot_id FROM inventory WHERE character_id = $cid AND slot_id BETWEEN 23 AND 33" | tr '\n' ' ') "
	for s in $(seq 23 32); do [[ $used == *" $s "* ]] || out+="${out:+,}$s"; done
	echo "$out"
}

# ---- handin ----------------------------------------------------------------------------------------------------------
if has handin; then
	echo "== handin"
	# a named NPC that is always up (one entry, chance 100; not an "a_..." mob a fighter may have killed) and
	# nearest to PLAYER, so playprobe finds it
	read -r px py < <(sql "SELECT ROUND(x), ROUND(y) FROM character_data WHERE id = $cid")
	npc=$(csql "SELECT nt.id, nt.name
		FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID JOIN npc_types nt ON nt.id = se.npcID
		WHERE s.zone = '$zone' AND s.version IN (0, -1) AND nt.name REGEXP '^[A-Za-z]+(_[A-Za-z]+)+\$'
		  AND nt.class <> 41 AND nt.bodytype <> 11 AND se.chance = 100
		  AND nt.name NOT REGEXP '^(a|an|the)_'
		  AND (SELECT COUNT(*) FROM spawnentry se2 WHERE se2.spawngroupID = se.spawngroupID) = 1
		  AND NOT EXISTS (SELECT 1 FROM quest_scripts qs WHERE qs.path LIKE CONCAT('%/', nt.name, '.lua')
		      OR qs.path LIKE CONCAT('%/', nt.id, '.lua') OR qs.attach LIKE CONCAT('%/', nt.name)
		      OR qs.attach LIKE CONCAT('%/', nt.id))
		GROUP BY nt.name HAVING COUNT(DISTINCT nt.id) = 1
		ORDER BY MIN(POW(s.x - (${px:-0}), 2) + POW(s.y - (${py:-0}), 2)) LIMIT 1" | head -1)
	npc_id=$(cut -f1 <<<"$npc") npc_name=$(cut -f2 <<<"$npc")
	slot=$(free_general | cut -d, -f1)
	if ! [[ $npc_id =~ ^[0-9]+$ ]] || [ -z "$slot" ]; then
		fail "handin: no NPC without a quest in $zone (${npc:-none}) or no free general slot (${slot:-none})"
	else
		body="quest.npc({zone = \"$zone\", version = 0, id = $npc_id}, {
	trade = function(e)
		-- the item is taken (check_turn_in): a hand-in the quest does not take comes back to the player
		if require(\"items\").check_turn_in(e.trade, {item1 = $handin_item}) then
			e.other:AddEXP($handin_exp) -- two rewards in one hand-in: one save (W5-6)
			e.other:AddEXP($handin_exp)
			e.self:Say(\"w5-6 reward\")
		end
		require(\"items\").return_items(e.self, e.other, e.trade)
	end,
})
"
		csql "REPLACE INTO quest_scripts (path, body, checksum, updated_by) VALUES ('$probe_path', $(q "$body"), MD5($(q "$body")), 'w5-6-smoke')"
		gm_quest reload "zone $zone" "say #rq" "wait 5" "camp" || echo "   (the GM's #rq quest reported a failure; going on)"
		sql "INSERT INTO inventory (character_id, slot_id, item_id, charges) VALUES ($cid, $slot, $handin_item, 1)"
		exp0=$(sql "SELECT exp FROM character_data WHERE id = $cid")
		t0=$(date +%s)
		player handin 60 --handin "$npc_name" --handin-item "$handin_item" # the spawn name as the client has it
		killed=0
		for _ in $(seq 1 900); do # 90 s
			if grep -q 'SHOP: pressing Give' "$work/handin.log" 2>/dev/null; then
				n=$(sql "SELECT COUNT(*) FROM inventory WHERE character_id = $cid AND item_id = $handin_item")
				if [ "$n" = "0" ]; then kill_zone "hand-in to $npc_name" && killed=1; break; fi
			fi
			kill -0 "$ppid" 2>/dev/null || break
			sleep 0.1
		done
		wait "$ppid" 2>/dev/null
		if [ "$killed" = 1 ]; then
			offline
			exp1=$(sql "SELECT exp FROM character_data WHERE id = $cid")
			[ -n "$exp1" ] && [ "$exp1" -gt "$exp0" ] 2>/dev/null &&
				pass "hand-in reward kept after kill -9: exp $exp0 -> $exp1" ||
				fail "hand-in reward lost with the zone: exp $exp0 -> ${exp1:-?}"
			n=$(zone_logs_since "$t0" | save_lines | awk -F'\t' -v p="$pname" '$3 == p && $1 ~ /quest exp/' | wc -l)
			[ "$n" = "1" ] && pass "one save for the two rewards" || fail "$n saves logged for the hand-in's rewards (want 1)"
		else
			fail "hand-in: the item never left the inventory (see handin.log)"
		fi
		csql "DELETE FROM quest_scripts WHERE path = '$probe_path'"
	fi
fi

# ---- aa --------------------------------------------------------------------------------------------------------------
if has aa; then
	echo "== aa"
	if [ -z "${AA_RANK:-}" ]; then
		fail "aa: set AA_RANK"
	else
		offline
		sql "UPDATE character_data SET aa_points = $aa_points WHERE id = $cid AND aa_points < $aa_points"
		read -r p0 s0 <<<"$(sql "SELECT aa_points, aa_points_spent FROM character_data WHERE id = $cid")"
		r0=$(sql "SELECT COUNT(*), COALESCE(SUM(aa_value), 0) FROM character_alternate_abilities WHERE id = $cid" | tr '\t' ' ')
		player aa 60 --aa 1 --aa-buy "$AA_RANK"
		killed=0
		for _ in $(seq 1 900); do
			if grep -q 'PROGRESS: aa_train(' "$work/aa.log" 2>/dev/null; then
				r=$(sql "SELECT COUNT(*), COALESCE(SUM(aa_value), 0) FROM character_alternate_abilities WHERE id = $cid" | tr '\t' ' ')
				if [ -n "$r" ] && [ "$r" != "$r0" ]; then kill_zone "AA buy" && killed=1; break; fi
			fi
			kill -0 "$ppid" 2>/dev/null || break
			sleep 0.1
		done
		wait "$ppid" 2>/dev/null
		if [ "$killed" = 1 ]; then
			offline
			read -r p1 s1 <<<"$(sql "SELECT aa_points, aa_points_spent FROM character_data WHERE id = $cid")"
			if [ "$((s1 - s0))" -gt 0 ] && [ "$((p0 - p1))" = "$((s1 - s0))" ]; then
				pass "AA buy kept after kill -9: unspent $p0 -> $p1, spent $s0 -> $s1"
			else
				fail "AA buy after kill -9: unspent $p0 -> ${p1:-?}, spent $s0 -> ${s1:-?} (rank rows $r0 -> $r): the points came back"
			fi
			sleep 20 # the dead holder's leases (holder_dead_s 15 s)
			player aa_login 20 --aa 1
			wait "$ppid" 2>/dev/null
			echo "   after login: $(grep -c 'PROGRESS' "$work/aa_login.log") AA lines in aa_login.log"
		else
			fail "aa: the rank rows never changed (see aa.log; can PLAYER buy AA_RANK?)"
		fi
	fi
fi

# ---- buy -------------------------------------------------------------------------------------------------------------
if has buy; then
	echo "== buy"
	if [ -z "${MERCHANT:-}" ] || [ -z "${BUY_ITEM:-}" ] || [ -z "${FILLER_ITEM:-}" ]; then
		fail "buy: set MERCHANT, BUY_ITEM and FILLER_ITEM"
	else
		offline
		bad=$(csql "SELECT COUNT(*) FROM items WHERE id = $FILLER_ITEM AND (stacksize > 1 OR bagslots > 0)")
		bags=$(sql "SELECT GROUP_CONCAT(i.item_id) FROM inventory i WHERE i.character_id = $cid AND i.slot_id BETWEEN 23 AND 32")
		cbags=$(csql "SELECT COUNT(*) FROM items WHERE id IN (${bags:-0}) AND bagslots > 0")
		if [ "$bad" != "0" ] || [ "$cbags" != "0" ]; then
			fail "buy: FILLER_ITEM stacks or is a container, or PLAYER has a container in a general slot"
		else
			free=$(free_general)
			cursor=$(sql "SELECT COUNT(*) FROM inventory WHERE character_id = $cid AND slot_id = 33")
			[ "$cursor" = "0" ] && free+="${free:+,}33"
			filled=$free
			if [ -n "$filled" ]; then
				for s in ${filled//,/ }; do
					sql "INSERT INTO inventory (character_id, slot_id, item_id, charges) VALUES ($cid, $s, $FILLER_ITEM, 1)"
				done
			fi
			# the merchant must deal with PLAYER (a scowling one refuses before any room check): PLAYER's standing
			# with the merchant's primary faction is raised for the buy and put back afterwards
			mfac=$(csql "SELECT COALESCE(MAX(nf.primaryfaction), 0) FROM spawn2 s
				JOIN spawnentry se ON se.spawngroupID = s.spawngroupID JOIN npc_types nt ON nt.id = se.npcID
				LEFT JOIN npc_faction nf ON nf.id = nt.npc_faction_id
				WHERE s.zone = '$zone' AND nt.merchant_id > 0 AND nt.name LIKE $(q "%${MERCHANT// /_}%")")
			fac_old=""
			if [[ ${mfac:-0} =~ ^[1-9][0-9]*$ ]]; then
				fac_old=$(sql "SELECT current_value, temp FROM faction_values WHERE char_id = $cid AND faction_id = $mfac" | tr '\t' ' ')
				sql "REPLACE INTO faction_values (char_id, faction_id, current_value, temp) VALUES ($cid, $mfac, 2000, 0)"
			fi
			coin0=$(sql "SELECT platinum, gold, silver, copper FROM character_currency WHERE id = $cid" | tr '\t' ' ')
			rows0=$(sql "SELECT COUNT(*) FROM inventory WHERE character_id = $cid")
			player buy 40 --shop "$MERCHANT" --buy "$BUY_ITEM"
			wait "$ppid" 2>/dev/null
			offline
			coin1=$(sql "SELECT platinum, gold, silver, copper FROM character_currency WHERE id = $cid" | tr '\t' ' ')
			rows1=$(sql "SELECT COUNT(*) FROM inventory WHERE character_id = $cid")
			if [[ ${mfac:-0} =~ ^[1-9][0-9]*$ ]]; then
				if [ -n "$fac_old" ]; then
					read -r fv ft <<<"$fac_old"
					sql "UPDATE faction_values SET current_value = $fv, temp = $ft WHERE char_id = $cid AND faction_id = $mfac"
				else
					sql "DELETE FROM faction_values WHERE char_id = $cid AND faction_id = $mfac"
				fi
			fi
			if ! grep -q 'SHOP: buying' "$work/buy.log"; then
				fail "buy: playprobe never bought (see buy.log): B1 and B2 not checked"
			elif ! [[ $rows0 =~ ^[0-9]+$ && $rows1 =~ ^[0-9]+$ && -n $coin0 ]]; then
				fail "buy: could not read PLAYER's rows or coin (see sql.err)"
			else
				[ "$coin0" = "$coin1" ] && pass "full bags: the buy kept the money ($coin0 pp gp sp cp)" ||
					fail "full bags: the money went ($coin0 -> $coin1)"
				[ "$rows0" = "$rows1" ] && pass "no item added, the filler is intact ($rows1 rows)" ||
					fail "inventory rows $rows0 -> $rows1"
			fi
			grep -q 'do not have room' "$work/buy.log" && echo "   the client was told: no room"
			sql "DELETE FROM inventory WHERE character_id = $cid AND slot_id IN (${filled:-0}) AND item_id = $FILLER_ITEM"
			filled=""
		fi
	fi
fi

# ---- durations -------------------------------------------------------------------------------------------------------
if has durations; then
	echo "== durations"
	if [ -z "${BOTS_FILE:-}" ]; then
		fail "durations: set BOTS_FILE"
	else
		mapfile -t specs < <(grep -v '^[[:space:]]*#' "$BOTS_FILE" | grep -v '^[[:space:]]*$')
		[ "${#specs[@]}" -lt "$bots" ] && bots=${#specs[@]}
		t0=$(date +%s)
		pids=()
		for ((i = 0; i < bots; i++)); do
			s=${specs[$i]}
			timeout $((duration + 150)) stdbuf -oL "$probe" "$host" "$(user_of "$s")" "$(pass_of "$s")" \
				--char "$(char_of "$s")" --seconds "$duration" >"$work/bot$i.log" 2>&1 &
			pids+=($!)
			sleep 1
		done
		wait "${pids[@]}" 2>/dev/null
		zone_logs_since "$t0" | save_lines >"$work/saves.tsv"
		echo "   reason count p50 p95 p99 max (ms):"
		cut -f1,2 "$work/saves.tsv" | stats | sed 's/^/     /'
		auto=$(awk -F'\t' '$1 == "autosave"' "$work/saves.tsv" | wc -l)
		[ "$auto" -ge "$bots" ] && pass "$auto autosaves from $bots sessions in $duration s" ||
			fail "only $auto autosaves from $bots sessions in $duration s"
		p99=$(awk -F'\t' '$1 == "autosave" { print "x\t" $2 }' "$work/saves.tsv" | stats | cut -f5)
		awk -v p="${p99:-0}" 'BEGIN { exit !(p > 20) }' &&
			echo "   CEILING: autosave p99 $p99 ms is over 20 ms: world-ha.md 13 moves autosave to the write queue" ||
			echo "   autosave p99 ${p99:-?} ms (ceiling 20 ms)"
	fi
fi
exit $failed
