#!/usr/bin/env bash
# Client resume, slice C5-2 live checks (docs/server/client-resume.md 10, 11 and 18, step5-plan.md C5-2): the
# same-session resync. Run on the Docker host of the test server with world and zones built from the C5-2 branch.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/hailstone_resume/smoke/resync.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR       a GM of status 255 (#rules setdb, #reload rules global, #spawn, #summon, #depop, #resync)
#   HSC_CONTAINER  the server container (default hailstorm-server); the zones' logs are /server/logs/zone/*.log in it
#   ZONE       the zone (default qeynos2) and X Y Z a clear spot in it (default 100 100 3); the test spawns
#              ResyncGone there, ResyncMover 30 units east, ResyncFar 800 units east, and moves to 60 units north
#   CR2        1 when the probe has the client's resync merge (CR2, slice C5-2c): adds expect-spawns-kept (the spawns
#              nobody touched keep their incarnation through the resync). Before C5-2c every record replaces its spawn
#
# Five probe logins, about 4 minutes:
#   1. rule_off.quest (C5-1's): World:HailstoneResume false, reloaded.
#   2. resync_nocap.quest: without bit 3 #resync is refused, #resync ask is dropped, no OP_HailstoneResume arrives.
#   3. rule_on.quest: the rule on (bit 3 from the next world login).
#   4. resync.quest: the resync (checks below), then the client-asked limit.
#   5. resync_idle.quest: the stock idle exit sends a resync of reason 4 (AFK return), scope 69.
#   6. rule_off.quest again (also from the EXIT trap if anything ended the script early).
# Checks on login 4, from the probe's log, its spawn dumps and the zone's log lines "Resync [N] for [CHAR] ...":
#   - the probe saw one GM resync (begin reason 6, scope 1023) and its end with the same id, and one client-asked
#     resync (reason 5, scope 69);
#   - end's spawns_sent and id_hash equal the zone's summary line;
#   - the probe's spawn table after the resync hashes to end's id_hash (own spawn included): no ghost, nothing missed
#     (on a mismatch the ids that differ are printed);
#   - ResyncFar's record was sent on its own ("alone"), more than 600 units away, inside the bracket;
#   - ResyncNew was sent and is in the table; ResyncGone was not sent and is not in the table;
#   - ResyncMover is at its new place: more than 20 units from where it was before, and where the zone sent it.
# Prints PASS/FAIL/SKIP per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '5,14p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
x=${X:-100} y=${Y:-100} z=${Z:-3}
host=$1 user=$2 passwd=$3 char=$4
work=$(mktemp -d)
rule_on=0
quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rule_on == 1 ]]; then
		echo "== cleanup: the script ended early with World:HailstoneResume possibly on; turning it off"
		timeout 240 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 60 --quest "$here/rule_off.quest" \
			>"$work/cleanup.log" 2>&1
		if quest_done "$work/cleanup.log"; then
			echo "   World:HailstoneResume is off again"
		else
			echo "!! WARNING: could not turn World:HailstoneResume off. Do it by hand NOW (#rules setdb World:HailstoneResume false; #reload rules global):"
			sed 's/^/   /' "$work/cleanup.log" | tail -20
			code=1
		fi
	fi
	if [[ -n ${KEEP_WORK:-} ]]; then echo "work files kept in $work"; else rm -rf "$work"; fi
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
skip() { echo "SKIP $*"; }

# The zones' logs: line counts now, and the lines added since.
zone_marks() { docker exec "$container" sh -c 'for f in /server/logs/zone/*.log; do [ -f "$f" ] && echo "$(wc -l <"$f") $f"; done' 2>/dev/null; }
zone_since() { # MARKS-FILE
	docker exec -i "$container" sh -c '
		marks=$(cat)
		for f in /server/logs/zone/*.log; do
			[ -f "$f" ] || continue
			n=$(printf "%s\n" "$marks" | awk -v f="$f" "\$2 == f { print \$1 }")
			tail -n +"$(( ${n:-0} + 1 ))" "$f"
		done' <"$1"
}

fill() { # QUEST OUT
	sed -e "s/@ZONE@/$zone/g" -e "s/@X@/$x/g" -e "s/@Y@/$y/g" -e "s/@Z@/$z/g" \
		-e "s/@MX@/$(awk -v v="$x" 'BEGIN { print v + 30 }')/g" \
		-e "s/@FX@/$(awk -v v="$x" 'BEGIN { print v + 800 }')/g" \
		-e "s/@PY@/$(awk -v v="$y" 'BEGIN { print v + 60 }')/g" \
		-e "s#@WORK@#$work#g" "$1" >"$2"
	if [[ ${CR2:-0} == 1 ]]; then sed -i 's/^#CR2 //' "$2"; fi
}

# play NAME QUEST [extra probe args...]: one login; its log is $work/NAME.log, the zones' new lines $work/NAME.zone
play() {
	local name=$1 quest=$2
	shift 2
	zone_marks >"$work/$name.marks"
	timeout 300 stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 180 --quest "$quest" "$@" \
		>"$work/$name.log" 2>&1
	sleep 2
	zone_since "$work/$name.marks" >"$work/$name.zone"
	if grep -q 'QUEST FAIL' "$work/$name.log"; then
		fail "$name: the probe's quest failed:"
		grep 'QUEST FAIL' "$work/$name.log" | sed 's/^/  /'
	fi
}

fill "$here/resync.quest" "$work/resync.quest"
fill "$here/resync_idle.quest" "$work/resync_idle.quest"
fill "$here/resync_nocap.quest" "$work/resync_nocap.quest"

echo "== 1. rule off"
play rule_off1 "$here/rule_off.quest"
echo "== 2. without bit 3"
play nocap "$work/resync_nocap.quest"
if grep -q 'RESUME: zone sent' "$work/nocap.log"; then
	fail "nocap: the probe got OP_HailstoneResume: $(grep 'RESUME: zone sent' "$work/nocap.log" | head -3 | tr '\n' '|')"
else
	pass "nocap: no OP_HailstoneResume reached a client without bit 3"
fi
grep -q "Resync for \[$char\] (GM) not sent: no resume capability" "$work/nocap.zone" &&
	pass "nocap: the zone logged #resync as not sent (no bit 3)" ||
	fail "nocap: no 'not sent: no resume capability' line in the zone log"

echo "== 3. rule on"
rule_on=1
play rule_on "$here/rule_on.quest"

echo "== 4. the resync"
play resync "$work/resync.quest"
L=$work/resync.log Zl=$work/resync.zone
begin6=$(grep -E 'RESUME: zone sent resync begin: resync [0-9]+ scope 1023 reason 6,' "$L" | tail -1)
rid=$(sed -nE 's/.*resync begin: resync ([0-9]+) .*/\1/p' <<<"$begin6")
if [[ -z $rid ]]; then
	fail "resync: the probe saw no resync begin of reason 6 (GM) and scope 1023"
else
	pass "resync: begin [$rid] reason 6 scope 1023 ($(sed -nE 's/.*, ([0-9]+) spawns$/\1/p' <<<"$begin6") spawns announced)"
	endl=$(grep -E "RESUME: zone sent resync end: resync $rid, " "$L" | tail -1)
	sent=$(sed -nE 's/.*, ([0-9]+) spawns sent, id hash ([0-9]+).*/\1/p' <<<"$endl")
	hash=$(sed -nE 's/.*, ([0-9]+) spawns sent, id hash ([0-9]+).*/\2/p' <<<"$endl")
	[[ -n $hash ]] && pass "resync: end [$rid]: $sent spawns sent, id hash $hash" || fail "resync: no end for resync [$rid]"
	summary=$(grep -E "Resync \[$rid\] for \[$char\]: reason \[6\]" "$Zl" | tail -1)
	zsent=$(sed -nE 's/.*\] \(GM\), scope .*, \[([0-9]+)\] spawn records.*/\1/p' <<<"$summary")
	zhash=$(sed -nE 's/.*id hash \[([0-9]+)\].*/\1/p' <<<"$summary")
	[[ -n $zhash && $zsent == "$sent" && $zhash == "$hash" ]] &&
		pass "resync: the zone's summary agrees ($zsent records, hash $zhash)" ||
		fail "resync: zone summary [$summary] vs end ($sent, $hash)"
	# the probe's table after the resync
	after=$work/after.txt
	ahash=$(sed -nE 's/.* spawns in [^,]*, id hash ([0-9]+) .*/\1/p' "$after" 2>/dev/null | tail -1)
	if [[ -n $ahash && $ahash == "$hash" ]]; then
		pass "resync: the probe's table hashes to end's id hash ($ahash): no ghost, nothing missing"
	else
		fail "resync: the probe's table hashes to [$ahash], end said [$hash]"
		grep -E "Resync \[$rid\] for \[$char\] record " "$Zl" | sed -nE 's/.* record \[([0-9]+)\].*/\1/p' | sort -n >"$work/server.ids"
		sed -nE 's/^([0-9]+) .*/\1/p' "$after" | sort -n >"$work/probe.ids"
		me=$(sed -nE 's/^([0-9]+) .*\(me\)$/\1/p' "$after")
		[[ -n $me ]] && echo "$me" >>"$work/server.ids" && sort -n -o "$work/server.ids" "$work/server.ids"
		echo "  only in the probe's table: $(comm -13 "$work/server.ids" "$work/probe.ids" | tr '\n' ' ')"
		echo "  only in the zone's records: $(comm -23 "$work/server.ids" "$work/probe.ids" | tr '\n' ' ')"
	fi
	rec() { grep -E "Resync \[$rid\] for \[$char\] record \[[0-9]+\] \[$1[0-9]*\]" "$Zl" | tail -1; }
	far=$(rec ResyncFar)
	fd=$(sed -nE 's/.*distance \[([0-9]+)\].*/\1/p' <<<"$far")
	[[ -n $far && $far == *' alone' && ${fd:-0} -gt 600 ]] &&
		pass "far: ResyncFar sent on its own at distance $fd" || fail "far: [$far]"
	grep -qE '^[0-9]+ ResyncFar' "$after" && pass "far: in the probe's table" || fail "far: not in the probe's table"
	[[ -n $(rec ResyncNew) ]] && pass "new: ResyncNew was sent" || fail "new: ResyncNew not among the records"
	grep -qE '^[0-9]+ ResyncNew' "$after" && pass "new: in the probe's table" || fail "new: not in the probe's table"
	[[ -z $(rec ResyncGone) ]] && pass "gone: ResyncGone was not sent" || fail "gone: ResyncGone was sent: $(rec ResyncGone)"
	! grep -qE '^[0-9]+ ResyncGone' "$after" && pass "gone: not in the probe's table" || fail "gone: still in the probe's table"
	pos() { sed -nE "s/^[0-9]+ $2[0-9]* [a-z]+ inc [0-9]+ at ([-0-9.]+) ([-0-9.]+) ([-0-9.]+) .*/\1 \2 \3/p" "$1" | head -1; }
	mb=$(pos "$work/before.txt" ResyncMover)
	ma=$(pos "$after" ResyncMover)
	mz=$(rec ResyncMover | sed -nE 's/.* at \[([-0-9.]+), ([-0-9.]+), ([-0-9.]+)\].*/\1 \2 \3/p')
	dist() { awk -v a="$1" -v b="$2" 'BEGIN { split(a, p, " "); split(b, q, " "); printf "%.0f", sqrt((p[1]-q[1])^2 + (p[2]-q[2])^2) }'; }
	if [[ -n $mb && -n $ma && -n $mz ]]; then
		moved=$(dist "$mb" "$ma")
		off=$(dist "$ma" "$mz")
		((moved > 20)) && pass "mover: moved $moved units (before $mb, after $ma)" || fail "mover: moved only $moved units"
		((off <= 5)) && pass "mover: where the zone sent it ($mz)" || fail "mover: the probe has $ma, the zone sent $mz"
	else
		fail "mover: positions missing (before [$mb], after [$ma], zone [$mz])"
	fi
	if [[ ${CR2:-0} == 1 ]]; then
		pass "untouched spawns kept their incarnation (expect-spawns-kept passed in the quest)"
	else
		skip "incarnations kept through the resync: needs the client's merge (CR2=1 after C5-2c)"
	fi
fi
asks=$(grep -cE 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 5,' "$L")
[[ $asks == 1 ]] && pass "ask: one client-asked resync (reason 5, scope 69) sent" || fail "ask: $asks client-asked resyncs sent"
grep -q "Resync request from \[$char\] (reason \[3\][^)]*) dropped: one per" "$Zl" &&
	pass "ask: the second within the interval was dropped (zone log)" || fail "ask: no drop line in the zone log"

echo "== 5. the idle exit"
play idle "$work/resync_idle.quest"
idle=$(grep -E 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 4,' "$work/idle.log" | tail -1)
[[ -n $idle ]] && pass "idle: the idle exit sent a resync (reason 4, AFK return, scope 69): ${idle#*resync begin: }" ||
	fail "idle: no resync begin of reason 4 after 'You are no longer idle'"
grep -qE "Resync \[[0-9]+\] for \[$char\]: reason \[4\]" "$work/idle.zone" &&
	pass "idle: the zone logged it" || fail "idle: no reason [4] line in the zone log"

echo "== 6. rule back off"
play rule_off2 "$here/rule_off.quest"
if quest_done "$work/rule_off2.log"; then
	rule_on=0
else
	fail "rule back off: the quest did not pass; the EXIT trap tries again"
fi

exit $failed
