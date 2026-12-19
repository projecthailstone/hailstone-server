#!/usr/bin/env bash
# A planned move between zone hosts, slice S5-17 live checks (docs/server/zone-state.md 7, 16.18; step5-plan.md
# S5-17). One GM account only (the GM, its pet and a quest NPC); the cases that need a second account are listed in
# zone-state.md 16.18 as not run. Run on the Docker host of the test server with two zone hosts (SRC and DST) under
# hs-node with hs-control, built from a branch with S5-17, the zone running on SRC, and ZoneState:AllowFaultCommands
# true (the abort's fault, the injected tell and signal, #zonestate qtimer).
#
#   HSCTL='<hsctl command with its URL and token>' \
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' \
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/zone_state/smoke/s5_17_move.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the quest uses #reload quest, #zonestate)
#   HSCTL        runs hsctl against hs-control (cluster.manage); never printed
#   CONTENT_SQL  runs SQL on its stdin against the content database (quest_scripts). Never printed
#   ZONE         the zone under test (default qeynos2): no player.lua of its own; it runs on SRC
#   SRC, DST     the zone hosts (default zonehost-1, zonehost-2)
#   NPC_TYPE, PET_SPELL  the quest NPC's type and the pet spell (default: zs_pets_check.sql's)
#   WAIT         seconds the probe waits at each phase while the script moves the zone (default 60)
#
# Steps (about 5 minutes; PASS/FAIL per check, exit 1 if any failed; logs are copied to ${S517_LOGS:-/tmp}):
#   0. the quest store is on and ZONE has no player.lua; s5_17_script.sql installs s5_17_player.lua for ZONE
#   1. the GM enters ZONE (on SRC), sets up the fight (NPC on the GM and its pet) and a paused quest timer on the NPC
#   2. abort: `hsctl cluster move ZONE DST --fault refuse_format`: the move aborts before step 5 and says the zone
#      stays on SRC; the GM still fights on the same zone server
#   3. move: `hsctl cluster move ZONE DST --inject`: committed; the target's digest check passed (the zone's sections
#      equal after the load); the GM saw a loading screen and is back at the same place (loc equal); the NPC still
#      engaged on the GM and the pet; the paused timer still paused; the tell and the signal injected during the freeze
#      arrived exactly once each
#   4. back: `hsctl cluster move ZONE SRC --mode bytes`: committed; the NPC still engaged
#   5. the step timings of both modes (hsctl's lines; the hosts log HS_MOVE_TIMINGS lines too)
#   6. s5_17_script_off.sql removes the test script (also on a failure)
set -u
[ $# -eq 4 ] && [ -n "${CONTENT_SQL:-}" ] && [ -n "${HSCTL:-}" ] || { sed -n '8,19p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
src=${SRC:-zonehost-1}
dst=${DST:-zonehost-2}
wait_s=${WAIT:-60}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
logs=${S517_LOGS:-/tmp}
installed=0
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { sed -e "s/@ZONE@/$zone/g" "$here/$1" | sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
hsctl() { sh -c "$HSCTL \"\$@\"" hsctl "$@"; }
# wait_for SECONDS CMD...: true once CMD succeeds, within SECONDS
wait_for() {
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
phase_seen() { grep -q "s517 PHASE $1" "$work/a.log"; }
# the probe's chat lines after the phase marker $1 (and before $2, if given)
after() {
	if [ -n "${2:-}" ]; then
		sed -n "/s517 PHASE $1/,/s517 PHASE $2/p" "$work/a.log"
	else
		sed -n "/s517 PHASE $1/,\$p" "$work/a.log"
	fi
}
check_line() { grep -o 's517 CHECK .*' | tail -1; }
loc_of() { sed -n 's/.* loc \(-\?[0-9]* -\?[0-9]* -\?[0-9]*\).*/\1/p'; }

cleanup() {
	if [ "$installed" = 1 ]; then
		sql s5_17_script_off.sql >/dev/null ||
			echo "WARN: s5_17_script_off.sql failed; remove $zone/player.lua (updated_by s5-17-smoke) by hand"
	fi
	cp "$work"/*.log "$work"/*.out "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

# 0. the test script, its NPC type and pet spell
line=$(sql zs_pets_check.sql | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in ''|*[!0-9]*) failed "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { failed "the quest store is off (quest_scripts is empty)"; exit 1; }
[ "$own" = 0 ] || { failed "$zone already has a player.lua: pick another ZONE"; exit 1; }
type=${NPC_TYPE:-$(printf '%s' "$line" | cut -f3)}
pet_spell=${PET_SPELL:-$(printf '%s' "$line" | cut -f4)}
case $type in ''|NULL|*[!0-9]*) failed "no NPC type spawned in $zone (set NPC_TYPE)"; exit 1 ;; esac
case $pet_spell in ''|NULL|*[!0-9]*) failed "no pet spell (set PET_SPELL)"; exit 1 ;; esac
sed -e "s/@TYPE@/$type/g" -e "s/@PET_SPELL@/$pet_spell/g" "$here/s5_17_player.lua" >"$work/player.lua"
p="FROM_BASE64('$(base64 -w0 "$work/player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/s5_17_script.sql" |
	sh -c "$CONTENT_SQL" 2>"$work/sql.err" || { failed "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua (NPC type $type, pet spell $pet_spell)"

# 1. the GM and the fight
sed -e "s/@ZONE@/$zone/g" -e "s/@WAIT@/$wait_s/g" "$here/s5_17_a.quest" >"$work/a.quest"
timeout $((wait_s * 3 + 300)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds $((wait_s * 3 + 240)) \
	--quest "$work/a.quest" >"$work/a.log" 2>&1 &
pid_a=$!
if ! wait_for 180 phase_seen abort; then
	failed "the GM did not set up the fight in $zone within 180 s: $(grep 'QUEST FAIL' "$work/a.log" | head -1)"
	kill "$pid_a" 2>/dev/null
	exit 1
fi
before=$(after abort move | check_line)
server_src=$(grep -o 'zonestate owner: zone server [0-9]*' "$work/a.log" | head -1)
info "fight set up: $before ($server_src)"

# 2. the abort
hsctl cluster move "$zone" "$dst" --fault refuse_format >"$work/abort.out" 2>&1
rc=$?
if [ "$rc" != 0 ] && grep -qE "Move aborted, the zone stays on ($src|${src#zonehost-}):" "$work/abort.out"; then
	pass "abort: $(head -1 "$work/abort.out")"
else
	failed "abort: exit $rc: $(head -3 "$work/abort.out" | tr '\n' ' ')"
fi
grep 'timings:' "$work/abort.out" | sed 's/^ */INFO abort /'

# 3. the move
wait_for $((wait_s + 30)) phase_seen move || { failed "the probe did not reach phase move"; kill "$pid_a"; exit 1; }
a_after_abort=$(after abort move | check_line)
case $a_after_abort in *"engaged 1"*) pass "after the abort the NPC still fights: $a_after_abort" ;;
	*) failed "after the abort: $a_after_abort" ;; esac
after abort move | grep -q "${server_src}:" &&
	pass "after the abort the GM is still on the source's zone server" ||
	failed "after the abort the GM's zone server changed: $(after abort move | grep -o 'zonestate owner: .*' | tail -1)"
hsctl cluster move "$zone" "$dst" --inject >"$work/move.out" 2>&1
rc=$?
if [ "$rc" = 0 ] && grep -q "^Moved $zone to $dst" "$work/move.out"; then
	pass "move: $(head -1 "$work/move.out")"
else
	failed "move: exit $rc: $(head -3 "$work/move.out" | tr '\n' ' ')"
fi
grep -q "zone sections equal" "$work/move.out" && pass "digest: $(grep 'target: digest' "$work/move.out")" ||
	failed "digest check: $(grep 'target:' "$work/move.out")"
grep 'timings:' "$work/move.out" | sed 's/^ */INFO shadow mode /'

# 4. back, in bytes mode
wait_for $((wait_s + 60)) phase_seen back || { failed "the probe did not reach phase back"; kill "$pid_a"; exit 1; }
moved=$(after move back)
a_moved=$(printf '%s\n' "$moved" | check_line)
case $a_moved in *"engaged 1"*"pet 1"*) pass "after the move the NPC is still engaged: $a_moved" ;;
	*) failed "after the move: $a_moved" ;; esac
case $a_moved in *"hate_gm 0 "*|*"hate_pet 0 "*) failed "after the move the NPC lost the GM or the pet: $a_moved" ;;
	*) pass "the NPC's hate has the GM and the pet" ;; esac
# the same place within 2 units per axis: the client's zone-in sets its z on the ground again (wave 14: z 2 -> 3)
near() {
	local a b; read -r -a a <<< "$1"; read -r -a b <<< "$2"
	[ "${#a[@]}" = 3 ] && [ "${#b[@]}" = 3 ] || return 1
	local i d
	for i in 0 1 2; do d=$((a[i] - b[i])); [ "${d#-}" -le 2 ] || return 1; done
}
near "$(printf '%s' "$a_after_abort" | loc_of)" "$(printf '%s' "$a_moved" | loc_of)" &&
	pass "same place: loc $(printf '%s' "$a_after_abort" | loc_of) -> $(printf '%s' "$a_moved" | loc_of)" ||
	failed "the GM is not where it was: $(printf '%s' "$a_after_abort" | loc_of) before, $(printf '%s' "$a_moved" | loc_of) after"
printf '%s\n' "$moved" | grep -q "paused owner .* name s517 " &&
	pass "the paused quest timer is still paused" || failed "no paused timer s517 after the move"
# "is the owner" (world's owner_changed) or an accepted claim of the zone ("accepted (request N): owner owner [N]")
printf '%s\n' "$moved" | grep -qE "zonestate owner: .*(is the owner|accepted \(request [0-9]+\): owner owner)" &&
	pass "the GM is on the new owner: $(printf '%s\n' "$moved" | grep -o 'zonestate owner: .*' | tail -1)" ||
	failed "after the move: $(printf '%s\n' "$moved" | grep -o 'zonestate owner: .*' | tail -1)"
tells=$(after move back | grep -c 's517 tell during the freeze')
signals=$(after move back | grep -c 's517 signal 5170 seen by')
[ "$tells" = 1 ] && pass "the tell sent during the freeze arrived once" || failed "the tell arrived $tells time(s)"
[ "$signals" = 1 ] && pass "the signal sent during the freeze arrived once" || failed "the signal arrived $signals time(s)"
printf '%s\n' "$moved" | grep -o 'move: .*\|parked: .*' | sed 's/^/INFO /'
hsctl cluster move "$zone" "$src" --mode bytes --budget 3000 >"$work/back.out" 2>&1
rc=$?
[ "$rc" = 0 ] && pass "back (bytes mode): $(head -1 "$work/back.out")" ||
	failed "back: exit $rc: $(head -3 "$work/back.out" | tr '\n' ' ')"
grep 'timings:' "$work/back.out" | sed 's/^ */INFO bytes mode /'

# 5. the end
wait "$pid_a"
rc=$?
a_back=$(after back | check_line)
case $a_back in *"engaged 1"*) pass "after the move back the NPC is still engaged: $a_back" ;;
	*) failed "after the move back: $a_back" ;; esac
s=$(grep -o 'QUEST SUMMARY: .*' "$work/a.log" | tail -1)
[ "$rc" = 0 ] && pass "probe: ${s#QUEST SUMMARY: }" || { failed "probe: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/a.log" | sed 's/^/  /'; }
exit "$fail"
