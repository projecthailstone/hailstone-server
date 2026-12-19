#!/usr/bin/env bash
# Client resume, slice C5-4b live checks (docs/server/client-resume.md 7.3 cases A1 and A2, 7.4, 7.5, 18;
# step5-plan.md C5-4b): same-host attach and the held link death, and zone-state.md S5-15's live part (a buffer binds
# the probe's new session and the player sees the resync). Run on the Docker host of the test server with world and
# zones built from the C5-4b branch (or later), hs-control's resume.key in place, and a playprobe from hailstone-client
# branch zone-resume (C5-0's verbs).
#
#   CONTENT_SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <content db>' PLAYPROBE=<playprobe> \
#   MARIADB='<client command for the player database>' \
#       utils/hailstone_resume/smoke/reconnect.sh HOST[:PORT] USER_S PASS_S CHAR_S USER_W PASS_W CHAR_W
#
#   CHAR_S, CHAR_W  GMs of status 255 on two accounts: S resumes, W is its group member and watches
#   CONTENT_SQL     runs SQL on its stdin against the content database (quest_scripts: reconnect_player.lua is
#                   installed as ZONE/player.lua for the run and removed after). Never printed
#   MARIADB         the client command for the player database, as one string (never printed): the script reads
#                   World:HailstoneResume, Network:ZoneKeepaliveMS and Zone:ResumeHoldLinkDead (ruleset RULESET, default
#                   "default") before it changes them and restores those values afterwards. Read-only: SELECTs
#   RESTORE_RESUME, RESTORE_KEEPALIVE, RESTORE_HOLD   the values to restore instead (all three or none)
#   ZONE            the zone (default qrg; no player.lua of its own) and X Y Z a spot in it (default 0 0 3)
#   HSC_CONTAINER   the server container (default hailstorm-server); zones' logs /server/logs/zone/*.log
#   PARTS           which parts run (default "a1 a2 blackout off nocap"; "engine" needs ENGINE=1)
#   ENGINE=1        after C5-4c only: the probe has the resume engine (CR3); runs the design's table (rebind, silence 5,
#                   blackout 65, 85, 95) as part "engine" in place of the probe-verb parts
#   QUIET, LOUD     W's waits around the hold's end (defaults 60 and 45; with ENGINE=1, 190 and 120)
#   ZoneState:AllowFaultCommands must be on (true on the test server): part a2 uses `#resync hold`.
#
# Parts (each a login of S, and of W for a1 and engine; PASS/FAIL/INFO per check, exit 1 if any failed):
#   a1        S in a group with W says hello while its game session is up: the zone logs "attached case [A1]" with a
#             resync of every scope (0x3ff) and a fresh offer, player.resume once, and the zone-in skipped; the game
#             session is closed (the probe's link dies). S's probe then goes, so the zone holds S's link death
#             ("Resume hold for [S] (stream lost): held") and it runs out after the window ("ran out"). W meanwhile:
#             no "has gone linkdead" and S still in the group while held, no EVENT_ENTER_ZONE, EVENT_CONNECT or
#             EVENT_DISCONNECT for S (reconnect_player.lua's counts); after the hold the group hears it, S is out
#             of the group and EVENT_DISCONNECT fired. The zone never runs the stock lost-link branch for S.
#   a2        S holds itself with `#resync hold` (the live stream parked, S on a BufferedStream), then says hello:
#             "attached case [A2]" with at least one buffered packet delivered (the command's answer) before the
#             resync: S5-15's live part, a buffer binding the probe's new session.
#   blackout  S's session drops everything for 70 s: the zone's stream goes stale after 60 s and is held for the rest
#             of the window (held for about 30000 ms, last heard about 60000 ms ago), then runs out.
#   off       Zone:ResumeHoldLinkDead false: `#resync hold` is refused, and the same blackout takes the stock branch
#             ("not held, Zone:ResumeHoldLinkDead is off", "Client linkdead"). The rule is put back on after.
#   nocap     S without bit 3 (--nocap resume): no offer, `#resync hold` refused (no resume), the stock branch.
#   engine    (ENGINE=1) the design's table: rebind, silence 5, blackout 65, blackout 85 resumed in order A1, A1, A2, A2
#             without a zone load, S in the group, the spawns kept, player.resume 4 times, no zone-in events; then
#             blackout 95 ends in the stock link death and the group hears it.
# A merc is not hired by the probe: each hold and attach line says "merc [yes|no]" (INFO); the merc check of the
# design table needs a merc hired by hand before the run (a GM `#merc` path, or the real client in C5-4c).
set -u
[ $# -eq 7 ] && [ -n "${CONTENT_SQL:-}" ] || { sed -n '8,24p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qrg}
x=${X:-0} y=${Y:-0} z=${Z:-3}
host=$1 us=$2 ps=$3 cs=$4 uw=$5 pw=$6 cw=$7
ruleset=${RULESET:-default}
engine=${ENGINE:-0}
if [[ $engine == 1 ]]; then
	parts=${PARTS:-engine}
	quiet=${QUIET:-190} loud=${LOUD:-120}
else
	parts=${PARTS:-a1 a2 blackout off nocap}
	quiet=${QUIET:-60} loud=${LOUD:-45}
fi

restore_resume=${RESTORE_RESUME:-} restore_keepalive=${RESTORE_KEEPALIVE:-} restore_hold=${RESTORE_HOLD:-}
if [[ -n $restore_resume || -n $restore_keepalive || -n $restore_hold ]]; then
	[[ -n $restore_resume && -n $restore_keepalive && -n $restore_hold ]] ||
		{ echo "give all of RESTORE_RESUME, RESTORE_KEEPALIVE and RESTORE_HOLD, or none"; exit 2; }
	restore_from="RESTORE_*"
elif [[ -n ${MARIADB:-} ]]; then
	rule_now() { # NAME DEFAULT
		local v
		v=$($MARIADB --skip-column-names -e "SELECT v.rule_value FROM rule_values v JOIN rule_sets s ON s.ruleset_id = v.ruleset_id WHERE s.name = '$ruleset' AND v.rule_name = '$1' LIMIT 1") || return 1
		echo "${v:-$2}"
	}
	restore_resume=$(rule_now World:HailstoneResume false) && restore_keepalive=$(rule_now Network:ZoneKeepaliveMS 9000) &&
		restore_hold=$(rule_now Zone:ResumeHoldLinkDead true) ||
		{ echo "cannot read the rules through MARIADB (ruleset [$ruleset])"; exit 2; }
	restore_from="the DB (ruleset $ruleset)"
else
	echo "set MARIADB (to read the current rules) or RESTORE_RESUME, RESTORE_KEEPALIVE and RESTORE_HOLD: the script"
	echo "restores the rules it changes to the values they had, and will not guess them"
	exit 2
fi
for v in "$restore_resume" "$restore_hold"; do
	case $v in true | false | 1 | 0) ;; *) echo "a boolean rule to restore is [$v]: not true/false/1/0"; exit 2 ;; esac
done
[[ $restore_keepalive =~ ^[0-9]+$ ]] || { echo "Network:ZoneKeepaliveMS to restore is [$restore_keepalive]: not a number"; exit 2; }
echo "== the rules to restore afterwards (from $restore_from): World:HailstoneResume $restore_resume," \
	"Network:ZoneKeepaliveMS $restore_keepalive, Zone:ResumeHoldLinkDead $restore_hold"

work=$(mktemp -d)
rules_on=0
installed=0
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
info() { echo "INFO $*"; }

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
# wait_zone MARKS PATTERN SECONDS: true once a zone line since MARKS matches PATTERN (grep -E)
wait_zone() {
	local i
	for ((i = 0; i < $3; i += 2)); do
		zone_since "$1" | grep -qE "$2" && return 0
		sleep 2
	done
	return 1
}
fill() { # QUEST OUT [extra sed args...]
	local in=$1 out=$2
	shift 2
	sed -e "s/@ZONE@/$zone/g" -e "s/@X@/$x/g" -e "s/@Y@/$y/g" -e "s/@Z@/$z/g" -e "s/@S@/$cs/g" -e "s/@W@/$cw/g" \
		-e "s/@QUIET@/$quiet/g" -e "s/@LOUD@/$loud/g" "$@" "$in" >"$out"
}
quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
rules() { # LOG RESUME KEEPALIVE HOLD
	fill "$here/reconnect_rules.quest" "$work/rules.quest" -e "s/@RESUME@/$2/g" -e "s/@KEEPALIVE@/$3/g" -e "s/@HOLD@/$4/g"
	timeout 240 "$probe" "$host" "$us" "$ps" --char "$cs" --seconds 60 --quest "$work/rules.quest" >"$1" 2>&1
	quest_done "$1"
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rules_on == 1 ]]; then
		echo "== cleanup: restoring the rules"
		if rules "$work/cleanup.log" "$restore_resume" "$restore_keepalive" "$restore_hold"; then
			echo "   restored"
		else
			echo "!! WARNING: could not restore the rules. Do it by hand NOW (#rules setdb World:HailstoneResume $restore_resume;"
			echo "   #rules setdb Network:ZoneKeepaliveMS $restore_keepalive; #rules setdb Zone:ResumeHoldLinkDead $restore_hold;"
			echo "   #reload rules global)"
			code=1
		fi
	fi
	if [[ $installed == 1 ]]; then
		sed -e "s/@ZONE@/$zone/g" "$here/reconnect_script_off.sql" | sh -c "$CONTENT_SQL" 2>/dev/null ||
			{ echo "!! WARNING: remove $zone/player.lua (updated_by c5-4b-smoke) from quest_scripts by hand"; code=1; }
	fi
	if [[ -n ${KEEP_WORK:-} ]]; then echo "work files kept in $work"; else rm -rf "$work"; fi
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

# play NAME USER PASS CHAR QUEST [probe args...]: one login; its log $work/NAME.log
play() {
	local name=$1 u=$2 p=$3 c=$4 quest=$5
	shift 5
	timeout 600 stdbuf -oL "$probe" "$host" "$u" "$p" --char "$c" --seconds 500 --quest "$quest" "$@" \
		</dev/null >"$work/$name.log" 2>&1
}
# the zone lines of a part, after its runs
part_zone() { zone_since "$work/$1.marks" >"$work/$1.zone"; }
count() { grep -cE "$1" "$2"; }
# S's hold runs out (or the stock link-dead logout ends) before S logs in again
settle() { # MARKS SECONDS
	wait_zone "$1" "Resume hold for \[$cs\] ran out|Client linkdead: $cs" "$2" || true
	sleep 5
}

echo "== 0. the test script and the rules"
line=$(echo "SELECT (SELECT COUNT(*) FROM quest_scripts), (SELECT COUNT(*) FROM quest_scripts WHERE path = '$zone/player.lua')" |
	sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err" | tail -1)
scripts=$(printf '%s' "$line" | cut -f1) own=$(printf '%s' "$line" | cut -f2)
case $scripts in '' | *[!0-9]*) fail "cannot read the content database: $(cat "$work/sql.err")"; exit 1 ;; esac
[ "$scripts" -gt 0 ] || { fail "the quest store is off (quest_scripts is empty)"; exit 1; }
[ "$own" = 0 ] || { fail "$zone already has a player.lua: pick another ZONE"; exit 1; }
p="FROM_BASE64('$(base64 -w0 "$here/reconnect_player.lua")')"
sed -e "s/@ZONE@/$zone/g" -e "s|@PLAYER@|$p|g" "$here/reconnect_script.sql" | sh -c "$CONTENT_SQL" 2>"$work/sql.err" ||
	{ fail "installing the test script: $(cat "$work/sql.err")"; exit 1; }
installed=1
pass "test script installed as $zone/player.lua"
rules_on=1
rules "$work/rules_on.log" true 500 true && pass "rules on: World:HailstoneResume true, Network:ZoneKeepaliveMS 500, Zone:ResumeHoldLinkDead true" ||
	{ fail "rules on: the quest did not finish"; exit 1; }

for part in $parts; do
	zone_marks >"$work/$part.marks"
	case $part in
	a1)
		echo "== a1. case A1 in a group, then the held link death runs out"
		fill "$here/reconnect_watch.quest" "$work/watch.quest"
		fill "$here/reconnect_a1.quest" "$work/a1.quest"
		play a1_w "$uw" "$pw" "$cw" "$work/watch.quest" &
		wpid=$!
		sleep 25
		play a1_s "$us" "$ps" "$cs" "$work/a1.quest"
		wait "$wpid"
		part_zone a1
		Z=$work/a1.zone
		grep -qE "attached case \[A1\]" "$Z" && pass "a1: the zone attached S's hello as case A1" || fail "a1: no \"attached case [A1]\" line"
		grep -E "attached case \[A1\]" "$Z" | grep -qE "resync \[[1-9][0-9]*\] scope \[0x3ff\]" &&
			pass "a1: the resync after accepted has every scope (0x3ff) and the id accepted named" ||
			fail "a1: the attach line has no resync of scope 0x3ff (or the ids differ)"
		grep -E "attached case \[A1\]" "$Z" | grep -q "NOT the id accepted named" && fail "a1: accepted named another resync id"
		grep -E "attached case \[A1\]" "$Z" | grep -q "offer \[sent\]" && pass "a1: a fresh offer followed" || fail "a1: no offer after the attach"
		n=$(count "Resume event player.resume for \[$cs\]: kind \[3\]" "$Z")
		((n == 1)) && pass "a1: player.resume {reconnect} raised once" || fail "a1: player.resume raised $n times, expected 1"
		grep -qE "Resume hold for \[$cs\] \(stream lost\): held" "$Z" && pass "a1: S's lost link (its probe went) was held" ||
			fail "a1: no hold for S after its probe went"
		grep -qE "Resume hold for \[$cs\] ran out \(the window ended\)" "$Z" && pass "a1: the hold ran out at the window's end" ||
			fail "a1: the hold did not run out within the run"
		grep -qE "Client linkdead: $cs" "$Z" && fail "a1: the stock lost-link branch ran for S" ||
			pass "a1: the stock lost-link branch never ran for S"
		grep -E "Resume hold for \[$cs\]" "$Z" | grep -oE "group \[[a-z]+\] merc \[[a-z]+\]" | head -1 | sed 's/^/INFO a1: at the hold: /'
		quest_done "$work/a1_w.log" && pass "a1: W saw S held (in the group, no linkdead message, no events), then the group message and S out of the group" ||
			{ fail "a1: W's checks:"; grep -E 'QUEST FAIL' "$work/a1_w.log" | sed 's/^/  /'; }
		grep -E "chat: c54b counts $cs" "$work/a1_w.log" | tail -1 | sed 's/^.*chat: /INFO a1: the counts at the end: /'
		grep -q 'RESUME: hello session got' "$work/a1_s.log" && info "a1: S's probe: $(grep -m1 'RESUME: hello session got' "$work/a1_s.log" | sed 's/^ *//')"
		settle "$work/a1.marks" 30
		;;
	a2)
		echo "== a2. case A2 from #resync hold: the buffer binds the new session (S5-15's live part)"
		fill "$here/reconnect_a2.quest" "$work/a2.quest"
		play a2_s "$us" "$ps" "$cs" "$work/a2.quest"
		settle "$work/a2.marks" 120
		part_zone a2
		Z=$work/a2.zone
		grep -qE "Resume hold for \[$cs\] \(#resync hold\): held" "$Z" && pass "a2: #resync hold held S (its stream parked)" ||
			{ fail "a2: #resync hold did not hold S (ZoneState:AllowFaultCommands on?)"; grep -E "resync hold|Resume hold" "$Z" | head -3 | sed 's/^/  /'; }
		line=$(grep -E "attached case \[A2\]" "$Z" | head -1)
		[[ -n $line ]] && pass "a2: the zone attached S's hello as case A2" || fail "a2: no \"attached case [A2]\" line"
		delivered=$(sed -nE 's/.*buffer \[([0-9]+)\] packets delivered.*/\1/p' <<<"$line")
		[[ ${delivered:-0} -ge 1 ]] && pass "a2: the buffer delivered $delivered packet(s) kept while held, then the resync (S5-15 re-run)" ||
			fail "a2: the buffer delivered [${delivered:-none}] packets"
		grep -qE "resync \[[1-9][0-9]*\] scope \[0x3ff\]" <<<"$line" && pass "a2: the resync has every scope" || fail "a2: no full resync after the attach"
		n=$(count "Resume event player.resume for \[$cs\]: kind \[3\]" "$Z")
		((n == 1)) && pass "a2: player.resume raised once" || fail "a2: player.resume raised $n times"
		quest_done "$work/a2_s.log" && pass "a2: the probe's run passed (accepted, then its parked game session closed)" ||
			fail "a2: the probe's run did not finish every step (a probe from client commit 877a030ad on waits for the hello's answer when the close comes first)"
		;;
	blackout)
		echo "== blackout. 70 s: the stale stream is held for the rest of the window"
		fill "$here/reconnect_blackout.quest" "$work/blackout.quest" -e "s/@BLACKOUT@/70/g" -e "s/@OFFERED@/offered/g" \
			-e "s/@HOLDSAY@//g" -e "s/@HOLDEXPECT@//g"
		play blackout_s "$us" "$ps" "$cs" "$work/blackout.quest"
		settle "$work/blackout.marks" 60
		part_zone blackout
		Z=$work/blackout.zone
		line=$(grep -E "Resume hold for \[$cs\] \(stream lost\): held" "$Z" | head -1)
		held=$(sed -nE 's/.*held for \[([0-9]+)\] ms.*/\1/p' <<<"$line")
		heard=$(sed -nE 's/.*last heard \[([0-9-]+)\] ms ago.*/\1/p' <<<"$line")
		[[ -n $held ]] && pass "a stale stream was held: for $held ms, last heard $heard ms ago" || fail "blackout: no hold line for S"
		[[ -n $held && $held -ge 25000 && $held -le 32000 ]] && pass "blackout: the hold is the rest of the 90 s window (about 30 s)" ||
			fail "blackout: held for [${held:-none}] ms, expected about 30000 (Zone:ClientLinkdeadMS minus 60 s stale)"
		grep -qE "Resume hold for \[$cs\] ran out \(the window ended\)" "$Z" && pass "blackout: the hold ran out" || fail "blackout: the hold did not run out"
		grep -qE "Client linkdead: $cs" "$Z" && fail "blackout: the stock branch ran too" || pass "blackout: the stock branch did not run"
		quest_done "$work/blackout_s.log" && pass "blackout: the probe's link died after the blackout" || fail "blackout: the probe's run did not pass"
		;;
	off)
		echo "== off. Zone:ResumeHoldLinkDead false: the stock branch"
		rules "$work/rules_off.log" true 500 false && pass "off: Zone:ResumeHoldLinkDead false" || fail "off: the rule quest did not finish"
		fill "$here/reconnect_blackout.quest" "$work/off.quest" -e "s/@BLACKOUT@/70/g" -e "s/@OFFERED@/offered/g" \
			-e "s/@HOLDSAY@/say #resync hold/g" -e "s/@HOLDEXPECT@/expect-chat hold refused/g"
		play off_s "$us" "$ps" "$cs" "$work/off.quest"
		settle "$work/off.marks" 120
		part_zone off
		Z=$work/off.zone
		grep -qE "Resume hold for \[$cs\] \(stream lost\): not held, Zone:ResumeHoldLinkDead is off" "$Z" &&
			pass "off: not held, the rule is off" || fail "off: no \"not held, Zone:ResumeHoldLinkDead is off\" line"
		grep -qE "Client linkdead: $cs" "$Z" && pass "off: the stock lost-link branch ran" || fail "off: no stock \"Client linkdead\" line"
		quest_done "$work/off_s.log" && pass "off: #resync hold refused, then the stock link death" || fail "off: the probe's run did not pass"
		rules "$work/rules_back.log" true 500 true && pass "off: Zone:ResumeHoldLinkDead true again" || fail "off: the rule did not go back on"
		;;
	nocap)
		echo "== nocap. no bit 3: today's behaviour"
		fill "$here/reconnect_blackout.quest" "$work/nocap.quest" -e "s/@BLACKOUT@/70/g" -e "s/@OFFERED@/not-offered/g" \
			-e "s/@HOLDSAY@/say #resync hold/g" -e "s/@HOLDEXPECT@/expect-chat hold refused/g"
		play nocap_s "$us" "$ps" "$cs" "$work/nocap.quest" --nocap resume
		settle "$work/nocap.marks" 120
		part_zone nocap
		Z=$work/nocap.zone
		grep -qE "Resume hold for \[$cs\] \(stream lost\)" "$Z" && fail "nocap: the zone considered a hold for a client without bit 3" ||
			pass "nocap: no hold considered (no bit 3)"
		grep -qE "Client linkdead: $cs" "$Z" && pass "nocap: the stock lost-link branch ran" || fail "nocap: no stock \"Client linkdead\" line"
		grep -qE "Resume hold for \[$cs\] \(#resync hold\): not held, no resume" "$Z" && pass "nocap: #resync hold refused (no resume)" ||
			fail "nocap: #resync hold was not refused for lack of bit 3"
		quest_done "$work/nocap_s.log" && pass "nocap: the probe saw no offer and the stock link death" || fail "nocap: the probe's run did not pass"
		;;
	engine)
		echo "== engine. the design's table with the resume engine (CR3)"
		[[ $engine == 1 ]] || { fail "engine: set ENGINE=1 (the probe needs CR3, slice C5-4c)"; continue; }
		fill "$here/reconnect_watch_engine.quest" "$work/watch_engine.quest"
		fill "$here/reconnect_engine.quest" "$work/engine.quest"
		play engine_w "$uw" "$pw" "$cw" "$work/watch_engine.quest" &
		wpid=$!
		sleep 25
		play engine_s "$us" "$ps" "$cs" "$work/engine.quest"
		wait "$wpid"
		settle "$work/engine.marks" 60
		part_zone engine
		Z=$work/engine.zone
		cases=$(grep -oE "attached case \[A[12]\]" "$Z" | sed -E 's/.*\[(A[12])\]/\1/' | tr '\n' ',' | sed 's/,$//')
		[[ $cases == "A1,A1,A2,A2" ]] && pass "engine: resumed in order $cases" || fail "engine: attaches [$cases], expected A1,A1,A2,A2"
		n=$(count "Resume event player.resume for \[$cs\]: kind \[3\]" "$Z")
		((n == 4)) && pass "engine: player.resume 4 times" || fail "engine: player.resume $n times, expected 4"
		grep -qE "Client linkdead: $cs" "$Z" && fail "engine: the stock branch ran for S" || pass "engine: the stock branch never ran for S"
		grep -qE "Resume hold for \[$cs\] ran out \(the window ended\)" "$Z" && pass "engine: the last blackout's hold ran out" ||
			fail "engine: the last blackout's hold did not run out"
		quest_done "$work/engine_s.log" && pass "engine: S's run passed (no zone load, in the group, spawns kept, the last blackout a link death)" ||
			{ fail "engine: S's checks:"; grep 'QUEST FAIL' "$work/engine_s.log" | sed 's/^/  /'; }
		quest_done "$work/engine_w.log" && pass "engine: W heard nothing until the last blackout, then the group message" ||
			{ fail "engine: W's checks:"; grep 'QUEST FAIL' "$work/engine_w.log" | sed 's/^/  /'; }
		;;
	*)
		fail "unknown part [$part]"
		;;
	esac
done

echo "== rules restored"
if rules "$work/rules_restore.log" "$restore_resume" "$restore_keepalive" "$restore_hold"; then
	rules_on=0
	pass "rules restored: World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive, Zone:ResumeHoldLinkDead $restore_hold"
else
	fail "rules restore: the quest did not finish (the EXIT trap tries once more)"
fi
exit $failed
