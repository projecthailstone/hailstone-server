#!/usr/bin/env bash
# Continuous copies, slice S5-19 live checks (docs/server/zone-state.md 8, 16.19; step5-plan.md S5-19). One GM
# account only: the load is the GM, its pet and LOAD quest NPCs (half roaming, half fighting the GM), not the design's
# 300 bots; the bytes per second and zone-thread times measured here are for that load and say nothing of a full zone.
# Run on the Docker host of the test server with two zone hosts under hs-node with hs-control, built from a branch with
# S5-19: ZONE running on PRIMARY with BACKUP as its hs_zone_placement backup (hs-control sends zone.backup), and
# ZoneState:AllowFaultCommands true (#zonestate copy drop|corrupt|full), or S519_ENABLE_FAULTS=1 below.
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/s5_19_copy.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR           a GM of status 255 (the quest uses #reload quest, #rules set, #zonestate copy)
#   CONTENT_SQL    runs SQL on its stdin against the content database (quest_scripts). Never printed
#   ZONE           the zone under test (default qeynos2): no player.lua of its own
#   LOAD           quest NPCs spawned (default 40)
#   WAIT           seconds of load at each RefreshSeconds (default 60)
#   FILES_WAIT     seconds for the backup to write its kept fulls (default 75: two at FullEverySeconds 30)
#   S519_ENABLE_FAULTS  set to 1 on a disposable zone with fault commands off to turn them on locally
#                  for the fault phase and off afterwards. Stop the test zone after a failed run.
#   KEEP_FULLS     the backup's ZoneState:KeepFulls (default 5): at most KEEP_FULLS + 1 files are kept
#   HSC_CONTAINER  the server container (default hailstorm-server): the zone hosts log to /server/logs/zone/*.log
#   STATE_DIR      the hs-node state folder in the container (default /server/state): the backup's kept fulls are
#                  STATE_DIR/<zone>-0/<seq>.hszs
#   NPC_TYPE       one NPC type or a comma-separated list. For large loads choose distinct
#                  names with room below 300 per name, e.g. 4007,4009,4010,4017 in qeytoqrg.
#   PET_SPELL      pet spell (both defaults come from zs_pets_check.sql)
#
# Steps (about 6 minutes; PASS/FAIL per check, exit 1 if any failed; logs are copied to ${S519_LOGS:-/tmp}):
#   0. the quest store is on and ZONE has no player.lua; s5_19_script.sql installs s5_19_player.lua for ZONE
#   1. the GM enters ZONE, sets up the load; `#zonestate copy` shows a stream to the backup
#   2. RefreshSeconds 5: bytes per second (sent, compressed, and raw) and zone-thread time per delta (avg, max;
#      target avg <= 2 ms; since S5-19b the fingerprints and capture only, the worker's encode time is printed apart);
#      the backup's HS_COPY line: no digest failure, no refused delta, the map good
#   3. RefreshSeconds 1: the same
#   4. faults: a dropped delta (the backup refuses the next by base_seq and asks for a full), a delta with a wrong digest
#      (digest_bad, asks for a full), a forced full; after them the backup's map is good again
#   5. the backup's kept fulls: at least one, at most KEEP_FULLS + 1
#   6. s5_19_script_off.sql removes the test script (also on a failure)
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '9,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
load=${LOAD:-40}
wait_s=${WAIT:-60}
files_wait=${FILES_WAIT:-75}
keep=${KEEP_FULLS:-5}
container=${HSC_CONTAINER:-hailstorm-server}
state_dir=${STATE_DIR:-/server/state}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
logs=${S519_LOGS:-/tmp}
installed=0
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { sed -e "s/@ZONE@/$zone/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
wait_for() {
	local n=0 limit=$1
	shift
	while ! "$@"; do
		if [ "$1" = phase_seen ] && ! kill -0 "$pid_a" 2>/dev/null; then return 1; fi
		[ "$n" -ge "$limit" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
phase_seen() { grep -q "s519 PHASE $1" "$work/a.log"; }
after() { sed -n "/s519 PHASE $1/,/s519 PHASE $2/p" "$work/a.log"; }
# the last HS_COPY line of the backup side for ZONE (every zone host's log; logged every 10 s)
backup_line() {
	docker exec "$container" sh -c "grep -h 'HS_COPY side=backup zone=$zone@0 ' /server/logs/zone/*.log 2>/dev/null" |
		sort | tail -1
}
# field NAME from a "k=v k=v" line on stdin
field() { grep -o " $1=[^ ]*" | head -1 | cut -d= -f2; }
num() { printf '%s' "$1" | sed 's/\..*//'; }

cleanup() {
	if [ "$installed" = 1 ]; then
		sql s5_19_script_off.sql >/dev/null ||
			echo "WARN: s5_19_script_off.sql failed; remove $zone/player.lua (updated_by s5-19-smoke) by hand"
	fi
	cp "$work"/*.log "$work"/*.out "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

# 0. the test script
line=$(sql zs_pets_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty)"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
pet_spell=${PET_SPELL:-$(printf '%s' "$line" | cut -f4)}
case $type in
	''|*[!0-9,]*|,*|*,|*,,*|0*|*,0*) failed "expected positive NPC type IDs in NPC_TYPE for $zone"; exit 1 ;;
esac
case $load in ''|*[!0-9]*|0*) failed "expected a positive count in LOAD"; exit 1 ;; esac
case $pet_spell in ''|NULL|*[!0-9]*) failed "no pet spell (set PET_SPELL)"; exit 1 ;; esac
sed -e "s/@TYPE@/$type/g" -e "s/@PET_SPELL@/$pet_spell/g" "$here/s5_19_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/s5_19_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua (NPC type $type, pet spell $pet_spell)"

# 1. the GM and the load
sed -e "s/@ZONE@/$zone/g" -e "s/@LOAD@/$load/g" -e "s/@WAIT@/$wait_s/g" -e "s/@FILES_WAIT@/$files_wait/g" \
	"$here/s5_19_a.quest" >"$work/a.quest"
# Only on an explicitly selected test zone. The local rule resets at shutdown.
if [ "${S519_ENABLE_FAULTS:-0}" = 1 ]; then
	sed -i '/^say #zonestate copy drop/i say #rules set ZoneState:AllowFaultCommands true\nwait 2' "$work/a.quest"
	sed -i '/^expect-chat copy: full armed/a say #rules set ZoneState:AllowFaultCommands false\nwait 2' "$work/a.quest"
fi
total=$((wait_s * 2 + files_wait + 200))
timeout $((total + 60)) stdbuf -oL "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$total" \
	--quest "$work/a.quest" >"$work/a.log" 2>&1 &
pid_a=$!
if ! wait_for 180 phase_seen r5; then
	failed "the GM did not set up the load in $zone within 180 s: $(grep 'QUEST FAIL' "$work/a.log" | head -1)"
	kill "$pid_a" 2>/dev/null
	exit 1
fi
spawned=$(grep -o 'chat: s519 load done [0-9]*' "$work/a.log" | tail -1)
[ "${spawned##* }" = "$load" ] && pass "spawned $load test NPCs" ||
	failed "expected $load test NPCs, received ${spawned:-no load confirmation}"
stream=$(grep -o 'copy: stream .*' "$work/a.log" | head -1)
[ -n "$stream" ] && pass "the zone copies to its backup: $stream" || failed "no copy stream: $(grep -o 'copy: no stream.*' "$work/a.log" | head -1)"
start=$(backup_line)
info "backup at the start: ${start#*HS_COPY }"

# 2-3. the two refresh periods
measure() { # PHASE END
	wait_for $((wait_s + 60)) phase_seen "$2" || { failed "the probe did not reach phase $2"; return; }
	local out bytes raw avg max enc
	out=$(after "$1" "$2")
	bytes=$(printf '%s\n' "$out" | grep -o 'sent_per_s [0-9]*' | tail -1 | cut -d' ' -f2)
	raw=$(printf '%s\n' "$out" | grep -o 'raw_per_s [0-9]*' | tail -1 | cut -d' ' -f2)
	avg=$(printf '%s\n' "$out" | grep -o 'delta_us avg [0-9]*' | tail -1 | cut -d' ' -f3)
	max=$(printf '%s\n' "$out" | grep -o 'delta_us avg [0-9]* max [0-9]*' | tail -1 | cut -d' ' -f5)
	# S5-19b: the worker's time per frame (encode, diff, blob; off the zone thread) and the frames that waited for it
	enc=$(printf '%s\n' "$out" | grep -o 'encode_us avg [0-9]* max [0-9]* last [0-9]* waits [0-9]*' | tail -1)
	printf '%s\n' "$out" | grep -o 'copy: .*' | sed "s/^/INFO $1 /"
	[ -n "$bytes" ] && info "$1: sent $bytes bytes/s (raw $raw bytes/s), zone thread per delta avg ${avg} us max ${max} us" ||
		failed "$1: no #zonestate copy counters"
	[ -n "$enc" ] && info "$1: worker $enc (off the zone thread)"
	case $avg in ''|*[!0-9]*) failed "$1: no delta time" ;;
		*) [ "$avg" -le 2000 ] && pass "$1: zone-thread time per delta avg ${avg} us <= 2 ms" ||
			failed "$1: zone-thread time per delta avg ${avg} us > 2 ms" ;; esac
	sleep 11 # the backup logs every 10 s
	local b
	b=$(backup_line)
	info "$1 backup: ${b#*HS_COPY }"
	[ "$(printf '%s' "$b" | field digest_bad)" = "$(printf '%s' "$start" | field digest_bad)" ] &&
		[ "$(printf '%s' "$b" | field heartbeat_bad)" = "$(printf '%s' "$start" | field heartbeat_bad)" ] &&
		[ "$(printf '%s' "$b" | field good)" = 1 ] && [ -n "$b" ] &&
		pass "$1: every delta's digest matched on the backup ($(printf '%s' "$b" | field digest_ok) checks)" ||
		failed "$1: the backup's digests: ${b#*HS_COPY }"
	info "$1 backup bytes_per_s $(printf '%s' "$b" | field bytes_per_s) (since the stream opened)"
}
measure r5 r5end
measure r1 r1end

# 4. faults
wait_for $((wait_s + 60)) phase_seen faults || { failed "the probe did not reach phase faults"; kill "$pid_a" 2>/dev/null; exit 1; }
before=$(backup_line)
wait_for 120 phase_seen files || { failed "the probe did not reach phase files"; kill "$pid_a" 2>/dev/null; exit 1; }
sleep 11
after_f=$(backup_line)
info "backup after the faults: ${after_f#*HS_COPY }"
d() { echo $(( $(num "$(printf '%s' "$after_f" | field "$1")") - $(num "$(printf '%s' "$before" | field "$1")") )); }
[ "$(d base_refused)" -ge 1 ] || [ "$(d heartbeat_bad)" -ge 1 ] &&
	pass "dropped delta: refused by base_seq ($(d base_refused)) or seen by the heartbeat ($(d heartbeat_bad))" ||
	failed "dropped delta: not seen"
[ "$(d digest_bad)" -ge 1 ] && pass "wrong digest caught ($(d digest_bad))" || failed "wrong digest: digest_bad did not move"
[ "$(d resyncs_asked)" -ge 2 ] && pass "resyncs asked: $(d resyncs_asked)" || failed "resyncs asked: $(d resyncs_asked)"
[ "$(d fulls)" -ge 3 ] && pass "fulls received: $(d fulls) (two resyncs and the forced one)" ||
	failed "fulls received: $(d fulls)"
[ "$(printf '%s' "$after_f" | field good)" = 1 ] && pass "the backup's map is good again" ||
	failed "the backup's map is not good after the faults"
printf '%s\n' "$(after faults files)" | grep -o 'copy: .*' | sed 's/^/INFO faults /'

# 5. the kept fulls
wait "$pid_a"
rc=$?
files=$(docker exec "$container" sh -c "ls -1 '$state_dir/$zone-0/' 2>/dev/null | grep -c '\\.hszs\$'")
docker exec "$container" sh -c "ls -l '$state_dir/$zone-0/'" 2>/dev/null | sed 's/^/INFO files /'
if [ "${files:-0}" -ge 1 ] && [ "$files" -le $((keep + 1)) ]; then
	pass "kept fulls: $files (at most $((keep + 1)))"
else
	failed "kept fulls: ${files:-0} in $state_dir/$zone-0"
fi
s=$(grep -o 'QUEST SUMMARY: .*' "$work/a.log" | tail -1)
[ "$rc" = 0 ] && pass "probe: ${s#QUEST SUMMARY: }" || { failed "probe: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/a.log" | sed 's/^/  /'; }
exit "$fail"
