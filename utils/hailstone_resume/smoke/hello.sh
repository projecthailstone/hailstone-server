#!/usr/bin/env bash
# Client resume, slice C5-4a live checks (docs/server/client-resume.md 5.4, 7.1, 7.3 and 18; step5-plan.md C5-4a):
# the hello path, no attach. Run on the Docker host of the test server with world and zones built from the C5-4a branch
# (or later), hs-control's resume.key in place, and a playprobe from hailstone-client branch zone-resume (C5-0's
# `hello` verb).
#
#   PLAYPROBE=<playprobe> utils/hailstone_resume/smoke/hello.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR           a GM of status 255 (#zone, #rules setdb, #reload rules global)
#   HSC_CONTAINER  the server container (default hailstorm-server); zones' logs /server/logs/zone/*.log, world's the
#                  newest /server/logs/world_*.log
#   ZONE           the zone (default qrg) and X Y Z a spot in it (default 0 0 3)
#   MARIADB        the client command for the player database, as one string (never printed); the script reads
#                  World:HailstoneResume and Network:ZoneKeepaliveMS (ruleset RULESET, default "default") before it
#                  changes them and restores those values afterwards. Read-only: two SELECTs.
#   RESTORE_RESUME, RESTORE_KEEPALIVE   the values to restore instead (both or neither; one of the two ways is required)
#   BOTS_FILE      optional: LOAD's bots.txt ("account:password:Character" per line; utils/world_ha/load_setup.sh,
#                  `prepare` run first). With it, step 5 runs: MANY probes (default 50, at most the file's lines) log in
#                  together from this machine and each says hello with its newest token in the same few seconds.
#   MANY           how many of BOTS_FILE's lines step 5 uses (default 50)
#   MANY_WAIT      seconds each of them waits after its offer before its hello (default 30)
#
# Steps (the rules are changed for the test and restored after, also from the EXIT trap):
#   1. offers_rules_on.quest: World:HailstoneResume true, Network:ZoneKeepaliveMS 500 (bit 3 from the next login).
#   2. hello.quest (about 2.5 min): hellos to the offer's owner target (the zone's address and port):
#        tampered MAC -> refused 1; no token -> refused 1; the zone-in's token after its 120 s -> refused 2; then the
#        newest -> accepted and attached (C5-4b, case A1: the probe's Client moves to the hello's session and the zone
#        closes the game session, which ends the run). The zone must log one "Resume hello from [..]" line per hello,
#        with those outcomes and steps, make no Client for any resume stream ("New client from" never names a resume
#        stream's address and port), and the probe's game session must live on through the refusals. (Before C5-4b
#        the valid hello was "accepted-ready" and a replay after it was refused 6; a probe without CR3 cannot say a
#        second hello once its session moved, so the replay is the unit test's and C5-4c's.)
#   3. hello_world.quest and hello_world_control.quest: a hello to world's port gets no answer, and world makes no
#        Client for it: the login with the hello logs as many world "New connection from" lines as the same login
#        without it, and world logs no "Closed a resume stream" (its signature is never registered, so the second
#        guard is not even reached).
#   4. offers_rules_restore.quest: both rules back.
#   5. (BOTS_FILE only; the rules are on again for it and restored after) MANY probes, one address, hello together:
#        none refused 7, every one attached (the zone's "attached case [A1]" lines); the largest "ip count" a zone
#        logged is printed (the hellos it counted from this address in one second).
# Prints PASS/FAIL/INFO per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '6,24p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qrg}
x=${X:-0} y=${Y:-0} z=${Z:-3}
host=$1 user=$2 passwd=$3 char=$4
ruleset=${RULESET:-default}
many=${MANY:-50}
many_wait=${MANY_WAIT:-30}

restore_resume=${RESTORE_RESUME:-} restore_keepalive=${RESTORE_KEEPALIVE:-}
if [[ -n $restore_resume || -n $restore_keepalive ]]; then
	[[ -n $restore_resume && -n $restore_keepalive ]] || { echo "give both RESTORE_RESUME and RESTORE_KEEPALIVE, or neither"; exit 2; }
	restore_from="RESTORE_RESUME/RESTORE_KEEPALIVE"
elif [[ -n ${MARIADB:-} ]]; then
	rule_now() { # NAME DEFAULT
		local v
		v=$($MARIADB --skip-column-names -e "SELECT v.rule_value FROM rule_values v JOIN rule_sets s ON s.ruleset_id = v.ruleset_id WHERE s.name = '$ruleset' AND v.rule_name = '$1' LIMIT 1") || return 1
		echo "${v:-$2}"
	}
	restore_resume=$(rule_now World:HailstoneResume false) && restore_keepalive=$(rule_now Network:ZoneKeepaliveMS 9000) ||
		{ echo "cannot read the rules through MARIADB (ruleset [$ruleset])"; exit 2; }
	restore_from="the DB (ruleset $ruleset)"
else
	echo "set MARIADB (to read the current rules) or RESTORE_RESUME and RESTORE_KEEPALIVE: the script restores the"
	echo "rules it changes to the values they had, and will not guess them"
	exit 2
fi
case $restore_resume in true | false | 1 | 0) ;; *) echo "World:HailstoneResume to restore is [$restore_resume]: not true/false/1/0"; exit 2 ;; esac
[[ $restore_keepalive =~ ^[0-9]+$ ]] || { echo "Network:ZoneKeepaliveMS to restore is [$restore_keepalive]: not a number"; exit 2; }
if [[ -n ${BOTS_FILE:-} ]]; then
	[[ -r $BOTS_FILE ]] || { echo "BOTS_FILE [$BOTS_FILE] is not readable"; exit 2; }
	[[ $many =~ ^[0-9]+$ && $many -ge 1 ]] || { echo "MANY [$many] is not a count"; exit 2; }
fi
echo "== the rules to restore afterwards (from $restore_from): World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"

work=$(mktemp -d)
rules_on=0
quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
restore_rules() { # LOG
	timeout 240 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 60 --quest "$work/offers_rules_restore.quest" \
		>"$1" 2>&1
	quest_done "$1"
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rules_on == 1 ]]; then
		echo "== cleanup: the script ended early with the rules possibly changed; restoring them"
		if restore_rules "$work/cleanup.log"; then
			echo "   World:HailstoneResume $restore_resume and Network:ZoneKeepaliveMS $restore_keepalive again"
		else
			echo "!! WARNING: could not restore the rules. Do it by hand NOW (#rules setdb World:HailstoneResume $restore_resume;"
			echo "   #rules setdb Network:ZoneKeepaliveMS $restore_keepalive; #reload rules global):"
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
world_log() { docker exec "$container" sh -c 'cat "$(ls -t /server/logs/world_*.log | head -1)"'; }

fill() { # QUEST OUT
	sed -e "s/@ZONE@/$zone/g" -e "s/@X@/$x/g" -e "s/@Y@/$y/g" -e "s/@Z@/$z/g" -e "s/@WAIT@/$many_wait/g" \
		-e "s/@RESUME@/$restore_resume/g" -e "s/@KEEPALIVE@/$restore_keepalive/g" "$1" >"$2"
}

# play NAME QUEST [extra probe args...]: one login of CHAR; its log $work/NAME.log, the zones' new lines
# $work/NAME.zone, world's new lines $work/NAME.world
play() {
	local name=$1 quest=$2 wbefore
	shift 2
	zone_marks >"$work/$name.marks"
	wbefore=$(world_log | wc -l)
	timeout 400 stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 300 --quest "$quest" "$@" \
		>"$work/$name.log" 2>&1
	sleep 2
	zone_since "$work/$name.marks" >"$work/$name.zone"
	world_log | tail -n +"$((wbefore + 1))" >"$work/$name.world"
	if grep -q 'QUEST FAIL' "$work/$name.log"; then
		fail "$name: the probe's quest failed:"
		grep 'QUEST FAIL' "$work/$name.log" | sed 's/^/  /'
	fi
}

for q in hello hello_world hello_world_control hello_many offers_rules_restore; do
	fill "$here/$q.quest" "$work/$q.quest"
done

echo "== 1. rules on"
rules_on=1
play rules_on "$here/offers_rules_on.quest"
quest_done "$work/rules_on.log" && pass "rules on: World:HailstoneResume true, Network:ZoneKeepaliveMS 500" ||
	fail "rules on: the quest did not finish"

echo "== 2. hellos to the zone"
play hello "$work/hello.quest"
L=$work/hello.log Zl=$work/hello.zone
# the probe's last steps race: the zone sends `accepted` on the hello's session and closes the game session in one
# tick, so the run may end before the hello step reads its answer. The zone's lines below are the check.
if quest_done "$L"; then
	pass "hello: the probe's quest passed (1, 1, 2, accepted; the game session lived on, then ended at the attach)"
else
	info "hello: the probe's quest did not finish all its steps (the attach may close the game session before the probe reads accepted):"
	grep -E 'QUEST (PASS|FAIL)|RESUME: hello session got' "$L" | tail -6 | sed 's/^/  /'
fi
# the zone's outcomes, in order: "attached", "accepted-ready" or "refused [N]"
outcomes=$(grep -oE "Resume hello from \[[^]]*\]( attempt \[[0-9]+\] flags \[[^]]*\])?: (attached|accepted-ready|refused \[[0-9]+\]|dropped)" "$Zl" |
	sed -E 's/.*: (attached|accepted-ready|refused \[([0-9]+)\]|dropped)$/\1/; s/refused \[([0-9]+)\]/\1/' | tr '\n' ',' | sed 's/,$//')
[[ $outcomes == "1,1,2,attached" ]] && pass "hello: the zone's outcomes in order: $outcomes" ||
	fail "hello: the zone's outcomes [$outcomes], expected 1,1,2,attached"
steps=$(grep -oE "Resume hello from .*refused \[[0-9]+\] \([^)]*\) at step \[[0-9]\]" "$Zl" | sed -E 's/.*refused \[([0-9]+)\].*step \[([0-9])\]/\1@\2/' | tr '\n' ',' | sed 's/,$//')
[[ $steps == "1@3,1@3,2@4" ]] && pass "hello: each refusal at its step of 5.4: $steps" ||
	fail "hello: refusals at steps [$steps], expected 1@3,1@3,2@4"
grep -q "attached case \[A1\]" "$Zl" && pass "hello: attached as case A1 (the probe's live Client, same session)" ||
	fail "hello: no attached line of case A1"
# no Client for a resume stream: no "New client from" names a resume stream's address and port
mapfile -t streams < <(sed -nE 's/.*Resume stream from \[([^]]*)\]:\[([0-9]+)\].*/\1:\2/p' "$Zl")
clients=$(sed -nE 's/.*New client from \[([^]]*)\]:\[([0-9]+)\].*/\1:\2/p' "$Zl")
both=0
for s in "${streams[@]}"; do grep -qxF "$s" <<<"$clients" && both=1; done
((${#streams[@]} == 4)) && pass "hello: 4 resume streams reached the acceptor" ||
	fail "hello: ${#streams[@]} resume streams logged, expected 4"
((both == 0)) && pass "hello: no Client was made for a resume stream" || fail "hello: a resume stream's address also made a Client"
grep -qE "Resume hello from .*generation \[[0-9]+\] floor now \[[0-9]+\]" "$Zl" && info "hello: $(grep -oE "generation \[[0-9]+\] floor now \[[0-9]+\]" "$Zl" | head -2 | tr '\n' ' ')"

# the attached Client lost its new session when the probe exited: the zone holds its link death (C5-4b) until the
# window runs out; the next login of the character waits for that
echo "== 2b. the attached character's hold runs out (up to 120 s)"
held_out=0
for _ in $(seq 1 60); do
	if zone_since "$work/hello.marks" | grep -q "Resume hold for \[$char\] ran out"; then held_out=1; break; fi
	sleep 2
done
((held_out == 1)) && info "hello: the hold of $char ran out; the character logged out" ||
	info "hello: no \"Resume hold for [$char] ran out\" line within 120 s (the next login takes the character over)"

echo "== 3. a hello to world"
play world_control "$work/hello_world_control.quest"
play world_hello "$work/hello_world.quest"
quest_done "$work/world_hello.log" && pass "world: the probe's hello to world's port got no answer" ||
	fail "world: the quest did not pass (an answer came from world?)"
nc=$(grep -c "New connection from" "$work/world_control.world")
nh=$(grep -c "New connection from" "$work/world_hello.world")
((nh == nc)) && pass "world: $nh world connections with the hello, $nc without: no world Client for the hello" ||
	fail "world: $nh world connections with the hello, $nc without"
grep -q "Closed a resume stream" "$work/world_hello.world" &&
	fail "world: world identified a resume stream (its guard closed it, but the signature should not be registered)" ||
	pass "world: no resume stream was identified by world"

echo "== 4. rules restored"
if restore_rules "$work/rules_restore.log"; then
	rules_on=0
	pass "rules restored: World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"
else
	fail "rules restore: the quest did not finish (the EXIT trap tries once more)"
fi

if [[ -n ${BOTS_FILE:-} ]]; then
	echo "== 5. $many probes from one address say hello together"
	rules_on=1
	play rules_on2 "$here/offers_rules_on.quest"
	quest_done "$work/rules_on2.log" || fail "many: rules on did not finish"
	zone_marks >"$work/many.marks"
	n=0
	while IFS=: read -r acct pw ch && ((n < many)); do
		[[ -n $acct && -n $pw && -n $ch ]] || continue
		n=$((n + 1))
		timeout 300 stdbuf -oL "$probe" "$host" "$acct" "$pw" --char "$ch" --seconds 200 --quest "$work/hello_many.quest" \
			</dev/null >"$work/many_$n.log" 2>&1 &
	done <"$BOTS_FILE"
	wait
	sleep 2
	zone_since "$work/many.marks" >"$work/many.zone"
	att=$(grep -c "attached case \[A1\]" "$work/many.zone")
	((att == n)) && pass "many: all $n probes' hellos attached (case A1)" || fail "many: $att of $n probes' hellos attached"
	r7=$(grep -c "refused \[7\]" "$work/many.zone")
	((r7 == 0)) && pass "many: none refused 7" || fail "many: $r7 hellos refused 7"
	peak=$(grep -oE "Resume hello from .*ip count \[[0-9]+\]" "$work/many.zone" | sed -E 's/.*ip count \[([0-9]+)\].*/\1/' | sort -n | tail -1)
	info "many: the most hellos a zone counted from one address in one second: ${peak:-0} (of $n; the probes' logins spread them)"
	if restore_rules "$work/rules_restore2.log"; then
		rules_on=0
		pass "many: rules restored"
	else
		fail "many: rules restore did not finish (the EXIT trap tries once more)"
	fi
fi
exit $failed
