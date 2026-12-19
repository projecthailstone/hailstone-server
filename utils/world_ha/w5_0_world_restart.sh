#!/usr/bin/env bash
# Step 5 slice W5-0 (docs/server/world-ha.md 16, report in world-ha.md 1.8): measure what today's world restart
# does while zones keep running. Run on the Docker host of the test server, with the scenario in place (world-ha.md
# 1.8 "Scenario"; w5_0_scenario.sh sets it up with playprobe):
#
#   utils/world_ha/w5_0_world_restart.sh run          # measure; the report goes to stdout and $W50_OUT/report.md
#   utils/world_ha/w5_0_world_restart.sh snapshot DIR # only the database snapshot, into DIR
#   utils/world_ha/w5_0_world_restart.sh check DIR    # snapshot, then print what the scenario lacks (empty: ready)
#   utils/world_ha/w5_0_world_restart.sh self-test    # the parsing and clock arithmetic, no Docker needed
#
# What "run" does:
#   1. snapshots the tables that world's boot clears (1.1): group_id, group_leaders, raid_members, raid_details,
#      raid_leaders, guild_members (online), trader, buyer, merchantlist_temp, eqtime; checks the scenario is there
#      (a group with members in two zones, a trader, a temporary merchant item, a guild member online);
#   2. kill -9 of world (`pkill -9 -x world` in the server container), as the plan's W5-0 says;
#   3. waits for a new world: Spire's launcher normally starts it; after W50_RESTART_WAIT seconds without one the
#      script starts it itself (W50_START_WORLD=1, the default) and says so in the report;
#   4. times the boot from the new world's log (servertalk listener, "Accepting" clients, login server, every zone
#      that was up reconnected);
#   5. after W50_SETTLE seconds, snapshots again and compares, table by table;
#   6. group id reuse: runs W50_AFTER_CMD (for example `w5_0_scenario.sh after`) and waits W50_NEW_GROUP_WAIT
#      seconds for a group row whose id is new to this table. World hands group ids out in blocks of 1000, one block
#      per zone connection (world/zonelist.cpp:603-611, SendGroupIDs on every connect), and a restarted world starts
#      at 1 again. So the new id is set against the blocks the old world had handed out (its log's zone connections
#      times 1000), not against the rows still alive: an id inside them means the counter started again;
#   7. the EQ clock: a zone that lives through the kill never asks world for the time again (Zone::GetTimeSync only
#      asks while zone_has_current_time is false, which only a zone shutdown clears), so world's new clock reaches
#      only zones that boot after the restart. W50_AFTER_CMD should boot one (`w5_0_scenario.sh after` #zones
#      W50_CLOCK into W50_CLOCK_ZONE). The first "Time Broadcast" line of each zone log after the kill is set
#      against the last one before the kill (any zone), carried forward by the real time between them; the
#      difference is the jump. The script waits W50_CLOCK_WAIT seconds for such a line.
#
# Settings (environment):
#   W50_CONTAINER       the server container (default hailstorm-server)
#   MARIADB             the client command for the player database, one string. Default:
#                       docker exec -i hailstorm-db sh -c 'exec mariadb -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE"'
#                       (the password stays in the DB container; nothing here prints it)
#   W50_RUNTIME_DB      schema of merchantlist_temp (default: database.runtime_schema from /server/hailstorm.json,
#                       which wins (databases.md), else from eqemu_config.json, else the player database)
#   W50_OUT             where the snapshots, logs and report go (default ./w5_0-<date>)
#   W50_RESTART_WAIT    seconds to wait for the launcher to start world (default 30)
#   W50_START_WORLD     1: start world after that wait if nobody did (default 1); 0: fail instead
#   W50_ZONE_WAIT       seconds to wait for every zone to reconnect (default 120)
#   W50_SETTLE          seconds after the last zone reconnected before the second snapshot (default 10)
#   W50_AFTER_CMD       a shell command run once the zones are back (default none)
#   W50_NEW_GROUP_WAIT  seconds to wait for a new group after it (default 0: skip; 120 if W50_AFTER_CMD is set)
#   W50_CLOCK_WAIT      seconds to wait for a zone booted after the restart to log its time (default 0: skip; 120
#                       if W50_AFTER_CMD is set)
#   W50_FORCE           1: run even when the scenario check finds something missing (default 0)
#
# Exit codes: 0 measured; 1 the measurement could not be completed (a timeout, no world, a failed snapshot query); 2
# usage or the scenario is not there.
set -u

container=${W50_CONTAINER:-hailstorm-server}

# ---------------------------------------------------------------------------------------------------------------
# Pure helpers (self-test covers them)

# eq_minutes "10:00 pm" -> minutes since EQ midnight (the zone's "EQTime [hh:mm am]" form, zone/worldserver.cpp)
eq_minutes() {
	local t=$1 hh mm ap
	hh=${t%%:*}
	mm=${t#*:}
	ap=${mm#* }
	mm=${mm%% *}
	hh=$((10#$hh))
	mm=$((10#$mm))
	case $ap in
	am) [ "$hh" -eq 12 ] && hh=0 ;;
	pm) [ "$hh" -ne 12 ] && hh=$((hh + 12)) ;;
	*) return 1 ;;
	esac
	echo $((hh * 60 + mm))
}

# log_epoch "[12-13-2026 15:54:47]" "+0000" -> seconds since the epoch (the EQEmu log stamp is MM-DD-YYYY local time)
log_epoch() {
	local s=${1#[} off=$2
	s=${s%%]*}
	local d=${s%% *} t=${s#* }
	date -u -d "${d:6:4}-${d:0:2}-${d:3:2} $t $off" +%s
}

# eq_jump BEFORE_MIN BEFORE_EPOCH AFTER_MIN AFTER_EPOCH -> EQ minutes the clock is off from running on (one EQ
# minute is 3 real seconds, common/eqtime.cpp), normalised to -720..719. Negative: the clock went back.
eq_jump() {
	local b=$1 tb=$2 a=$3 ta=$4 expect d
	expect=$(((b + (ta - tb) / 3) % 1440))
	d=$(((a - expect) % 1440))
	[ "$d" -lt 0 ] && d=$((d + 1440))
	[ "$d" -ge 720 ] && d=$((d - 1440))
	echo "$d"
}

# verdict BEFORE AFTER -> how a table fared (row counts)
verdict() {
	local b=$1 a=$2
	if [ "$b" -eq 0 ] && [ "$a" -eq 0 ]; then echo "empty (scenario missing?)"
	elif [ "$a" -eq 0 ]; then echo "wiped"
	elif [ "$a" -eq "$b" ]; then echo "kept"
	elif [ "$a" -lt "$b" ]; then echo "partly lost ($((b - a)) rows)"
	else echo "more rows ($((a - b)) new)"; fi
}

# epoch_key EPOCH TZOFF -> YYYYMMDDHHMMSS at that UTC offset (+HHMM), which sorts like the log stamps
epoch_key() {
	local e=$1 off=$2 s
	s=$(((10#${off:1:2} * 60 + 10#${off:3:2}) * 60))
	[ "${off:0:1}" = - ] && s=$((-s))
	date -u -d "@$((e + s))" +%Y%m%d%H%M%S
}

# bcast_rows: `grep -H 'Time Broadcast Packet'` output on stdin -> "key<TAB>log file name<TAB>hh:mm am<TAB>[stamp]"
bcast_rows() {
	awk '{
		i = index($0, ":["); if (!i) next
		f = substr($0, 1, i - 1); s = substr($0, i + 1, 21)
		j = index($0, "EQTime ["); if (!j) next
		t = substr($0, j + 8); k = index(t, "]"); if (!k) next
		t = substr(t, 1, k - 1)
		key = substr(s, 8, 4) substr(s, 2, 2) substr(s, 5, 2) substr(s, 13, 2) substr(s, 16, 2) substr(s, 19, 2)
		n = split(f, p, "/")
		print key "\t" p[n] "\t" t "\t" s
	}'
}

# schema_from_json: a JSON config on stdin -> the value of its "runtime_schema" key (nothing if absent)
schema_from_json() {
	grep -o '"runtime_schema" *: *"[^"]*"' | head -1 | sed 's/.*"\([^"]*\)"$/\1/'
}

# gid_verdict NEW_GID LIVE_BEFORE OLD_BLOCKS -> the group id reuse sentence. LIVE_BEFORE 1: the id was a group row
# before the kill. OLD_BLOCKS: blocks of 1000 the old world handed out (its zone connections; empty: unknown). It
# is a lower bound: a zone that used up its block asks for another (ServerOP_GroupIDReq), which world does not log.
gid_verdict() {
	local g=$1 live=$2 ob=$3 blk where
	blk=$(((g - 1) / 1000 + 1))
	where="block $blk (ids $(((blk - 1) * 1000 + 1))-$((blk * 1000)), what the new world gives its zone connection number $blk)"
	if [ "$live" = 1 ]; then
		echo "new group id $g equals a group id from before the kill (still live in a zone): reused; it is in $where"
	elif [ -z "$ob" ]; then
		echo "new group id $g is in $where; the old world's log was not found, so whether it had handed that block out is unknown"
	elif [ "$blk" -le "$ob" ]; then
		echo "new group id $g is in $where; the old world had handed out at least $ob blocks (ids 1-$((ob * 1000))), so a zone that lived through the kill holds or held the same ids: the counter started again"
	else
		echo "new group id $g is in $where, above the $ob blocks the old world's log shows (ids 1-$((ob * 1000))); the old world may have handed out more on ServerOP_GroupIDReq, which it does not log"
	fi
}

self_test() {
	local failed=0
	t() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: got '$2', want '$3'"; failed=1; fi; }
	t "12:05 am" "$(eq_minutes '12:05 am')" 5
	t "01:00 am" "$(eq_minutes '01:00 am')" 60
	t "12:30 pm" "$(eq_minutes '12:30 pm')" 750
	t "10:00 pm" "$(eq_minutes '10:00 pm')" 1320
	t "11:59 pm" "$(eq_minutes '11:59 pm')" 1439
	eq_minutes '10:00 xm' >/dev/null && { echo "FAIL bad am/pm accepted"; failed=1; } || echo "PASS bad am/pm refused"
	t "log stamp UTC" "$(log_epoch '[12-13-2026 15:54:47]' +0000)" "$(date -u -d '2026-12-13 15:54:47' +%s)"
	t "log stamp +0100" "$(log_epoch '[12-13-2026 15:54:47] [Zone] x' +0100)" "$(date -u -d '2026-12-13 14:54:47' +%s)"
	# 300 real seconds = 100 EQ minutes: 10:00 pm then 11:40 pm is no jump
	t "clock ran on" "$(eq_jump 1320 1000 1420 1300)" 0
	# across EQ midnight: 11:50 pm + 30 s = 12:00 am
	t "clock over midnight" "$(eq_jump 1430 1000 0 1030)" 0
	# 10 real minutes lost (200 EQ minutes back)
	t "clock went back" "$(eq_jump 1320 1000 1220 1300)" -200
	t "clock went ahead" "$(eq_jump 0 0 5 0)" 5
	t "kept" "$(verdict 3 3)" kept
	t "wiped" "$(verdict 3 0)" wiped
	t "empty" "$(verdict 0 0)" "empty (scenario missing?)"
	t "partly" "$(verdict 4 1)" "partly lost (3 rows)"
	t "more" "$(verdict 1 3)" "more rows (2 new)"
	t "key UTC" "$(epoch_key "$(date -u -d '2026-12-13 15:54:47' +%s)" +0000)" 20261213155447
	t "key -0500" "$(epoch_key "$(date -u -d '2026-12-13 03:00:00' +%s)" -0500)" 20261212220000
	t "broadcast row" "$(echo '/server/logs/zone/qeynos_version_0_inst_id_0_port_7000_200.log:[12-13-2026 15:54:47] [Zone] [Info] Time Broadcast Packet: EQTime [01:05 am]' | bcast_rows)" \
		"$(printf '20261213155447\tqeynos_version_0_inst_id_0_port_7000_200.log\t01:05 am\t[12-13-2026 15:54:47]')"
	t "broadcast row without time" "$(echo '/x/a.log:[12-13-2026 15:54:47] Time Broadcast Packet' | bcast_rows)" ""
	t "schema from hailstorm.json" "$(printf '{\n "database": { "runtime_schema": "peq_runtime", "logs_schema": "peq_logs" }\n}\n' | schema_from_json)" peq_runtime
	t "schema absent" "$(echo '{ "server": { "database": { "db": "peq" } } }' | schema_from_json)" ""
	t "gid live" "$(gid_verdict 5 1 3 | grep -o "^new group id 5 equals a group id from before the kill")" "new group id 5 equals a group id from before the kill"
	# the review's case: old world handed out 3 blocks, the new group lands in the new world's third block
	t "gid in old blocks" "$(gid_verdict 2001 0 3)" "new group id 2001 is in block 3 (ids 2001-3000, what the new world gives its zone connection number 3); the old world had handed out at least 3 blocks (ids 1-3000), so a zone that lived through the kill holds or held the same ids: the counter started again"
	t "gid above old blocks" "$(gid_verdict 3001 0 3 | grep -o 'above the 3 blocks')" "above the 3 blocks"
	t "gid unknown" "$(gid_verdict 1 0 '' | grep -o 'unknown$')" unknown
	# the whole run against a fake docker and database
	bash "$(cd "$(dirname "$0")" && pwd)/test/w5_0_mock_run.sh" || failed=1
	[ $failed = 0 ] && echo "self-test: all passed" || echo "self-test: FAILED"
	return $failed
}

# ---------------------------------------------------------------------------------------------------------------
# Live helpers

now() { date +%s.%N | cut -c1-14; }
since() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.1f", b - a }'; }
dx() { docker exec "$container" "$@"; }
# db ARGS...: the mariadb client on the player database (MARIADB, or the DB container's own credentials)
db() {
	if [ -n "${MARIADB:-}" ]; then
		eval "$MARIADB \"\$@\""
	else
		# shellcheck disable=SC2016 # the variables expand in the DB container
		docker exec -i hailstorm-db sh -c 'exec mariadb -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" "$@"' sh "$@"
	fi
}
sql() { db --batch --skip-column-names -e "$1"; }
sqlh() { db --batch -e "$1"; }
note() { echo "$*" >&2; }

# live (not zombie) processes named NAME in the container, as "pid pid ..."
pids() {
	# shellcheck disable=SC2016 # expands in the container
	dx sh -c 'for p in $(pgrep -x "$1"); do grep -qs "^State:.*Z" /proc/$p/status || echo $p; done' sh "$1" 2>/dev/null |
		sort -n | tr '\n' ' '
}
world_pids() { pids world; }
zone_pids() { pids zone; }
# without WORDS: the words of LIST not in WORDS
minus() { local w out=; for w in $1; do echo " $2 " | grep -q " $w " || out="$out$w "; done; echo "$out"; }

# runtime_db: the schema of merchantlist_temp. W50_RUNTIME_DB, else database.runtime_schema from hailstorm.json (it
# wins over eqemu_config.json, databases.md), else eqemu_config.json's, else the player database
runtime_db() {
	if [ -n "${W50_RUNTIME_DB:-}" ]; then echo "$W50_RUNTIME_DB"; return; fi
	local s f
	for f in /server/hailstorm.json /server/eqemu_config.json; do
		# shellcheck disable=SC2016 # expands in the container
		s=$(dx sh -c 'cat "$1" 2>/dev/null' sh "$f" | schema_from_json)
		[ -n "$s" ] && { echo "$s"; return; }
	done
	sql 'SELECT DATABASE()'
}

# snap_q FILE SQL: one query into FILE; a failed query is an error (not zero rows)
snap_q() {
	if ! sqlh "$2" >"$1" 2>"$1.err"; then
		note "FAIL snapshot query for ${1##*/}: $(head -2 "$1.err" | tr '\n' ' ')"
		return 1
	fi
	rm -f "$1.err"
}

# snapshot DIR: one TSV per table (with a header), and counts.tsv. Returns 1 if any query failed.
snapshot() {
	local dir=$1 rt bad=0
	mkdir -p "$dir"
	rt=$(runtime_db)
	[ -n "$rt" ] || { note "FAIL no runtime schema and no player database name"; return 1; }
	echo "$rt" >"$dir/runtime_schema.txt"
	snap_q "$dir/group_id.tsv" 'SELECT * FROM group_id ORDER BY group_id, character_id' || bad=1
	snap_q "$dir/group_leaders.tsv" 'SELECT * FROM group_leaders ORDER BY gid' || bad=1
	snap_q "$dir/raid_members.tsv" 'SELECT * FROM raid_members ORDER BY raidid, charid' || bad=1
	snap_q "$dir/raid_details.tsv" 'SELECT * FROM raid_details ORDER BY raidid' || bad=1
	snap_q "$dir/raid_leaders.tsv" 'SELECT * FROM raid_leaders ORDER BY rid, gid' || bad=1
	snap_q "$dir/guild_online.tsv" 'SELECT char_id, guild_id FROM guild_members WHERE online = 1 ORDER BY char_id' || bad=1
	snap_q "$dir/trader.tsv" 'SELECT * FROM trader ORDER BY char_id, slot_id' || bad=1
	snap_q "$dir/buyer.tsv" 'SELECT * FROM buyer ORDER BY id' || bad=1
	snap_q "$dir/merchantlist_temp.tsv" "SELECT * FROM \`$rt\`.merchantlist_temp ORDER BY zone_id, instance_id, npcid, slot" || bad=1
	snap_q "$dir/eqtime.tsv" 'SELECT * FROM eqtime' || bad=1
	# the group members' zones (character_data.zone_id is the last saved zone)
	snap_q "$dir/group_zones.tsv" 'SELECT g.group_id, g.name, c.zone_id, c.zone_instance FROM group_id g
	      LEFT JOIN character_data c ON c.id = g.character_id ORDER BY g.group_id, g.name' || bad=1
	snap_q "$dir/rules.tsv" "SELECT rule_name, rule_value FROM rule_values WHERE rule_name IN
	      ('World:ClearTempMerchantlist', 'World:BootHour') ORDER BY rule_name" || bad=1
	: >"$dir/counts.tsv"
	local f
	for f in group_id group_leaders raid_members raid_details raid_leaders guild_online trader buyer merchantlist_temp; do
		printf '%s\t%s\n' "$f" "$(($(wc -l <"$dir/$f.tsv") > 0 ? $(wc -l <"$dir/$f.tsv") - 1 : 0))" >>"$dir/counts.tsv"
	done
	return $bad
}

count() { awk -F'\t' -v t="$2" '$1 == t { print $2 }' "$1/counts.tsv"; }

# scenario_check DIR: prints what is missing (nothing when complete)
scenario_check() {
	local dir=$1 spread
	spread=$(awk -F'\t' 'NR > 1 && $3 != "" && !seen[$1 FS $3 "." $4]++ { n[$1]++ }
		END { for (g in n) if (n[g] > 1) c++; print c + 0 }' "$dir/group_zones.tsv")
	[ "$spread" -gt 0 ] || echo "a group with members in two zones"
	[ "$(count "$dir" trader)" -gt 0 ] || echo "a trader in the bazaar (trader rows)"
	[ "$(count "$dir" merchantlist_temp)" -gt 0 ] || echo "an item sold to a merchant (merchantlist_temp rows)"
	[ "$(count "$dir" guild_online)" -gt 0 ] || echo "a guild member online (guild_members.online)"
}

# wait_line LOG REGEX SECONDS -> prints the host time it was first seen, or nothing on timeout
wait_line() {
	local end
	end=$(($(date +%s) + $3))
	while [ "$(date +%s)" -lt "$end" ]; do
		if dx grep -q -- "$2" "$1" 2>/dev/null; then now; return 0; fi
		sleep 0.25
	done
	return 1
}

run() {
	local out=${W50_OUT:-./w5_0-$(date +%Y%m%d-%H%M%S)}
	mkdir -p "$out"
	out=$(cd "$out" && pwd)
	command -v docker >/dev/null || { echo "FAIL docker is not on PATH"; return 1; }
	dx true 2>/dev/null || { echo "FAIL container $container is not running"; return 1; }

	local old_world zones_before tz
	old_world=$(world_pids)
	zones_before=$(zone_pids)
	tz=$(dx date +%z)
	[ -n "$old_world" ] || { echo "FAIL no world process in $container"; return 1; }
	note "world pid(s): $old_world; zone pids: $zones_before"

	note "snapshot before"
	snapshot "$out/before" || { echo "FAIL a snapshot query failed before the kill (see above); world was not touched"; return 1; }
	local missing
	missing=$(scenario_check "$out/before")
	if [ -n "$missing" ]; then
		echo "Scenario incomplete; missing:"
		echo "$missing" | sed 's/^/  - /'
		if [ "${W50_FORCE:-0}" != 1 ]; then
			echo "Set it up (world-ha.md 1.8, or w5_0_scenario.sh start), or set W50_FORCE=1 to measure anyway."
			return 2
		fi
	fi
	# the blocks of 1000 group ids the old world handed out: one per zone connection in its log (gid_verdict)
	local old_blocks old_wlog=/server/logs/world_${old_world%% *}.log
	old_blocks=$(dx grep -c 'New Zone Server connection' "$old_wlog" 2>/dev/null | head -1)
	[ -n "$old_blocks" ] || note "old world's log $old_wlog not found; group id reuse will read unknown"
	awk -F'\t' 'NR > 1 { print $1 }' "$out/before/group_id.tsv" | sort -un >"$out/before/group_ids.txt"

	# 2. the kill
	local t_kill t_gone t_pid t_listen t_accept t_login t_zones started_by=launcher new_world
	t_kill=$(now)
	dx pkill -9 -x world
	local end=$(($(date +%s) + 10))
	while [ "$(date +%s)" -lt "$end" ] && [ "$(minus "$old_world" "$(minus "$old_world" "$(world_pids)")")" != "" ]; do
		sleep 0.1
	done
	t_gone=$(now)
	note "world killed at $t_kill"

	# 3. the new world
	end=$(($(date +%s) + ${W50_RESTART_WAIT:-30}))
	new_world=
	while [ "$(date +%s)" -lt "$end" ]; do
		new_world=$(minus "$(world_pids)" "$old_world")
		[ -n "$new_world" ] && break
		sleep 0.2
	done
	if [ -z "$new_world" ]; then
		if [ "${W50_START_WORLD:-1}" != 1 ]; then
			echo "FAIL no new world after ${W50_RESTART_WAIT:-30} s"
			return 1
		fi
		note "nobody started world in ${W50_RESTART_WAIT:-30} s; starting it"
		started_by=script
		dx sh -c 'cd /server && nohup ./bin/world >/dev/null 2>&1 &'
		end=$(($(date +%s) + 15))
		while [ "$(date +%s)" -lt "$end" ]; do
			new_world=$(minus "$(world_pids)" "$old_world")
			[ -n "$new_world" ] && break
			sleep 0.2
		done
		[ -n "$new_world" ] || { echo "FAIL world did not start"; return 1; }
	fi
	t_pid=$(now)
	new_world=${new_world%% *}
	local wlog=/server/logs/world_${new_world}.log
	note "new world pid $new_world, log $wlog"

	# 4. boot timings, from the host's clock as each line appears
	local zone_wait=${W50_ZONE_WAIT:-120} nz
	nz=$(echo "$zones_before" | wc -w)
	t_listen=$(wait_line "$wlog" 'Server (TCP) listener started' "$zone_wait") || t_listen=
	t_accept=$(wait_line "$wlog" 'Accepting \[' "$zone_wait") || t_accept=
	t_login=$(wait_line "$wlog" 'Connected to Loginserver' 30) || t_login=
	t_zones=
	end=$(($(date +%s) + zone_wait))
	local seen=0
	while [ "$(date +%s)" -lt "$end" ]; do
		seen=$(dx grep -c 'New Zone Server connection' "$wlog" 2>/dev/null | head -1)
		seen=${seen:-0}
		if [ "$seen" -ge "$nz" ]; then t_zones=$(now); break; fi
		sleep 0.25
	done
	note "zones reconnected: $seen of $nz"
	dx cat "$wlog" >"$out/world_new.log" 2>/dev/null

	# 5. settle, snapshot after
	sleep "${W50_SETTLE:-10}"
	note "snapshot after"
	snapshot "$out/after" || { echo "FAIL a snapshot query failed after the restart (see above)"; return 1; }
	local zones_after
	zones_after=$(zone_pids)

	# 6. group id reuse, and 7. a zone booted after the restart (both usually from W50_AFTER_CMD)
	local new_gid= reuse="not measured"
	if [ -n "${W50_AFTER_CMD:-}" ]; then
		note "running W50_AFTER_CMD"
		sh -c "$W50_AFTER_CMD" >"$out/after_cmd.log" 2>&1 &
	fi
	local gwait=${W50_NEW_GROUP_WAIT:-$([ -n "${W50_AFTER_CMD:-}" ] && echo 120 || echo 0)}
	if [ "$gwait" -gt 0 ]; then
		note "waiting up to $gwait s for a new group (form one now if W50_AFTER_CMD does not)"
		awk -F'\t' 'NR > 1 { print $1 }' "$out/after/group_id.tsv" | sort -un >"$out/after/group_ids.txt"
		end=$(($(date +%s) + gwait))
		while [ "$(date +%s)" -lt "$end" ]; do
			new_gid=$(sql 'SELECT DISTINCT group_id FROM group_id ORDER BY group_id' |
				grep -vxFf <(cat "$out/after/group_ids.txt"; echo) | head -1)
			[ -n "$new_gid" ] && break
			sleep 1
		done
		if [ -z "$new_gid" ]; then
			reuse="no new group in $gwait s"
		else
			reuse=$(gid_verdict "$new_gid" "$(grep -qx "$new_gid" "$out/before/group_ids.txt" && echo 1 || echo 0)" "$old_blocks")
		fi
	fi

	# 7. the EQ clock. Zones that lived through the kill keep the old world's clock and never ask again
	# (Zone::GetTimeSync); only a zone booted after the restart shows the new world's clock.
	local kill_key cwait bc="$out/broadcasts.tsv" clock="$out/clock.tsv"
	kill_key=$(epoch_key "${t_kill%.*}" "$tz")
	cwait=${W50_CLOCK_WAIT:-$([ -n "${W50_AFTER_CMD:-}" ] && echo 120 || echo 0)}
	# shellcheck disable=SC2016 # expands in the container
	bcast() { dx sh -c 'grep -H "Time Broadcast Packet" /server/logs/zone/*.log 2>/dev/null' | bcast_rows | sort; }
	end=$(($(date +%s) + cwait))
	bcast >"$bc"
	while [ "$(date +%s)" -lt "$end" ] && ! awk -F'\t' -v k="$kill_key" '$1 >= k { f = 1 } END { exit !f }' "$bc"; do
		sleep 2
		bcast >"$bc"
	done
	local ref ref_min ref_epoch
	ref=$(awk -F'\t' -v k="$kill_key" '$1 < k' "$bc" | tail -1)
	printf 'zone_log\tsynced\teq_time\tjump_eq_min\n' >"$clock"
	if [ -n "$ref" ]; then
		ref_min=$(eq_minutes "$(echo "$ref" | cut -f3)")
		ref_epoch=$(log_epoch "$(echo "$ref" | cut -f4)" "$tz")
	fi
	local key file tm st first=
	while IFS=$'\t' read -r key file tm st; do
		[ -n "$key" ] || continue
		case " $first " in *" $file "*) continue ;; esac
		first="$first $file"
		local j="no reference before the kill" note2=
		# a log with a line before the kill too is a zone process that lived through it and synced again
		awk -F'\t' -v k="$kill_key" -v f="$file" '$1 < k && $2 == f { x = 1 } END { exit !x }' "$bc" &&
			note2=" (lived through the kill and synced again)"
		[ -n "$ref" ] && j=$(eq_jump "$ref_min" "$ref_epoch" "$(eq_minutes "$tm")" "$(log_epoch "$st" "$tz")")
		printf '%s%s\t%s\t%s\t%s\n' "$file" "$note2" "$st" "$tm" "$j" >>"$clock"
	done < <(awk -F'\t' -v k="$kill_key" '$1 >= k' "$bc")

	# the report
	# ago TIME TEXT: seconds from the kill to TIME, or TEXT when TIME is empty
	ago() { if [ -n "$1" ]; then since "$t_kill" "$1"; else echo "$2"; fi; }
	{
		echo "## W5-0 measurement, $(date -u '+%Y-%m-%d %H:%M UTC')"
		echo
		echo "World pid ${old_world% } killed with kill -9; new world pid $new_world, started by the $started_by."
		echo "Zone processes up before: $nz; still the same processes after: $(for p in $zones_before; do echo " $zones_after " | grep -q " $p " && echo x; done | wc -l)."
		echo
		echo "| Boot step (seconds after the kill) | Time |"
		echo "|---|---|"
		echo "| old world gone | $(since "$t_kill" "$t_gone") |"
		echo "| new world process | $(since "$t_kill" "$t_pid") |"
		echo "| servertalk listener | $(ago "$t_listen" "not seen") |"
		echo "| accepting clients | $(ago "$t_accept" "not seen") |"
		echo "| login server connected | $(ago "$t_login" "not seen") |"
		echo "| every zone reconnected ($seen of $nz) | $(ago "$t_zones" "not all") |"
		echo
		echo "World's own log, first line to \"Accepting\": $(head -1 "$out/world_new.log" | cut -c2-20) to $(grep -m1 'Accepting \[' "$out/world_new.log" | cut -c2-20)."
		echo "Content registry line: $(grep -m1 -o 'Content registry: ready in \[[0-9]*\] ms' "$out/world_new.log" || echo 'no line')."
		echo
		echo "| Table (world-ha.md 1.1) | Rows before | Rows after | Result |"
		echo "|---|---|---|---|"
		local tb b2 a2
		for tb in group_id group_leaders raid_members raid_details raid_leaders guild_online trader buyer merchantlist_temp; do
			b2=$(count "$out/before" "$tb")
			a2=$(count "$out/after" "$tb")
			echo "| $tb | $b2 | $a2 | $(verdict "$b2" "$a2") |"
		done
		echo
		echo "eqtime row before: $(tail -n +2 "$out/before/eqtime.tsv" | tr '\t' ' '); after: $(tail -n +2 "$out/after/eqtime.tsv" | tr '\t' ' ')."
		echo "Rules: $(tail -n +2 "$out/before/rules.tsv" | tr '\t' '=' | tr '\n' ' ')(no row: the ruletypes.h default)."
		echo
		echo "EQ clock (jump in EQ minutes; one EQ minute is 3 real seconds; within +-2 is the log's resolution). Zones that"
		echo "lived through the kill keep the old world's clock: Zone::GetTimeSync asks only while zone_has_current_time is"
		echo "false, and only a zone shutdown clears it. The new world's clock shows in zones booted after the restart:"
		echo
		if [ -n "$ref" ]; then
			echo "Reference, the last time broadcast before the kill: $(echo "$ref" | cut -f2) $(echo "$ref" | cut -f4) $(echo "$ref" | cut -f3)."
		else
			echo "Reference: no time broadcast before the kill in /server/logs/zone."
		fi
		echo
		if [ "$(wc -l <"$clock")" -gt 1 ]; then
			echo "| Zone log (synced after the kill) | Synced | EQ time | Jump |"
			echo "|---|---|---|---|"
			tail -n +2 "$clock" | awk -F'\t' '{ printf "| %s | %s | %s | %s |\n", $1, $2, $3, $4 }'
		else
			echo "No zone synced its time after the kill$([ "$cwait" -gt 0 ] && echo " in $cwait s"): world's new clock not seen (boot a zone: W50_CLOCK and W50_CLOCK_ZONE with \`w5_0_scenario.sh after\`)."
		fi
		echo
		echo "Group id reuse: $reuse."
		[ -n "$missing" ] && echo && echo "Scenario was incomplete (W50_FORCE): $(echo "$missing" | tr '\n' ';')"
		echo
		echo "Old world's zone connections (group id blocks handed out): ${old_blocks:-unknown}; the new world's: $seen."
		echo
		echo "Files: $out (before/, after/, world_new.log, broadcasts.tsv, clock.tsv)."
	} | tee "$out/report.md"
	return 0
}

case ${1:-} in
self-test) self_test ;;
snapshot) [ $# -eq 2 ] || { sed -n '5,9p' "$0"; exit 2; }; snapshot "$2" || exit 1; cat "$2/counts.tsv" ;;
# check: exit 1 (and a FAIL line) when a query failed, so a caller never reads that as "nothing missing"
check) [ $# -eq 2 ] || { sed -n '5,9p' "$0"; exit 2; }; snapshot "$2" || { echo "FAIL a snapshot query failed"; exit 1; }
	scenario_check "$2" ;;
run) run ;;
*) sed -n '2,10p' "$0"; exit 2 ;;
esac
