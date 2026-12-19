#!/usr/bin/env bash
# Zone state, slice S5-12 live check at merge (docs/server/zone-state.md 10.1, 16; step5-plan.md S5-12): an item
# moved into a world container before a kill -9 of the zone process is in exactly one place after the restart. The
# move (Client::SwapItem: object_contents, the inventory rows and the hs_zone_effects kind 7 row) is one transaction,
# the packet's unit with Hailstorm:UnitMode 1 or more and a strict transaction of its own at 0. The takeover part (the
# same item exists once after a crash takeover) is S5-20's. Run on the Docker host of the test server with world and
# zones built from the S5-12 branch (custom migration hs_zone_effects applied) and ZoneState:AllowLoadCommand on.
# Slice WC (zone-state.md 16.13) added the last user by character: world and zones built with it, custom migration
# object_contents.hs_last_user applied. The same character finds its item after the restart (stock cleared it: a new
# Client pointer), and with OTHER_CHAR set a second round checks that a different character still clears it.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYER_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/zs_effects.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (#summonitem, #goto, #zonestate container, #nukeitem); it must hold no ITEM
#   CONTENT_SQL  runs SQL on its stdin against the content database (zone, object). Never printed
#   PLAYER_SQL   the same for the player database (object_contents, inventory, hs_zone_effects). Never printed
#   ZONE         a zone with a world container (default qeynos2; the first object of type 10 or more with no item)
#   ITEM         the item moved (default 13073, Bone Chips: droppable, not no-rent, not lore)
#   SERVER_CONTAINER  the container the zone processes run in (default hailstorm-server): the kill -9 runs there
#   WAIT_AFTER_KILL   seconds between the kill and the next login (default 30: the dead holder's lease and the
#                link-dead window)
#   OTHER_CHAR   a second GM of status 255 (slice WC's "different character clears" round); unset: that round is
#                skipped (INFO). It must hold no ITEM. OTHER_USER and OTHER_PASS default to USER and PASS (a second
#                character on the same account)
#
# Steps (about 6 minutes; 9 with OTHER_CHAR):
#   0. zs_effects_check.sql finds the container; it must be empty and CHAR must hold no ITEM
#   1. zs_effects_put.quest: #goto the container, #summonitem ITEM, open it, move the item in (#zonestate container
#      put 0), read the zone's pid from #zonestate effects. With the container still open (no Object::Close, which
#      would hand the item back): before the kill, ITEM is in object_contents once, not in the inventory, and a kind 7
#      row was written; then kill -9 of the zone process
#   2. after the kill: still exactly one place (object_contents 1, inventory 0)
#   3. zs_effects_after.quest: the zone boots again (another pid); the container holds the item once; taken out to the
#      cursor; camp
#   4. ITEM is in the inventory once and gone from the container; a #nukeitem quest cleans up
#   5. (slice WC review) zs_effects_close.quest: the item put in again and the container closed with it inside
#      (#zonestate container close: Object::Close hands it back): ITEM in the inventory once and no object_contents
#      row left; kill -9; after the restart zs_effects_reopen.quest as CHAR finds the container empty (not the item a
#      second time), and ITEM is still in the inventory once; a #nukeitem quest cleans up
#   6. (OTHER_CHAR set; slice WC) steps 1-2 again, then zs_effects_other.quest as OTHER_CHAR: the container opens empty
#      (a different character clears it, as stock does) and the clear is written back: no object_contents row, ITEM
#      in neither character's inventory
# Prints PASS/FAIL/INFO per check, exits 1 if any failed. Probe logs are copied to ${ZS_LOGS:-/tmp}.
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] && [ -n "${PLAYER_SQL:-}" ] || { sed -n '12,27p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
item=${ITEM:-13073}
server=${SERVER_CONTAINER:-hailstorm-server}
wait_after=${WAIT_AFTER_KILL:-30}
host=$1 user=$2 passwd=$3 char=$4
other=${OTHER_CHAR:-}
other_user=${OTHER_USER:-$user}
other_pass=${OTHER_PASS:-$passwd}
work=$(mktemp -d)
logs=${ZS_LOGS:-/tmp}
fail=0
zone_id= parent= x= y= z= since=
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }

case $item in ''|*[!0-9]*) echo "ITEM must be an item id"; exit 2 ;; esac
[[ $char =~ ^[A-Za-z]+$ ]] || { echo "CHAR must be letters only"; exit 2; }
[ -z "$other" ] || [[ $other =~ ^[A-Za-z]+$ && $other != "$char" ]] || { echo "OTHER_CHAR must be letters only and not CHAR"; exit 2; }
fill() {
	sed -e "s/@ZONE@/$zone/g" -e "s/@ITEM@/$item/g" -e "s/@ZONEID@/${zone_id:-0}/g" -e "s/@PARENT@/${parent:-0}/g" \
		-e "s/@X@/${x:-0}/g" -e "s/@Y@/${y:-0}/g" -e "s/@Z@/${z:-0}/g" -e "s/@CHAR@/$char/g" -e "s/@SINCE@/${since:-}/g" \
		"$here/$1"
}
psql() { printf '%s\n' "$1" | sh -c "$PLAYER_SQL -N -B" 2>"$work/sql.err" | tail -1; }
where() { fill zs_effects_rows.sql | sh -c "$PLAYER_SQL -N -B" 2>"$work/sql.err" | tail -1; } # container inv kind7 all

play() { # play NAME QUEST-FILE [SECONDS]: runs the quest; the log is $work/NAME.log; returns the probe's exit status
	timeout $(( ${3:-240} + 60 )) stdbuf -oL -eL "$probe" "$host" "${as_user:-$user}" "${as_pass:-$passwd}" \
		--char "${as_char:-$char}" --seconds "${3:-240}" --quest "$2" >"$work/$1.log" 2>&1
}
# login_play TAG QUEST-FILE: plays a quest on the fresh zone after a kill (up to 3 tries 20 s apart; as_user, as_pass
# and as_char as for play); the log is $work/TAG.log. Returns 0 when the quest passed.
login_play() {
	local tag=$1 quest=$2 try
	for try in 1 2 3; do
		if play "$tag$try" "$quest"; then
			cp "$work/$tag$try.log" "$work/$tag.log"
			return 0
		fi
		grep -q 'zonestate container open' "$work/$tag$try.log" && { cp "$work/$tag$try.log" "$work/$tag.log"; return 1; }
		info "$tag: try $try did not get in ($(summary "$tag$try")); again in 20 s"
		sleep 20
	done
	return 1
}
nuke() { # removes ITEM from CHAR (only #nukeitem: zs_effects_after.quest with @NUKE@ empty expects it in the container)
	printf 'zone %s\nwait 8\nsay #nukeitem %s\nwait 2\ncamp\n' "$zone" "$item" >"$work/clean.quest"
	play clean "$work/clean.quest" 60
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$in_inv" = 0 ] && info "clean-up: item $item removed from $char" ||
		echo "WARN: $char still holds $in_inv row(s) of item $item: #nukeitem $item"
}
other_inv() { psql "SELECT COUNT(*) FROM inventory WHERE character_id = (SELECT id FROM character_data WHERE name = '$other') AND item_id = $item"; }
summary() { grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1; }

cleanup() {
	trap - INT TERM HUP
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

# 0. the container, an empty start
line=$(fill zs_effects_check.sql | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err" | tail -1)
read -r zone_id parent x y z <<<"$line"
case $parent in ''|*[!0-9]*) failed "no world container in $zone (or the content DB did not answer: $(cat "$work/sql.err")): pick another ZONE"; exit 1 ;; esac
since=$(psql "SELECT NOW(3)")
[ -n "$since" ] || { failed "cannot read the player database: $(cat "$work/sql.err")"; exit 1; }
read -r in_box in_inv k7 all <<<"$(where)"
case $all in ''|*[!0-9]*) failed "cannot read object_contents/inventory/hs_zone_effects (migration applied?): $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$all" = 0 ] || { failed "world container $parent in $zone is not empty ($all row(s) in object_contents): empty it or pick another ZONE"; exit 1; }
[ "$in_inv" = 0 ] || { failed "$char holds $in_inv row(s) of item $item: remove them (#nukeitem $item) or pick another ITEM"; exit 1; }
pass "world container $parent in $zone (zone id $zone_id) at $x $y $z is empty; $char holds no item $item"
if [ -n "$other" ]; then
	n=$(other_inv)
	[ "$n" = 0 ] || { failed "$other holds ${n:-?} row(s) of item $item (or does not exist): remove them or pick another ITEM"; exit 1; }
fi

# 1. move the item in, then kill -9 the zone with the container open; 2. exactly one place after the kill.
# put_kill TAG: the probe's log is $work/TAG.log; sets pid. Returns 1 when the round cannot go on.
put_kill() {
	local tag=$1 probe_pid
	play "$tag" "$work/put.quest" 400 &
	probe_pid=$!
	pid=
	for _ in $(seq 1 240); do
		if grep -q 'zonestate effects: .*; pid [0-9]*' "$work/$tag.log" 2>/dev/null; then
			pid=$(grep -o 'zonestate effects: .*; pid [0-9]*' "$work/$tag.log" | tail -1 | grep -o 'pid [0-9]*$' | cut -d' ' -f2)
			break
		fi
		kill -0 "$probe_pid" 2>/dev/null || break
		sleep 0.5
	done
	grep -q 'zonestate container open: object '"$parent"' ' "$work/$tag.log" ||
		failed "the container opened is not $parent: $(grep -o 'zonestate container open: .*' "$work/$tag.log" | tail -1)"
	if ! grep -q 'zonestate container put done' "$work/$tag.log"; then
		failed "the move into the container did not happen: $(grep -o 'zonestate container .*' "$work/$tag.log" | tail -3 | tr '\n' ' ')"
		grep 'QUEST FAIL' "$work/$tag.log" | sed 's/^/  /'
		kill "$probe_pid" 2>/dev/null
		return 1
	fi
	[[ $pid =~ ^[0-9]+$ ]] || { failed "no zone pid in the probe's log (#zonestate effects)"; kill "$probe_pid" 2>/dev/null; return 1; }
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$in_box" = 1 ] && [ "$in_inv" = 0 ] && pass "before the kill: item $item in the container once, not in the inventory" ||
		failed "before the kill: container $in_box, inventory $in_inv (want 1 and 0)"
	[ "${k7:-0}" -ge 1 ] && pass "before the kill: $k7 hs_zone_effects kind 7 row(s) for container $parent" ||
		failed "before the kill: no hs_zone_effects kind 7 row for container $parent"
	if docker exec "$server" kill -9 "$pid"; then
		pass "kill -9 of zone process $pid ($zone) with the container open"
	else
		failed "kill -9 of $pid in $server failed"
		kill "$probe_pid" 2>/dev/null
		return 1
	fi
	wait "$probe_pid" 2>/dev/null

	# 2. exactly one place after the kill
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$in_box" = 1 ] && [ "$in_inv" = 0 ] && pass "after the kill: item $item in exactly one place (the container)" ||
		failed "after the kill: container $in_box, inventory $in_inv (want 1 and 0: exactly one place)"
}

fill zs_effects_put.quest >"$work/put.quest"
put_kill put || exit 1

# 3. the restarted zone has it in the container; take it out
info "waiting ${wait_after} s (the dead holder's lease, the link-dead window)"
sleep "$wait_after"
fill zs_effects_after.quest | sed -e 's/@NUKE@/# /g' >"$work/after.quest"
if login_play after "$work/after.quest"; then
	pass "after the restart: $(summary after | sed 's/QUEST SUMMARY: //')"
else
	failed "after the restart: $(summary after 2>/dev/null)"
	grep 'QUEST FAIL' "$work/after.log" 2>/dev/null | sed 's/^/  /'
fi
pid2=$(grep -o 'zonestate effects: .*; pid [0-9]*' "$work/after.log" 2>/dev/null | tail -1 | grep -o 'pid [0-9]*$' | cut -d' ' -f2)
[ -n "$pid2" ] && [ "$pid2" != "$pid" ] && pass "the zone runs in a new process ($pid2)" ||
	failed "the zone's pid after the restart is '${pid2:-?}' (killed: $pid)"

# 4. in the inventory once, gone from the container; clean up
read -r in_box in_inv k7 all <<<"$(where)"
[ "$in_box" = 0 ] && [ "$in_inv" = 1 ] && pass "taken out: item $item in the inventory once, not in the container" ||
	failed "taken out: container $in_box, inventory $in_inv (want 0 and 1)"
# the clean-up
nuke

# 5. slice WC review: a close with the item still inside hands it back and writes the emptied container back, so the
# same character does not get it a second time after a restart
close_round() {
	local probe_pid
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$in_inv" = 0 ] && [ "$all" = 0 ] ||
		{ failed "close round: $char holds $in_inv, the container has $all row(s) (want 0 and 0): skipped"; return; }
	fill zs_effects_close.quest >"$work/close.quest"
	play close "$work/close.quest" 400 &
	probe_pid=$!
	pid=
	for _ in $(seq 1 240); do
		if grep -q 'zonestate effects: .*; pid [0-9]*' "$work/close.log" 2>/dev/null; then
			pid=$(grep -o 'zonestate effects: .*; pid [0-9]*' "$work/close.log" | tail -1 | grep -o 'pid [0-9]*$' | cut -d' ' -f2)
			break
		fi
		kill -0 "$probe_pid" 2>/dev/null || break
		sleep 0.5
	done
	if ! grep -q 'zonestate container close done: object '"$parent"' closed' "$work/close.log"; then
		failed "close round: the close did not happen: $(grep -o 'zonestate container .*' "$work/close.log" | tail -3 | tr '\n' ' ')"
		grep 'QUEST FAIL' "$work/close.log" | sed 's/^/  /'
		kill "$probe_pid" 2>/dev/null
		return
	fi
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$all" = 0 ] && [ "$in_inv" = 1 ] &&
		pass "closed with the item inside: item $item back in the inventory once, no object_contents row left" ||
		failed "closed with the item inside: object_contents $all row(s), inventory $in_inv (want 0 and 1)"
	[[ $pid =~ ^[0-9]+$ ]] ||
		{ failed "close round: no zone pid in the probe's log (#zonestate effects)"; kill "$probe_pid" 2>/dev/null; return; }
	if docker exec "$server" kill -9 "$pid"; then
		pass "kill -9 of zone process $pid ($zone) after the close"
	else
		failed "kill -9 of $pid in $server failed"
		kill "$probe_pid" 2>/dev/null
		return
	fi
	wait "$probe_pid" 2>/dev/null
	info "waiting ${wait_after} s (the dead holder's lease, the link-dead window)"
	sleep "$wait_after"
	fill zs_effects_reopen.quest >"$work/reopen.quest"
	if login_play reopen "$work/reopen.quest"; then
		pass "after the restart $char reopens it empty: $(summary reopen | sed 's/QUEST SUMMARY: //')"
	else
		failed "after the restart $char reopens it: $(summary reopen 2>/dev/null)"
		grep 'QUEST FAIL' "$work/reopen.log" 2>/dev/null | sed 's/^/  /'
	fi
	read -r in_box in_inv k7 all <<<"$(where)"
	[ "$all" = 0 ] && [ "$in_inv" = 1 ] &&
		pass "after the reopen: item $item in the inventory once, no object_contents row (not handed back twice)" ||
		failed "after the reopen: object_contents $all row(s), inventory $in_inv (want 0 and 1)"
	nuke
}
close_round

# 6. slice WC: a different character still clears what the last user left (stock's rule, by character id), and the
# cleared container is written back
if [ -z "$other" ]; then
	info "the 'different character clears' round is skipped: set OTHER_CHAR (a second GM) to run it"
	exit $fail
fi
put_kill put2 || exit 1
info "waiting ${wait_after} s (the dead holder's lease, the link-dead window)"
sleep "$wait_after"
fill zs_effects_other.quest >"$work/other.quest"
if as_user=$other_user as_pass=$other_pass as_char=$other login_play other "$work/other.quest"; then
	pass "a different character ($other) opens it empty: $(summary other | sed 's/QUEST SUMMARY: //')"
else
	failed "a different character ($other): $(summary other 2>/dev/null)"
	grep 'QUEST FAIL' "$work/other.log" 2>/dev/null | sed 's/^/  /'
fi
read -r in_box in_inv k7 all <<<"$(where)"
n=$(other_inv)
[ "$all" = 0 ] && [ "$in_inv" = 0 ] && [ "$n" = 0 ] &&
	pass "cleared and written back: no object_contents row for $parent, item $item with neither $char nor $other" ||
	failed "after $other opened it: object_contents $all row(s), $char holds $in_inv, $other holds ${n:-?} (want 0, 0, 0)"
exit $fail
