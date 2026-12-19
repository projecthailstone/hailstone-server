#!/usr/bin/env bash
# World side of the leases, slice W5-4b live checks (docs/server/world-ha.md 4.1-4.3, 5.4, 5.6; step5-plan.md
# W5-4b): (a), (b), (d) and (e) of world-ha.md 16 with cluster.warm_boot true, and the flag-off case. Test (c) (a
# planned move of the bazaar, then kill -9 of its host) is S5-20's. Run on the Docker host of the test server, with
# world, zones and ucs built from the W5-4b branch, Hailstorm:LeaseMode 2, zones up (bazaar among them).
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> \
#     utils/world_ha/smoke/w5_4b_warm.sh HOST[:PORT] USER_A PASS_A CHAR_A USER_B PASS_B CHAR_B [PARTS...]
#
#   SQL            runs SQL on its stdin against the player database. Never printed. Writes only: trader rows of
#                  CHAR_A and of the made-up character id 999999 (removed at the end) and nothing else.
#   CHAR_A, CHAR_B GMs (status 255) on different accounts, not grouped. CHAR_A has a bind point (slot 4, "home")
#                  in another zone than the bazaar for part gohome.
#   HSC_CONTAINER  the server container (default hailstorm-server): logs in /server/logs, hailstorm.json in /server
#                  (cluster.warm_boot is set by the script with jq and the file put back at the end)
#   DB_CONTAINER   the DB container for part dbpause (default hailstorm-db)
#   RESTART_WAIT   the most seconds to wait for a new world (default 240); SETTLE seconds after it (default 25: the
#                  resync wait of at most 10 s and the 15 s grace before the clears)
#   PARTS          any of: warm dbpause refuse rof2refuse hsrefuse delete gohome flagoff (default: all eight, in that
#                  order). rof2refuse needs a tester at a stock RoF2 client; hsrefuse, delete and gohome a tester at the
#                  Hailstone client
#                  (they print what to do and wait for Enter). refuse and rof2refuse need World:EnforceCharacterLimitAtLogin
#                  false (the default) so a second login of an account in game reaches character select.
#   SELECT_MESSAGE 1 when PLAYPROBE is built from a client with W5-4nc (it advertises capability bit 4): part refuse
#                  then wants world's "select message sent" and the sentence in the probe's output. 0 (the default)
#                  wants "stock popup only" (a probe without bit 4 is treated as a stock client) and "That zone is not
#                  available"; with SELECT_MESSAGE=1 the sentence stands in for that line. A probe built from client
#                  branch zone-resume asks for bit 4 unless told not to: without SELECT_MESSAGE=1 the script passes
#                  it --nocap select-message (when the probe knows that name), so it stands in for a stock client.
#
# Parts (each prints PASS/FAIL lines; the script exits 1 if any failed):
#   warm     (a) warm_boot true. A and B group in the bazaar; a trader row for A (online) and one for character 999999
#            (no lease) are written; temp merchant rows are counted. world is killed (-9) and comes back. Its log has
#            "WarmBoot: this boot is [warm]" and "WarmBoot: precise clears done"; A's group rows and trader row are
#            there, 999999's is gone; merchantlist_temp has as many rows as before; both quests pass (still grouped).
#   dbpause  (b) warm_boot true. The same, but the DB container is paused 20 s and unpaused: world loses its leader
#            lock and restarts (W5-1b), warm; groups and A's trader row survive.
#   refuse   owner answer 2026-12-14, automated. A stays in game (playprobe); the zone process holding A's lease is
#            frozen (kill -STOP, the pid from hs_holders) so it can neither drop A nor release the lease, and a second
#            playprobe logs in A's account and enters CHAR_A. world logs that the login is held, then "[CHAR_A] character
#            [..] refused at character select: This character is still logged in elsewhere. ..." about 5 s later; the
#            second client gets OP_ZoneUnavail and is back at character select ("That zone is not available"), not
#            stuck at entering world. The zone is thawed (kill -CONT) at once after, and the first session goes on or is
#            dropped (either is fine).
#   rof2refuse  the same with a tester at a STOCK RoF2 client instead of the second playprobe: the client must show its
#            zone-unavailable popup and stay usable at character select (not hang at entering world); the tester then
#            enters CHAR_A again once the zone is thawed and it must get in. world's line ends "stock popup only" (a
#            stock client never gets OP_HailstoneSelectMessage, slice W5-4n).
#   hsrefuse the same with a tester at the HAILSTONE client (with W5-4nc, so bit 4): world's line ends "select message
#            sent"; the client shows "This character is still logged in elsewhere. Try again in a few seconds." at
#            character select in place of the generic popup, stays usable, and gets in once the zone is thawed.
#   delete   (d) A stays in game (playprobe). The tester logs in A's account with the Hailstone client and deletes
#            CHAR_A at character select. world logs "Leases: delete of [CHAR_A] ... refused" and the character is not
#            deleted.
#   gohome   (e) A stays in game. The tester logs in A's account and presses "Go Home" on CHAR_A at character
#            select (World:EnableReturnHomeButton true, World:MinOfflineTimeToReturnHome 0 for the test). world logs
#            that A's login waits for the lease, then the intents [bind ...] sent; a zone logs "world's intents [bind
#            ...] applied"; A's character_data zone is its bind zone; the tester sends a /tell to CHAR_B (or any
#            channel) and confirms chat works (the mail key world set at EnterWorld was not overwritten by the old
#            session's last save).
#   flagoff  warm_boot false. As warm: the boot is [cold] ("cluster.warm_boot is false"), the group rows and both
#            trader rows are gone (today's clears).
#
# A refused second login (owner answer 2026-12-14): a stock RoF2 client cannot show custom text at character select,
# so world sends OP_ZoneUnavail (the client shows its own "zone unavailable" popup and stays at character select) and
# logs "refused at character select: This character is still logged in elsewhere. Try again in a few seconds.". A
# Hailstone client with capability bit 4 is sent the sentence first, in OP_HailstoneSelectMessage (0x1446, slice
# W5-4n, world-ha.md 5.11), and shows it in place of the popup.
set -u
[ $# -ge 7 ] && [ -n "${SQL:-}" ] || { sed -n '7,26p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
db_container=${DB_CONTAINER:-hailstorm-db}
probe=${PLAYPROBE:-playprobe}
host=$1 ua=$2 pa=$3 ca=$4 ub=$5 pb=$6 cb=$7
shift 7
parts=${*:-warm dbpause refuse rof2refuse hsrefuse delete gohome flagoff}
work=$(mktemp -d)
logs=${W54B_LOGS:-/tmp/w5_4b}
mkdir -p "$logs"
fail=0
db_paused=0
zone_frozen=
json_saved=0
fake=999999
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
note() { echo "NOTE $*"; }

sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>>"$work/sql.err"; }
world_pid() { docker exec "$container" pgrep -x world | head -1; }
world_log() { docker exec "$container" sh -c "cat /server/logs/world_$1.log 2>/dev/null"; }
newest_world_log() { docker exec "$container" sh -c 'cat "$(ls -t /server/logs/world_*.log | head -1)"'; }
zone_logs_since() {
	local since
	since=$(date -u -d "@$1" '+%Y-%m-%d %H:%M:%S')
	docker exec "$container" sh -c 'find /server/logs/zone -name "*.log" -newermt "@'"$(($1 - 1))"'" -exec cat {} + 2>/dev/null' |
		awk -v since="$since" '{ t = substr($0, 8, 4) "-" substr($0, 2, 2) "-" substr($0, 5, 2) " " substr($0, 13, 8) } t >= since'
}

set_json() { # set_json JQ_PATH VALUE: one key of /server/hailstorm.json (the original is kept once, put back at the end)
	if [ "$json_saved" = 0 ]; then
		docker exec "$container" sh -c 'cp -p /server/hailstorm.json /server/hailstorm.json.w5_4b 2>/dev/null || echo "{}" >/server/hailstorm.json.w5_4b' &&
			json_saved=1
	fi
	docker exec "$container" sh -c "f=/server/hailstorm.json; [ -f \$f ] || echo '{}' >\$f; jq '$1 = $2' \$f >\$f.new && mv \$f.new \$f"
}
set_warm() { # set_warm true|false: cluster.warm_boot in /server/hailstorm.json (the original is kept once)
	if [ "$json_saved" = 0 ]; then
		docker exec "$container" sh -c 'cp -p /server/hailstorm.json /server/hailstorm.json.w5_4b 2>/dev/null || echo "{}" >/server/hailstorm.json.w5_4b' &&
			json_saved=1
	fi
	docker exec "$container" sh -c "f=/server/hailstorm.json; [ -f \$f ] || echo '{}' >\$f; jq '.cluster.warm_boot = $1' \$f >\$f.new && mv \$f.new \$f" ||
		{ failed "could not set cluster.warm_boot $1"; return 1; }
	note "cluster.warm_boot $1 (read by the next world)"
}

cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	[ "$db_paused" = 1 ] && docker unpause "$db_container" >/dev/null 2>&1
	[ -n "$zone_frozen" ] && docker exec "$container" kill -CONT "$zone_frozen" >/dev/null 2>&1
	sql "DELETE FROM trader WHERE char_id = $fake" >/dev/null
	if [ "$json_saved" = 1 ]; then
		docker exec "$container" sh -c 'mv /server/hailstorm.json.w5_4b /server/hailstorm.json' &&
			note "hailstorm.json put back (the running world keeps what it read; restart it to drop the test's flag)"
	fi
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

ida=$(sql "SELECT id FROM character_data WHERE name = '$ca' AND deleted_at IS NULL")
idb=$(sql "SELECT id FROM character_data WHERE name = '$cb' AND deleted_at IS NULL")
[ -n "$ida" ] && [ -n "$idb" ] || { echo "no character [$ca] or [$cb] (or SQL cannot reach the player database)"; exit 2; }
bazaar=151 # the bazaar's zone id

quest() { # quest FILE HOLD -> path of a filled-in copy
	sed -e "s/%A%/$ca/g" -e "s/%B%/$cb/g" -e "s/%HOLD%/$2/g" "$here/$1" >"$work/$1.$$"
	echo "$work/$1.$$"
}
play() { # play NAME USER PASS CHAR QUEST SECONDS (background; log $work/NAME.log)
	timeout $(($6 + 150)) stdbuf -oL "$probe" "$host" "$2" "$3" --char "$4" --seconds "$6" --quest "$5" >"$work/$1.log" 2>&1
}
group_rows() { sql "SELECT COUNT(*) FROM group_id WHERE character_id IN ($ida, $idb)"; }
trader_has() { sql "SELECT COUNT(*) FROM trader WHERE char_id = $1"; }
# merchantlist_temp is a runtime table: on a split server it is in database.runtime_schema, not in the player schema
merchant_temp() {
	local rt
	rt=$(docker exec "$container" jq -r '.database.runtime_schema // empty' /server/hailstorm.json 2>/dev/null)
	[[ $rt =~ ^[A-Za-z0-9_]*$ ]] || rt=
	sql "SELECT COUNT(*) FROM ${rt:+\`$rt\`.}merchantlist_temp"
}
seed_traders() {
	sql "DELETE FROM trader WHERE char_id IN ($ida, $fake)"
	sql "INSERT INTO trader (char_id, item_id, item_sn, item_charges, item_cost, slot_id, char_entity_id, char_zone_id, char_zone_instance_id, active_transaction, listing_date) VALUES ($ida, 13005, 900001, 1, 1, 0, 0, $bazaar, 0, 0, NOW()), ($fake, 13005, 900002, 1, 1, 0, 0, $bazaar, 0, 0, NOW())" ||
		{ failed "could not write the test trader rows (trader's columns differ?)"; return 1; }
}

# wait_new_world OLD_PID: waits for another world connected to the loginserver; sets new_pid
wait_new_world() {
	local waited=0
	while :; do
		new_pid=$(world_pid)
		if [ -n "$new_pid" ] && [ "$new_pid" != "$1" ] &&
			docker exec "$container" sh -c "grep -q 'Connected to Loginserver' /server/logs/world_$new_pid.log 2>/dev/null"; then
			break
		fi
		[ "$waited" -ge "${RESTART_WAIT:-240}" ] && { failed "no new world within ${RESTART_WAIT:-240} s"; return 1; }
		sleep 2
		waited=$((waited + 2))
	done
	note "world $1 -> $new_pid (about $waited s)"
	sleep "${SETTLE:-25}"
}

# grouped_restart NAME HOW EXPECT: A and B group, traders are seeded, world restarts by HOW (kill or dbpause), and the
# state after it is checked against EXPECT (warm or cold)
grouped_restart() {
	local name=$1 how=$2 expect=$3 old g0 m0 m1 g1 wl pid_a pid_b
	play "${name}_a" "$ua" "$pa" "$ca" "$(quest w5_4b_group_a.quest 200)" 260 & pid_a=$!
	sleep 2
	play "${name}_b" "$ub" "$pb" "$cb" "$(quest w5_4b_group_b.quest 200)" 260 & pid_b=$!
	sleep 55
	g0=$(group_rows)
	[ "${g0:-0}" -ge 2 ] && pass "$name: A and B are grouped ($g0 group rows)" || failed "$name: A and B are not grouped ($g0 rows)"
	seed_traders || return
	m0=$(merchant_temp)
	old=$(world_pid)
	if [ "$how" = kill ]; then
		docker exec "$container" pkill -9 -x world || { failed "$name: pkill -9 world"; return; }
	else
		docker pause "$db_container" >/dev/null && db_paused=1
		sleep 20
		docker unpause "$db_container" >/dev/null && db_paused=0
		note "$name: the DB was paused 20 s"
	fi
	wait_new_world "$old" || return
	wl=$(world_log "$new_pid")
	printf '%s\n' "$wl" >"$work/${name}_world.log"
	g1=$(group_rows)
	m1=$(merchant_temp)
	if [ "$expect" = warm ]; then
		grep -q 'WarmBoot: this boot is \[warm\]' <<<"$wl" && pass "$name: the boot was warm" || failed "$name: no warm boot line"
		grep -q 'WarmBoot: precise clears done' <<<"$wl" && pass "$name: precise clears ran: $(grep -o 'precise clears done.*' <<<"$wl" | tail -1)" ||
			failed "$name: no 'precise clears done' line"
		[ "$g1" = "$g0" ] && pass "$name: the group rows survived ($g1)" || failed "$name: group rows $g0 -> $g1"
		[ "$(trader_has "$ida")" = 1 ] && pass "$name: A's bazaar listing survived" || failed "$name: A's trader row is gone"
		[ "$(trader_has $fake)" = 0 ] && pass "$name: the listing of a character with no lease was cleared" ||
			failed "$name: character $fake's trader row is still there"
		[ -n "$m0" ] && [ "$m1" = "$m0" ] && pass "$name: merchantlist_temp kept ($m1 rows)" ||
			failed "$name: merchantlist_temp [$m0] -> [$m1] (empty: the count failed)"
	else
		grep -q 'WarmBoot: this boot is \[cold\]: cluster.warm_boot is false' <<<"$wl" && pass "$name: the boot was cold (flag off)" ||
			failed "$name: no cold boot line"
		[ "$g1" = 0 ] && pass "$name: group rows cleared as today" || failed "$name: $g1 group rows left"
		[ "$(trader_has "$ida")$(trader_has $fake)" = 00 ] && pass "$name: trader rows cleared as today" ||
			failed "$name: trader rows left"
	fi
	wait "$pid_a"; wait "$pid_b"
	if [ "$expect" = warm ]; then
		grep -q 'QUEST FAIL' "$work/${name}_a.log" "$work/${name}_b.log" && failed "$name: a quest failed (group lost in game?)" ||
			pass "$name: both players stayed grouped in game"
	fi
	sql "DELETE FROM trader WHERE char_id IN ($ida, $fake)"
}

part_warm() { echo "== warm (a): kill world with a grouped pair and a trader"; set_warm true && grouped_restart warm kill warm; }
part_dbpause() {
	echo "== dbpause (b): pause the DB for 20 s"
	set_warm true || return
	# A paused DB restarts world only when it fences (world.leader.fence true, W5-1b); with fence false (the default,
	# world-ha.md 3.3) it logs "would fence", takes the lock again and runs on, so there is no boot to check. The part
	# turns fence on for its own world (put back with the rest of hailstorm.json at the end) and restarts world once so
	# the new one reads it (and warm_boot true).
	if [ "$(docker exec "$container" jq -r '.world.leader.fence // false' /server/hailstorm.json 2>/dev/null)" != true ]; then
		local old
		set_json .world.leader.fence true || { failed "dbpause: could not set world.leader.fence"; return; }
		note "dbpause: world.leader.fence true for this part; world restarted to read it"
		old=$(world_pid)
		docker exec "$container" pkill -9 -x world || { failed "dbpause: pkill -9 world"; return; }
		wait_new_world "$old" || return
		sleep "${SETTLE:-25}"
	fi
	grouped_restart dbpause dbpause warm
}
part_flagoff() {
	echo "== flagoff: warm_boot false, kill world"
	set_warm false || return
	# the running world read true; the next one reads false and must clear as today
	grouped_restart flagoff kill cold
}

ask() { echo "TESTER: $*"; read -r -p "        press Enter when done " _ </dev/tty; }

# the pid (in the server container) of the zone process holding CHAR_A's lease, empty when A holds none
lease_pid() {
	sql "SELECT h.pid FROM hs_character_online c JOIN hs_holders h ON h.holder_id = c.holder_id AND h.epoch = c.holder_epoch WHERE c.character_id = $ida AND c.state = 1"
}
freeze_zone() { docker exec "$container" kill -STOP "$1" && zone_frozen=$1; }
thaw_zone() { [ -n "$zone_frozen" ] && docker exec "$container" kill -CONT "$zone_frozen"; zone_frozen=; }

# refused_second WHO: A is in game, its zone is frozen, and a second login of CHAR_A comes from WHO (probe or tester)
refused_second() {
	local who=$1 p p2 zpid since wl
	echo "== ${who}: a second login of an in-game character whose zone cannot let go (LeaseMode 2)"
	play "${who}_hold" "$ua" "$pa" "$ca" "$(quest w5_4b_hold.quest 150)" 160 & p=$!
	sleep 40
	zpid=$(lease_pid)
	if [ -z "$zpid" ]; then
		failed "$who: [$ca] holds no lease (is Hailstorm:LeaseMode 2 and is A in game?)"
		kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
		return
	fi
	since=$(newest_world_log | wc -l)
	freeze_zone "$zpid" || { failed "$who: could not freeze zone pid $zpid"; kill "$p" 2>/dev/null; return; }
	note "$who: zone pid $zpid frozen (it holds [$ca]'s lease)"
	if [ "$who" = refuse ]; then
		# a probe built from zone-resume asks for bit 4 by default: without SELECT_MESSAGE=1 it is made a stock client
		local capargs=()
		[ "${SELECT_MESSAGE:-0}" = 1 ] || ! grep -qa 'select-message' "$probe" || capargs=(--nocap select-message)
		timeout 40 stdbuf -oL "$probe" "$host" "$ua" "$pa" --char "$ca" --seconds 5 "${capargs[@]}" >"$work/refuse_second.log" 2>&1 & p2=$!
		sleep 12
	elif [ "$who" = hsrefuse ]; then
		ask "at the HAILSTONE client (W5-4nc): log in account [$ua] and enter the world with [$ca] within 10 s, then note what the client shows"
	else
		ask "at a STOCK RoF2 client: log in account [$ua] and enter the world with [$ca] within 10 s, then note what the client shows"
	fi
	thaw_zone
	note "$who: zone thawed"
	wl=$(newest_world_log | tail -n +"$((since + 1))")
	printf '%s\n' "$wl" >"$work/${who}_world.log"
	grep -qF "[$ca] character [$ida] is held by" <<<"$wl" && pass "$who: world held the second login" ||
		failed "$who: no hold line for [$ca]"
	grep -F "[$ca] character [$ida] refused at character select" <<<"$wl" | grep -qF "still logged in elsewhere" &&
		pass "$who: world refused it: $(grep -F "refused at character select" <<<"$wl" | tail -1)" ||
		failed "$who: no refusal line for [$ca]"
	# W5-4n: which way the player was told
	local told="stock popup only"
	if [ "$who" = hsrefuse ] || { [ "$who" = refuse ] && [ "${SELECT_MESSAGE:-0}" = 1 ]; }; then
		told="select message sent"
	fi
	grep -F "[$ca] character [$ida] refused at character select" <<<"$wl" | grep -qF "; $told)" &&
		pass "$who: world's refusal line says [$told]" || failed "$who: world's refusal line does not say [$told]"
	if [ "$who" = refuse ]; then
		wait "$p2" 2>/dev/null
		# the line the probe shows for the refusal: the generic one, or (bit 4) the sentence in its place
		local shown='That zone is not available'
		[ "${SELECT_MESSAGE:-0}" = 1 ] && shown='This character is still logged in elsewhere'
		grep -q '^\[entering world\]' "$work/refuse_second.log" && grep -qF "$shown" "$work/refuse_second.log" &&
			sed -n '/^\[entering world\]/,$p' "$work/refuse_second.log" | grep -q '^\[character select\]' &&
			pass "$who: the second client got OP_ZoneUnavail and is back at character select" ||
			failed "$who: the second client did not come back to character select (see refuse_second.log)"
		grep -q '^\[in zone\]' "$work/refuse_second.log" && failed "$who: the second client got into a zone"
		if [ "${SELECT_MESSAGE:-0}" = 1 ]; then
			grep -qF "This character is still logged in elsewhere" "$work/refuse_second.log" &&
				pass "$who: the probe got the sentence (OP_HailstoneSelectMessage)" ||
				failed "$who: the probe printed no sentence (see refuse_second.log)"
		fi
	elif [ "$who" = hsrefuse ]; then
		read -r -p "TESTER: did the Hailstone client show 'This character is still logged in elsewhere. Try again in a few seconds.' (not the generic zone-unavailable text) and stay usable at character select? [y/n] " ok </dev/tty
		[ "$ok" = y ] && pass "$who: the Hailstone client showed the sentence at character select" ||
			failed "$who: the Hailstone client did not show the sentence"
		read -r -p "TESTER: now enter the world with [$ca] again; did it get in? [y/n] " ok </dev/tty
		[ "$ok" = y ] && pass "$who: the next login got in" || failed "$who: the next login did not get in"
	else
		read -r -p "TESTER: did the RoF2 client show a popup and stay usable at character select (not stuck entering world)? [y/n] " ok </dev/tty
		[ "$ok" = y ] && pass "$who: the stock RoF2 client handled OP_ZoneUnavail at character select" ||
			failed "$who: the stock RoF2 client did not come back to character select"
		read -r -p "TESTER: now enter the world with [$ca] again; did it get in? [y/n] " ok </dev/tty
		[ "$ok" = y ] && pass "$who: the next login got in" || failed "$who: the next login did not get in"
	fi
	kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
}
part_refuse() { refused_second refuse; }
part_rof2refuse() { refused_second rof2refuse; }
part_hsrefuse() { refused_second hsrefuse; }

part_delete() {
	echo "== delete (d): delete an in-game character at character select"
	local p since
	play delete_hold "$ua" "$pa" "$ca" "$(quest w5_4b_hold.quest 150)" 160 & p=$!
	sleep 40
	since=$(newest_world_log | wc -l)
	ask "in the Hailstone client, log in account [$ua] and delete [$ca] at character select (it is in game)"
	newest_world_log | tail -n +"$((since + 1))" | grep -F "Leases: delete of [$ca]" >"$work/delete.lines"
	grep -q "refused" "$work/delete.lines" && pass "delete: world refused it: $(tail -1 "$work/delete.lines")" ||
		failed "delete: no refusal line for [$ca]"
	[ -n "$(sql "SELECT id FROM character_data WHERE id = $ida AND deleted_at IS NULL")" ] &&
		pass "delete: [$ca] is not deleted" || failed "delete: [$ca] was deleted"
	kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
}

part_gohome() {
	echo "== gohome (e): Go Home while the old session is in game"
	local p since zsince bind zone wl
	bind=$(sql "SELECT zone_id FROM character_bind WHERE id = $ida AND slot = 4")
	[ -n "$bind" ] || { failed "gohome: [$ca] has no bind slot 4"; return; }
	play gohome_hold "$ua" "$pa" "$ca" "$(quest w5_4b_hold.quest 150)" 160 & p=$!
	sleep 40
	since=$(newest_world_log | wc -l)
	zsince=$(date +%s)
	ask "log in account [$ua] in the Hailstone client and press Go Home on [$ca]; once in game, send /tell $cb hello (or speak in a channel)"
	wl=$(newest_world_log | tail -n +"$((since + 1))")
	printf '%s\n' "$wl" >"$work/gohome_world.log"
	grep -qF "[$ca] character [$ida] is held by" <<<"$wl" && pass "gohome: world held the login while the old session was dropped" ||
		note "gohome: no hold line (the old session was gone already)"
	grep -F "Leases: intents [" <<<"$wl" | grep -F "[$ca]" | grep -q "bind" && pass "gohome: world sent the bind intent" ||
		failed "gohome: no bind intent sent for [$ca]"
	zone_logs_since "$zsince" | grep -F "Leases: world's intents [" | grep -F "[$ca]" | grep -q "bind" &&
		pass "gohome: the zone applied it after the lease" || failed "gohome: no zone applied the intents"
	zone=$(sql "SELECT zone_id FROM character_data WHERE id = $ida")
	[ "$zone" = "$bind" ] && pass "gohome: [$ca] is in its bind zone $bind" || failed "gohome: zone $zone, bind $bind"
	read -r -p "TESTER: did the tell (chat) work? [y/n] " ok </dev/tty
	[ "$ok" = y ] && pass "gohome: chat works (mail key kept)" || failed "gohome: chat did not work"
	kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
}

for part in $parts; do
	case $part in
		warm | dbpause | refuse | rof2refuse | hsrefuse | delete | gohome | flagoff) "part_$part" ;;
		*) echo "unknown part $part"; fail=1 ;;
	esac
done
exit $fail
