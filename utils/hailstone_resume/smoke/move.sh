#!/usr/bin/env bash
# Seamless planned moves, slice C5-5 live checks (docs/server/client-resume.md 8, 7.3 case B, 7.4, 18;
# step5-plan.md C5-5, which carries zone-state.md's former S5-18). A zone moves between two zone hosts while a client
# with resume (CR4) plays in it: the client gets `move`, sends its fence, says hello at the target and attaches to
# the placeholder the target built for it, with no loading screen. A stock-like client (--nocap resume) in the same
# zone gets S5-17's loading-screen move instead.
#
# Run on the Docker host of the test server with two zone hosts (SRC and DST) under hs-node with hs-control, built
# from a branch with C5-5, the zone running on SRC, World:HailstoneResume on, hs-control's resume.key in place, and a
# playprobe from hailstone-client branch zone-resume (the CR4 client: `resume status resumed N`,
# expect-no-zone-load, spawn-mark, expect-spawns-kept). ZoneState:AllowFaultCommands true (the abort's fault and the
# injected tell).
#
#   HSCTL='<hsctl command with its URL and token>' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> \
#       utils/hailstone_resume/smoke/move.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR         a GM of status 255 (the setup run uses #zone)
#   HSCTL        runs hsctl against hs-control (cluster.manage); never printed
#   ZONE         the zone under test (default qeynos2); it runs on SRC
#   SRC, DST     the zone hosts (default zonehost-1, zonehost-2)
#   MOVES        seamless moves in part seamless (default 50), alternately to DST and back to SRC
#   WAIT         seconds the probe waits at each move while the script moves the zone (default 20: the move, the
#                client's resume and the source's hold of ZoneState:SourceHoldSeconds, 10 s, before the move back)
#   PARTS        which parts run (default "seamless abort nocap")
#   HOST_LOGS    optional: a command that prints the zone hosts' logs since the run began (never printed), e.g.
#                'docker exec hailstorm-server sh -c "cat /server/logs/zonehost-*.log"'; with it the zone's own lines
#                are counted too (the moves sent, the hellos attached as case B, the placeholders built)
#
# Parts (PASS/FAIL/INFO per check, exit 1 if any failed; logs are copied to ${C55_LOGS:-/tmp}):
#   setup     the GM goes to ZONE and camps (move_setup.quest), so the runs below start in the zone
#   seamless  the GM (bit 3 granted, an offer held) marks its spawns; each of MOVES moves (`hsctl cluster move ZONE
#             DST|SRC`) is answered "Moved"; after each the probe's client resumed once more (`resume status resumed
#             N`), saw no zone load and no zone-in (expect-no-zone-load), is InZone with a fresh offer, merged the
#             move's resync (`resume status merged`) and kept every spawn it marked (expect-spawns-kept); the first
#             move injects a tell during the freeze (--inject), which reaches the GM once, after its attach
#   abort     `hsctl cluster move ZONE <other> --fault refuse_format`: the move aborts before step 5; the client got
#             no `move` (resumed count unchanged) and saw no zone load
#   nocap     a stock-like client (--nocap resume, move_nocap.quest) in ZONE during a move: the move is answered
#             "Moved", and the client saw the loading screen (its expect-no-zone-load fails with a zone load) and is
#             InZone after it
#   back      the zone is moved back to SRC if a part left it on DST
set -u
[ $# -eq 4 ] && [ -n "${HSCTL:-}" ] || { sed -n '13,28p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
src=${SRC:-zonehost-1}
dst=${DST:-zonehost-2}
moves=${MOVES:-50}
wait_s=${WAIT:-20}
parts=${PARTS:-seamless abort nocap}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
logs=${C55_LOGS:-/tmp}
fail=0
on=$src # where the zone runs now
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
hsctl() { sh -c "$HSCTL \"\$@\"" hsctl "$@"; }
has_part() { case " $parts " in *" $1 "*) return 0 ;; esac; return 1; }
wait_for() {
	local n=0 limit=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$limit" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
# the probe printed the step "say c55 phase NAME" (it runs it): "  QUEST [n] say c55 phase NAME"
step_seen() { grep -qE "QUEST \[[0-9]+\] say c55 phase $2\$" "$work/$1.log"; }
other() { [ "$on" = "$src" ] && echo "$dst" || echo "$src"; }
# move_to HOST [hsctl options...]: the move, retried while the host still holds the zone's frozen copy of an earlier
# move (its hold, ZoneState:SourceHoldSeconds, ends a few seconds after the move it answered)
move_to() {
	local to=$1 out=$work/move.out tries=0 rc
	shift
	while :; do
		hsctl cluster move "$zone" "$to" "$@" >"$out" 2>&1
		rc=$?
		if [ "$rc" != 0 ] && grep -q "runs on this host already\|runs the zone already\|keeps .* shadow zone" "$out" &&
			[ "$tries" -lt 6 ]; then
			tries=$((tries + 1))
			sleep 5
			continue
		fi
		cat "$out" >>"$work/moves.out"
		return "$rc"
	done
}
cleanup() {
	cp "$work"/*.log "$work"/*.out "$work"/*.quest "$logs"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

run_probe() { # NAME SECONDS [playprobe options...]
	local name=$1 secs=$2
	shift 2
	# line-buffered: the script follows the probe's log to time each move (a block-buffered log is seen late)
	timeout $((secs + 60)) stdbuf -oL -eL "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$secs" \
		--quest "$work/$name.quest" "$@" >"$work/$name.log" 2>&1
}
summary() { grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1; }

# setup: the GM in ZONE
sed -e "s/@ZONE@/$zone/g" "$here/move_setup.quest" >"$work/setup.quest"
run_probe setup 90
grep -q "QUEST SUMMARY: [0-9]* passed, 0 failed" "$work/setup.log" && pass "setup: the GM is in $zone" ||
	{ failed "setup: $(summary setup)"; exit 1; }

# --- seamless: MOVES moves without a loading screen ---
if has_part seamless; then
	q=$work/seamless.quest
	{
		echo "# generated by move.sh: $moves seamless moves of $zone (client-resume.md 8, slice C5-5)"
		echo "resume status granted"
		echo "resume status offered"
		echo "resume status resumed 0"
		echo "wait 4"
		echo "expect-no-zone-load"
		for i in $(seq 1 "$moves"); do
			echo "spawn-mark"
			echo "say c55 phase move$i"
			echo "wait $wait_s"
			echo "resume status resumed $i"
			echo "expect-no-zone-load"
			echo "expect-state InZone"
			echo "resume status merged"
			echo "expect-spawns-kept"
			echo "resume status offered"
			[ "$i" = 1 ] && echo "expect-chat s517 tell during the freeze"
		done
		echo "say c55 phase done"
		echo "wait 2"
		echo "camp"
	} >"$q"
	secs=$((moves * (wait_s + 12) + 120))
	run_probe seamless "$secs" &
	pid=$!
	if ! wait_for 120 step_seen seamless move1; then
		failed "seamless: the probe did not reach its first move: $(grep 'QUEST FAIL' "$work/seamless.log" | head -1)"
		kill "$pid" 2>/dev/null
	else
		ok_moves=0
		for i in $(seq 1 "$moves"); do
			if ! wait_for $((wait_s + 60)) step_seen seamless "move$i"; then
				failed "seamless: the probe did not reach move $i: $(grep 'QUEST FAIL' "$work/seamless.log" | head -1)"
				break
			fi
			to=$(other)
			opts=()
			[ "$i" = 1 ] && opts=(--inject)
			if move_to "$to" "${opts[@]}" && grep -q "^Moved $zone to $to" "$work/move.out"; then
				on=$to
				ok_moves=$((ok_moves + 1))
				grep 'timings:' "$work/move.out" | sed "s/^ */INFO move $i /"
			else
				failed "seamless: move $i to $to: $(head -3 "$work/move.out" | tr '\n' ' ')"
				break
			fi
		done
		[ "$ok_moves" = "$moves" ] && pass "seamless: $moves moves answered Moved (the zone is on $on)"
		wait "$pid"
		rc=$?
		s=$(summary seamless)
		[ "$rc" = 0 ] && pass "seamless probe: ${s#QUEST SUMMARY: }" ||
			{ failed "seamless probe: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/seamless.log" | head -10 | sed 's/^/  /'; }
		loads=$(grep -c 'QUEST FAIL.*zone loads' "$work/seamless.log")
		[ "$loads" = 0 ] && pass "seamless: no loading screen in $moves moves" ||
			failed "seamless: $loads move(s) showed a loading screen or a zone-in"
		resumed=$(grep -c "QUEST PASS.*resumed" "$work/seamless.log")
		info "seamless: $resumed 'resumed N' check(s) passed"
		grep -q "QUEST PASS.*s517 tell during the freeze" "$work/seamless.log" &&
			pass "seamless: the tell sent during the first move's freeze reached the GM after its attach" ||
			failed "seamless: the tell sent during the freeze did not arrive"
	fi
fi

# --- abort: no `move` before the commit ---
if has_part abort; then
	q=$work/abort.quest
	printf '%s\n' "resume status granted" "resume status offered" "wait 4" "expect-no-zone-load" \
		"resume status resumed 0" "say c55 phase abort" "wait $wait_s" "expect-no-zone-load" \
		"resume status resumed 0" "expect-state InZone" "say c55 phase done" "wait 2" "camp" >"$q"
	run_probe abort $((wait_s + 120)) &
	pid=$!
	if wait_for 120 step_seen abort abort; then
		to=$(other)
		move_to "$to" --fault refuse_format
		rc=$?
		if [ "$rc" != 0 ] && grep -qE "Move aborted, the zone stays on" "$work/move.out"; then
			pass "abort: $(head -1 "$work/move.out")"
		else
			failed "abort: exit $rc: $(head -3 "$work/move.out" | tr '\n' ' ')"
			grep -q "^Moved $zone to $to" "$work/move.out" && on=$to
		fi
	else
		failed "abort: the probe did not reach its phase"
	fi
	wait "$pid"
	rc=$?
	s=$(summary abort)
	[ "$rc" = 0 ] && pass "abort probe (no move, no zone load): ${s#QUEST SUMMARY: }" ||
		{ failed "abort probe: ${s:-no summary (exit $rc)}"; grep 'QUEST FAIL' "$work/abort.log" | head -5 | sed 's/^/  /'; }
fi

# --- nocap: the loading-screen move for a client without resume ---
if has_part nocap; then
	sed -e "s/@WAIT@/$wait_s/g" "$here/move_nocap.quest" >"$work/nocap.quest"
	run_probe nocap $((wait_s + 120)) --nocap resume &
	pid=$!
	if wait_for 120 step_seen nocap nocap; then
		to=$(other)
		if move_to "$to" && grep -q "^Moved $zone to $to" "$work/move.out"; then
			on=$to
			pass "nocap: $(head -1 "$work/move.out")"
		else
			failed "nocap: the move: $(head -3 "$work/move.out" | tr '\n' ' ')"
		fi
	else
		failed "nocap: the probe did not reach its phase"
	fi
	wait "$pid"
	grep -qE 'QUEST FAIL.* [1-9][0-9]* zone loads' "$work/nocap.log" &&
		pass "nocap: the stock-like client saw the loading screen ($(grep -oE '[1-9][0-9]* zone loads[^,]*' "$work/nocap.log" | head -1))" ||
		failed "nocap: no loading screen seen (a client without resume must take the zone-in)"
	n_in=$(grep -ci 'QUEST PASS.*state in zone\|QUEST PASS.*InZone' "$work/nocap.log")
	[ "$n_in" -ge 2 ] && pass "nocap: InZone after the move" ||
		failed "nocap: not InZone after the move: $(grep 'QUEST FAIL' "$work/nocap.log" | grep -v 'zone loads' | head -2 | tr '\n' ' ')"
	grep -q "QUEST PASS.*not-granted\|QUEST PASS.*not granted" "$work/nocap.log" && pass "nocap: bit 3 not granted" ||
		info "nocap: $(grep 'resume status not-granted' -A2 "$work/nocap.log" | grep QUEST | head -1)"
fi

# --- the zone's own lines (optional) ---
if [ -n "${HOST_LOGS:-}" ]; then
	sh -c "$HOST_LOGS" >"$work/hosts.log" 2>/dev/null
	sent=$(grep -c "Resume move to \[$char:\?\]" "$work/hosts.log") # the log format may put the colon inside
	attached=$(grep -c "attached case \[B\] seamless move" "$work/hosts.log")
	built=$(grep -c "the placeholder of \[$char\] is built" "$work/hosts.log")
	fenced=$(grep -c "\[$char\] sent its fence" "$work/hosts.log")
	info "zone lines: $sent move(s) sent, $fenced fence(s), $built placeholder(s) built, $attached attach(es) of case B"
	if has_part seamless; then
		[ "$attached" -ge "$moves" ] && pass "every seamless move attached as case B ($attached)" ||
			failed "case B attaches: $attached of $moves"
	fi
	grep -E "refused \[4\] \(loading\) retry .* after its hold|no placeholder for character|is gone: its zone-in" \
		"$work/hosts.log" | head -5 | sed 's/^/INFO /'
fi

# --- back to SRC ---
if [ "$on" != "$src" ]; then
	move_to "$src" && grep -q "^Moved $zone to $src" "$work/move.out" && info "the zone is back on $src" ||
		info "the zone stays on $on: $(head -1 "$work/move.out")"
fi
exit "$fail"
