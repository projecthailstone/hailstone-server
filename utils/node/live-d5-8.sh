#!/usr/bin/env bash
# Slice D5-8 live test (docs/server/hot-patch-ops.md 9.2-9.3; step5-plan.md D5-8): a quest reload sent while a zone
# moves between zone hosts reaches the zone on the target (its generation is carried and caught up). One GM account.
# Run on the Docker host of the test server with two zone hosts (SRC and DST) under hs-node with hs-control, built from
# a branch with D5-8 (world, zone hosts, hs-control, hsctl), the zone running on SRC, and the quest store on.
#
#   HSCTL='<hsctl command with its URL and token>' \
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   DB_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/node/live-d5-8.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quest uses #reload quest)
#   HSCTL        runs hsctl against hs-control (cluster.manage, quests.reload); never printed
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts). Never printed
#   DB_SQL       runs SQL on its stdin with no default database (the split check, each trial's generation). Required
#   RUNTIME_DB, PLAYER_DB   the schemas for DB_SQL (default peq_runtime, peq)
#   HOST_LOG     a command that prints one zone host's whole log, @HOST@ standing for the host's name (default
#                "docker exec hailstorm-server cat /server/logs/node/@HOST@.log"): the trials wait for the target's
#                shadow boot in it and check the target's ReloadGen lines
#   ZONE         the zone under test (default qeynos2): no player.lua of its own; it runs on SRC
#   SRC, DST     the zone hosts (default zonehost-1, zonehost-2)
#   DELAYS       seconds between the target's shadow boot and the reload, one trial per value (default
#                "0 0.3 0.8 1.5 3 0.5"): the reload lands in different steps of the move (shadow window, first state,
#                freeze, commit). Moves alternate DST and SRC, and shadow and bytes mode; odd trials reload every zone
#                (`hsctl quests reload`), even ones the zone by name (`hsctl quests reload ZONE`)
#   CONTROL      1 (default): one more trial at the end that moves without a reload; the GM must still see the old
#                version there, which shows the trials can see a lost reload. 0: no control trial
#   WAIT         seconds the probe waits at each trial before it asks for the version (default 60)
#
# Why the version is written after the shadow boot: a zone pins the quest store's snapshot when it boots, so a version
# written before the move would be in the target from its boot whether or not the reload reached it. Written after the
# target's "ZoneMove: shadow zone booted" line (and its "ReloadGen: boot at" line), only the reload (live, forwarded by
# the held source, or the target's catch-up after the commit) can bring it there. Nothing else reloads quests from the
# store: no file watcher runs on the store, and the catch-up queues nothing when no row is missed (the control trial).
#
# Steps (about 1.5 minutes per trial; PASS/FAIL per check, exit 1 if any failed; logs are copied to ${D58_LOGS:-/tmp}):
#   0. the quest store is on and ZONE has no player.lua; d5_8_script.sql installs d5_8_player.lua as version v1;
#      the split check: hs_reload_generations is in RUNTIME_DB, not in PLAYER_DB
#   1. the GM enters ZONE (on SRC), reloads quests (#reload quest) and sees "d58 VERSION v1"
#   2. per trial i: `hsctl cluster move ZONE <host>` starts; once the target logs its shadow boot, the script stores
#      version v(i+1) (d5_8_version.sql), waits the trial's delay and sends the reload; it reads the reload's generation
#      G from the table (kind 22, Quest); the move commits; after it the GM asks and sees "d58 VERSION v(i+1)", never
#      v(i), and the target's log since the move started shows G arriving or caught up ("ReloadGen: reload [Quest]
#      generation [G] queued|already in this zone", or a "catch-up in [ZONE]" line that queued "Quest (G')" with
#      G' >= G)
#   3. the control trial (CONTROL=1): the same without the reload: version v(n+2) is stored, the GM sees v(n+1)
#   4. d5_8_script_off.sql removes the test script (also on a failure)
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] && [ -n "${HSCTL:-}" ] && [ -n "${DB_SQL:-}" ] || { sed -n '7,30p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)/d5_8
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
src=${SRC:-zonehost-1}
dst=${DST:-zonehost-2}
wait_s=${WAIT:-60}
control=${CONTROL:-1}
host_log=${HOST_LOG:-docker exec hailstorm-server cat /server/logs/node/@HOST@.log}
read -r -a delays <<< "${DELAYS:-0 0.3 0.8 1.5 3 0.5}"
runtime_db=${RUNTIME_DB:-peq_runtime}
player_db=${PLAYER_DB:-peq}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
logs=${D58_LOGS:-/tmp}
installed=0
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { sed -e "s/@ZONE@/$zone/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
hsctl() { sh -c "$HSCTL \"\$@\"" hsctl "$@"; }
dbq() { sed -e "s/@RUNTIME@/$runtime_db/g" -e "s/@PLAYER@/$player_db/g" "$here/d5_8_db.sql" | sh -c "$DB_SQL -N -B" 2>"$work/db.err"; }
# a zone host's log ($1: the host), and its bytes since a mark ($2: the size then)
hlog() { sh -c "${host_log//@HOST@/$1}" 2>/dev/null; }
hlog_size() { hlog "$1" | wc -c; }
hlog_since() { hlog "$1" | tail -c +$(($2 + 1)); }
# the player script at a version, as FROM_BASE64('...')
script_at() {
	sed -e "s/@VERSION@/$1/g" "$here/d5_8_player.lua" >"$work/player.lua"
	printf "FROM_BASE64('%s')" "$(base64 -w0 "$work/player.lua")"
}
store_version() {
	local rc_v
	rc_v=$(sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$(script_at "$1")|g" "$here/d5_8_version.sql" |
		sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err" | tail -1)
	[ "$rc_v" = 1 ] || { failed "storing version $1: ${rc_v:-} $(cat "$work/sql.err")"; return 1; }
}
wait_for() {
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 0.2
		n=$((n + 1))
	done
}
phase_seen() { grep -q "d58 PHASE $1" "$work/a.log"; }
# the target ($1) logged its shadow boot since the mark ($2)
shadow_booted() { hlog_since "$1" "$2" | grep -q "ZoneMove: shadow zone booted"; }
# the probe's chat lines after the phase marker $1 and before $2
between() { sed -n "/d58 PHASE $1\$/,/d58 PHASE $2\$/p" "$work/a.log"; }

cleanup() {
	if [ "$installed" = 1 ]; then
		sql d5_8_script_off.sql >/dev/null ||
			echo "WARN: d5_8_script_off.sql failed; remove $zone/player.lua (updated_by d5-8-smoke) by hand"
	fi
	cp "$work"/*.log "$work"/*.out "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

# 0. the logs, the test script and the split check
for h in "$src" "$dst"; do
	[ "$(hlog_size "$h")" -gt 0 ] || { failed "HOST_LOG prints nothing for $h"; exit 1; }
done
line=$(sql d5_8_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty)"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$(script_at v1)|g" "$here/d5_8_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua (version v1)"
db=$(dbq | tail -1)
read -r in_runtime in_player rows newest_before kind kind_name <<< "$db"
[ "${in_runtime:-}" = 1 ] && [ "${in_player:-}" = 0 ] &&
	pass "hs_reload_generations is in $runtime_db and not in $player_db ($rows row(s), newest ${newest_before:-0})" ||
	{ failed "split check: in $runtime_db ${in_runtime:-?}, in $player_db ${in_player:-?}: $(cat "$work/db.err")"; exit 1; }

# 1. the GM: version v1, then one phase per trial (and the control)
n=${#delays[@]}
total=$n
[ "$control" = 1 ] && total=$((n + 1))
{
	echo "# Slice D5-8 live test (generated by live-d5-8.sh): the GM in $zone through $total moves"
	echo "stop-on-fail"
	echo "zone $zone"
	echo "wait 5"
	echo "say #reload quest"
	echo "wait 6"
	echo "say d58 ver"
	echo "wait 2"
	echo "expect-chat d58 VERSION v1"
	for i in $(seq 1 "$total"); do
		echo "say d58 phase t$i"
		echo "wait $wait_s"
		echo "say d58 ver"
		echo "wait 3"
	done
	echo "say d58 phase done"
	echo "wait 2"
	echo "camp"
} >"$work/a.quest"
timeout $(((wait_s + 10) * total + 300)) "$probe" "$host" "$user" "$pass" --char "$char" \
	--seconds $(((wait_s + 10) * total + 240)) --quest "$work/a.quest" >"$work/a.log" 2>&1 &
pid_a=$!

# 2. the trials; trial n+1 is the control (no reload)
at=$src
declare -A gen_of to_of
for i in $(seq 1 "$total"); do
	if ! wait_for $(((wait_s + 180) * 5)) phase_seen "t$i"; then
		failed "the probe did not reach trial $i: $(grep 'QUEST FAIL' "$work/a.log" | head -1)"
		kill "$pid_a" 2>/dev/null
		exit 1
	fi
	to=$([ "$at" = "$src" ] && echo "$dst" || echo "$src")
	to_of[$i]=$to
	mode=()
	[ $((i % 2)) = 0 ] && mode=(--mode bytes --budget 3000)
	reload=(quests reload)
	[ $((i % 2)) = 0 ] && reload=(quests reload "$zone")
	ver="v$((i + 1))"
	mark=$(hlog_size "$to")
	echo "$mark" >"$work/mark$i.out"
	( hsctl cluster move "$zone" "$to" "${mode[@]}" >"$work/move$i.out" 2>&1; echo $? >"$work/move$i.rc" ) &
	pid_m=$!
	# the target booted (its quest snapshot pinned): only now does the new version go in
	if wait_for 300 shadow_booted "$to" "$mark"; then
		hlog_since "$to" "$mark" | grep -o 'ReloadGen: boot at reload generation \[[0-9]*\]' | tail -1 | sed "s/^/INFO trial $i target: /"
	else
		failed "trial $i: $to logged no shadow boot within 60 s of the move's start (HOST_LOG); the version goes in anyway"
	fi
	store_version "$ver" || true
	if [ "$i" -le "$n" ]; then
		sleep "${delays[$((i - 1))]}"
		hsctl "${reload[@]}" >"$work/reload$i.out" 2>&1
		rc_r=$?
		db=$(dbq | tail -1)
		read -r _ _ _ g kind _ <<< "$db"
		gen_of[$i]=${g:-}
		[ "$rc_r" = 0 ] && info "trial $i: \`hsctl ${reload[*]}\` ${delays[$((i - 1))]} s after the shadow boot: generation ${g:-?} kind ${kind:-?}" ||
			failed "trial $i: hsctl ${reload[*]}: exit $rc_r: $(head -2 "$work/reload$i.out" | tr '\n' ' ')"
		[ "${kind:-}" = 22 ] || failed "trial $i: the newest generation (${g:-?}) is kind ${kind:-?}, not 22 (Quest)"
	else
		info "trial $i (control): no reload"
	fi
	wait "$pid_m"
	rc_m=$(cat "$work/move$i.rc" 2>/dev/null)
	if [ "$rc_m" = 0 ] && grep -q "^Moved $zone to $to" "$work/move$i.out"; then
		pass "trial $i: move to $to${mode[*]:+ (${mode[*]})}: $(head -1 "$work/move$i.out")"
		at=$to
	else
		failed "trial $i: move to $to: exit ${rc_m:-?}: $(head -3 "$work/move$i.out" | tr '\n' ' ')"
	fi
	grep 'timings:' "$work/move$i.out" | sed "s/^ */INFO trial $i /"
done

# 3. what the GM saw, and what each target logged
wait "$pid_a"
rc=$?
for i in $(seq 1 "$total"); do
	next=$([ "$i" = "$total" ] && echo done || echo "t$((i + 1))")
	seen=$(between "t$i" "$next" | grep -o 'd58 VERSION v[0-9]*' | tail -1)
	if [ "$i" -gt "$n" ]; then
		case $seen in
			"d58 VERSION v$i") pass "control trial $i: without a reload the zone still runs v$i on its new host (the trials can see a lost reload)" ;;
			"") failed "control trial $i: no version line after the move" ;;
			*) failed "control trial $i: the zone runs ${seen#d58 VERSION } without a reload, not v$i: something else reloads quests, so the trials prove nothing" ;;
		esac
		continue
	fi
	case $seen in
		"d58 VERSION v$((i + 1))") pass "trial $i (reload ${delays[$((i - 1))]} s after the shadow boot): the zone runs v$((i + 1)) on its new host" ;;
		"") failed "trial $i: no version line after the move" ;;
		*) failed "trial $i (reload ${delays[$((i - 1))]} s after the shadow boot): the zone runs ${seen#d58 VERSION } after the move, not v$((i + 1)): the reload was lost" ;;
	esac
	g=${gen_of[$i]:-}
	to=${to_of[$i]}
	hlog_since "$to" "$(cat "$work/mark$i.out")" | grep 'ReloadGen:' >"$work/target$i.log"
	how=
	if grep -Eq "ReloadGen: reload \[Quest\] generation \[$g\] queued" "$work/target$i.log"; then
		how="arrived live or forwarded by the held source"
	elif grep -Eq "ReloadGen: reload \[Quest\] generation \[$g\] already in this zone" "$work/target$i.log"; then
		how="dropped as a duplicate (held in the state or queued)"
	else
		caught=$(grep "ReloadGen: catch-up in \[$zone\]" "$work/target$i.log" | grep -o 'Quest ([0-9]*)' | tr -dc '0-9\n' | sort -n | tail -1)
		[ -n "$caught" ] && [ -n "$g" ] && [ "$caught" -ge "$g" ] && how="caught up after the commit (Quest $caught)"
	fi
	[ -n "$g" ] && [ -n "$how" ] && pass "trial $i: generation $g on $to: $how" ||
		failed "trial $i: generation ${g:-?} is not in $to's ReloadGen lines since the move ($work/target$i.log, copied to $logs)"
	grep -E "catch-up in \[$zone\]|generation \[$g\]" "$work/target$i.log" | tail -3 | sed "s/^/INFO trial $i $to: /"
done
s=$(grep -o 'QUEST SUMMARY: .*' "$work/a.log" | tail -1)
[ "$rc" = 0 ] && pass "probe: ${s#QUEST SUMMARY: }" || { failed "probe: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/a.log" | sed 's/^/  /'; }
exit "$fail"
