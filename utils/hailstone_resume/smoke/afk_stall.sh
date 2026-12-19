#!/usr/bin/env bash
# Client resume, slice C5-7 live checks (docs/server/client-resume.md 11 and 18, step5-plan.md C5-7): AFK return,
# the client-asked resync. Run on the Docker host of the test server with world and zones built from the C5-7 branch.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/hailstone_resume/smoke/afk_stall.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR       a GM of status 255 (#rules setdb, #reload rules global, #spawn, #depop, #resync)
#   HSC_CONTAINER  the server container (default hailstorm-server); the zones' logs are /server/logs/zone/*.log in it
#   ZONE       the zone (default qeynos2) and X Y Z a clear spot in it (default 100 100 3)
#   CR5        1 when the probe has the client's trigger (CR5, slice C5-7c): the probe asks by itself after `stall 15`.
#              Before C5-7c (the default, 0) `#resync ask 2` stands in for the request, right after each stall
#   CR2        1 when the probe has the client's resync merge (CR2, slice C5-2c): adds the repair check (part 3 of
#              afk_stall.quest). Without it that check is SKIPPED and nothing shows the resync repaired the table
#
# Four probe logins, about 4 minutes:
#   1. rule_on.quest (C5-1's): World:HailstoneResume on (bit 3 from the next world login).
#   2. afk_stall.quest: a despawn and a spawn while the frame is stalled 15 s; the request; a second stall; with
#      CR2=1 an injected empty bracket and a request of reason 3 that must refill the table.
#   3. afk_idle_ask.quest: a request of reason 1 while idle (ends idle), then one of reason 3 (keeps idle), then the
#      idle exit.
#   4. rule_off.quest (also from the EXIT trap if anything ended the script early).
# Checks:
#   - stall: the zone allowed one request of reason 2 (frame stalled) and sent one resync of reason 5 (client
#     asked), scope 69; the probe saw its begin and end; end's count and id hash equal the zone's summary line;
#   - stall: the probe's spawn table after it hashes to end's id hash, StallNew is in it, StallGone is not. These only
#     say the table agrees with the zone: playprobe's `stall` blocks the frame, not the session, so the GM's spawn and
#     despawn packets also arrive and are applied after the stall without any resync;
#   - repair (CR2=1): after `resume inject-resync swept` emptied the table, the zone's reason-3 resync alone brings
#     StallNew back and not StallGone, the client's merge agrees with end (count and hash), and the table hashes to
#     end's id hash. This is the check that the resync's records repair a stale table;
#   - stall: the request after the second stall was dropped (rate limit, zone log);
#   - with CR5=1: no "#resync ask" was said, so the request came from the client;
#   - idle, reason 1: the request was allowed while idle and ended idle (the player is back), no filter was lifted,
#     a resync of reason 5 reached the probe, and moving afterwards sent no AFK return resync;
#   - idle, reason 3: allowed while idle and the client stayed idle, the zone lifted the idle filter for the bracket,
#     and the idle exit at the next move sent the AFK return resync (reason 4) through AfkReturn: exactly one in all.
# Prints PASS/FAIL per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '5,15p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qeynos2}
x=${X:-100} y=${Y:-100} z=${Z:-3}
cr5=${CR5:-0}
cr2=${CR2:-0}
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
skip() { echo "SKIP $*"; }
fail() { echo "FAIL $*"; failed=1; }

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
		-e "s/@PY@/$(awk -v v="$y" 'BEGIN { print v + 60 }')/g" \
		-e "s#@WORK@#$work#g" "$1" >"$2"
	if [[ $cr5 != 1 ]]; then sed -i 's/^#ASK //' "$2"; fi
	if [[ $cr2 == 1 ]]; then sed -i 's/^#CR2 //' "$2"; fi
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

fill "$here/afk_stall.quest" "$work/afk_stall.quest"
fill "$here/afk_idle_ask.quest" "$work/afk_idle_ask.quest"

echo "== 1. rule on"
rule_on=1
play rule_on "$here/rule_on.quest"

echo "== 2. stall 15 (CR5=$cr5, CR2=$cr2)"
play stall "$work/afk_stall.quest"
L=$work/stall.log Zl=$work/stall.zone
allowed=$(grep -cE "Resync request from \[$char\] \(reason \[2\] frame stalled\) allowed" "$Zl")
[[ $allowed == 1 ]] && pass "stall: the zone allowed one request of reason 2 (frame stalled)" ||
	fail "stall: $allowed requests of reason 2 allowed (want 1)"
grep -qE "Resync request from \[$char\] \(reason \[2\] frame stalled\) dropped: one per" "$Zl" &&
	pass "stall: the request after the second stall was dropped (rate limit)" ||
	fail "stall: no drop line for the second stall's request in the zone log"
if [[ $cr5 == 1 ]]; then
	# only the reason-2 stand-in counts: part 3's "#resync ask 3" (CR2) is the GM's on purpose, and "#ASK" lines left
	# as comments are not steps
	grep -qE '^say #resync ask 2' "$work/afk_stall.quest" &&
		fail "stall: CR5=1 but the quest says #resync ask 2" ||
		pass "stall: the probe asked by itself (no #resync ask 2 in the quest)"
fi
begin=$(grep -E 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 5,' "$L" | head -1) # the first stall's (a CR2 run has a second, part 3)
rid=$(sed -nE 's/.*resync begin: resync ([0-9]+) .*/\1/p' <<<"$begin")
if [[ -z $rid ]]; then
	fail "stall: the probe saw no resync begin of reason 5 (client asked), scope 69"
else
	pass "stall: begin [$rid] reason 5 scope 69"
	endl=$(grep -E "RESUME: zone sent resync end: resync $rid, " "$L" | tail -1)
	sent=$(sed -nE 's/.*, ([0-9]+) spawns sent, id hash ([0-9]+).*/\1/p' <<<"$endl")
	hash=$(sed -nE 's/.*, ([0-9]+) spawns sent, id hash ([0-9]+).*/\2/p' <<<"$endl")
	[[ -n $hash ]] && pass "stall: end [$rid]: $sent spawns sent, id hash $hash" || fail "stall: no end for resync [$rid]"
	summary=$(grep -E "Resync \[$rid\] for \[$char\]: reason \[5\]" "$Zl" | tail -1)
	zsent=$(sed -nE 's/.*\[([0-9]+)\] spawn records.*/\1/p' <<<"$summary")
	zhash=$(sed -nE 's/.*id hash \[([0-9]+)\].*/\1/p' <<<"$summary")
	[[ -n $zhash && $zsent == "$sent" && $zhash == "$hash" ]] &&
		pass "stall: the zone's summary agrees ($zsent records, hash $zhash)" ||
		fail "stall: zone summary [$summary] vs end ($sent, $hash)"
	# The table after the stall: agreement with the zone only (the ordinary spawn packets arrived as well).
	after=$work/after_stall.txt
	ahash=$(sed -nE 's/.* spawns in [^,]*, id hash ([0-9]+) .*/\1/p' "$after" 2>/dev/null | tail -1)
	[[ -n $ahash && $ahash == "$hash" ]] &&
		pass "stall: the probe's table after the stall hashes to end's id hash ($ahash) (agreement; not proof of repair)" ||
		fail "stall: the probe's table hashes to [$ahash], end said [$hash]"
fi
grep -qE '^[0-9]+ StallNew' "$work/after_stall.txt" 2>/dev/null &&
	pass "stall: StallNew (spawned during the stall) is in the table (its own spawn packet may have put it there)" ||
	fail "stall: StallNew is not in the probe's table"
! grep -qE '^[0-9]+ StallGone' "$work/after_stall.txt" 2>/dev/null &&
	pass "stall: StallGone (despawned during the stall) is not (its own despawn packet may have removed it)" ||
	fail "stall: StallGone is still in the probe's table"
# The repair: the table swept by an injected empty bracket, refilled by the zone's reason-3 resync alone.
if [[ $cr2 == 1 ]]; then
	grep -qE 'QUEST PASS.*an injected empty resync was swept' "$L" &&
		pass "repair: the injected empty bracket swept the probe's table" ||
		fail "repair: no swept injected bracket in the probe's log"
	[[ $(grep -cE "Resync request from \[$char\] \(reason \[3\] inconsistency found\) allowed" "$Zl") == 1 ]] &&
		pass "repair: the zone allowed the reason-3 request" || fail "repair: no single allowed reason-3 request in the zone log"
	rbegin=$(grep -E 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 5,' "$L" | tail -1)
	rrid=$(sed -nE 's/.*resync begin: resync ([0-9]+) .*/\1/p' <<<"$rbegin")
	rend=$(grep -E "RESUME: zone sent resync end: resync ${rrid:-x}, " "$L" | tail -1)
	rhash=$(sed -nE 's/.*, ([0-9]+) spawns sent, id hash ([0-9]+).*/\2/p' <<<"$rend")
	if [[ -n $rrid && $rrid != "${rid:-}" && -n $rhash ]]; then
		pass "repair: a second client-asked resync [$rrid], id hash $rhash"
	else
		fail "repair: no second client-asked resync (begin [$rrid], end hash [$rhash])"
	fi
	grep -qE "QUEST PASS.*resync ${rrid:-x} reason 5 scope 69, end: .*\(the client's agrees\)" "$L" &&
		pass "repair: the client's merge of [$rrid] agrees with end (count and hash)" ||
		fail "repair: no agreeing merge of resync [$rrid] (resume status merged)"
	rep=$work/after_repair.txt
	phash=$(sed -nE 's/.* spawns in [^,]*, id hash ([0-9]+) .*/\1/p' "$rep" 2>/dev/null | tail -1)
	[[ -n $phash && $phash == "$rhash" ]] &&
		pass "repair: the refilled table hashes to end's id hash ($phash)" ||
		fail "repair: the refilled table hashes to [$phash], end said [$rhash]"
	grep -qE '^[0-9]+ StallNew' "$rep" 2>/dev/null &&
		pass "repair: StallNew is back from the zone's records alone" || fail "repair: StallNew is not in the refilled table"
	! grep -qE '^[0-9]+ StallGone' "$rep" 2>/dev/null &&
		pass "repair: the zone's records did not bring StallGone back" || fail "repair: StallGone is in the refilled table"
else
	skip "repair: the table refilled by the resync alone needs the client's merge (CR2=1 after C5-2c)"
fi

echo "== 3. a request while idle, then the idle exit"
play idle "$work/afk_idle_ask.quest"
Zi=$work/idle.zone Li=$work/idle.log
grep -qE "Resync request from \[$char\] \(reason \[1\] window back from minimized\) allowed \(idle: ended, the player is back\)" "$Zi" &&
	pass "idle, reason 1: allowed while idle, and it ended idle" || fail "idle, reason 1: no 'allowed (idle: ended ...)' line"
grep -qE "Resync request from \[$char\] \(reason \[3\] inconsistency found\) allowed \(idle: stays idle until it moves\)" "$Zi" &&
	pass "idle, reason 3: allowed while idle, and the client stayed idle" || fail "idle, reason 3: no 'allowed (idle: stays idle ...)' line"
lifts=$(grep -cE "Resync for \[$char\] \(client asked\): idle, the idle filter is lifted for the bracket" "$Zi")
[[ $lifts == 1 ]] && pass "idle: the idle filter was lifted once (reason 3 only; reason 1 had ended idle)" ||
	fail "idle: $lifts 'idle filter is lifted' lines (want 1, for reason 3)"
asked=$(grep -cE 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 5,' "$Li")
[[ $asked == 2 ]] && pass "idle: the probe got both client-asked resyncs" || fail "idle: $asked resync begins of reason 5 on the probe (want 2)"
afk=$(grep -cE "AFK return for \[$char\] \(idle exit\): resync \[[0-9]+\] sent" "$Zi")
[[ $afk == 1 ]] &&
	pass "idle: one AFK return resync from the idle exit (after reason 3; the move after reason 1 had no idle to end)" ||
	fail "idle: $afk 'AFK return ... (idle exit)' lines (want 1)"
[[ $(grep -cE 'RESUME: zone sent resync begin: resync [0-9]+ scope 69 reason 4,' "$Li") == 1 ]] &&
	pass "idle: the probe got one AFK return resync (reason 4)" || fail "idle: not exactly one resync begin of reason 4 on the probe"

echo "== 4. rule back off"
play rule_off "$here/rule_off.quest"
if quest_done "$work/rule_off.log"; then
	rule_on=0
else
	fail "rule back off: the quest did not pass; the EXIT trap tries again"
fi

exit $failed
