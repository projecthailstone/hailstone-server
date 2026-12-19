#!/usr/bin/env bash
# D5-2b's live test on the test server (hot-patch-ops.md 4.5 and 15, D5-2b "Live"): two releases whose content build
# hashes differ boot side by side, each from its own segments. Run by the integrator on the host once world and the
# zones run a build with D5-2b. It starts extra dynamic zone processes beside the running server and runs
# `world content:build-segments` of the "other release"; it changes no database row and no file of the running build
# (the script checks that), and `cleanup` removes what it added under the registry folder.
#
# One build plays the second release: HS_CONTENT_LAYOUT=<16 hex> makes a process say another content layout hash
# (as HS_SERVERTALK_WINDOW does for D5-2a), so its build hash, its current.<hash> and the segments it accepts are
# another release's. A real second release works the same: NEW=/server/releases/<sha>/bin with FAKE= (empty).
#
#   live-d5-2b.sh check            the registry folder: world's current.<A> and the legacy "current" name the same
#                                  version; world's and the zones' logs name build A
#   live-d5-2b.sh side-by-side     1. `world content:build-segments` of release B builds B's segments of the published
#                                     version and writes current.<B>; current.<A> and "current" are unchanged
#                                  2. a zone of B boots from B's segments (its log: build [B])
#                                  3. a zone of a third layout C, which has no segments, maps nothing: it waits and
#                                     gives up with "another layout" (REFUSE_WAIT, default 130 s: zones wait 120 s)
#                                  4. a zone of A still boots from A's
#                                  5. world's files are unchanged
#   live-d5-2b.sh retire           `world content:retire-layout $FAKE` (release A's binary): current.<B> goes, A's
#                                  current.<A> and "current" are unchanged (skipped when FAKE is empty)
#   live-d5-2b.sh cleanup          removes current.<B>, current.<C> and B's segment files (only the fake layouts':
#                                  the build side-by-side's build-segments printed, and those the zones logged)
#   live-d5-2b.sh all              check, side-by-side, retire, cleanup
#
# Environment: C (container, default hailstorm-server), NEW (the bin folder of release B inside the container, default
# /server/bin), OLD (release A's, default /server/bin), FAKE (B's layout override, default 00000000d52b0b01; empty for
# a real second release), OTHER (C's, default 00000000d52b0c02), ROOT (the registry folder, default
# /server/shared/content), WAIT (seconds to wait for a zone's registry line, default 60), REFUSE_WAIT.
set -uo pipefail

C=${C:-hailstorm-server}
NEW=${NEW:-/server/bin}
OLD=${OLD:-/server/bin}
FAKE=${FAKE-00000000d52b0b01}
OTHER=${OTHER:-00000000d52b0c02}
ROOT=${ROOT:-/server/shared/content}
WAIT=${WAIT:-60}
REFUSE_WAIT=${REFUSE_WAIT:-130}
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
dx() { docker exec "$C" sh -c "$1"; }

world_log() { dx 'ls -t /server/logs/world_*.log 2>/dev/null | head -1'; }
legacy() { dx "cat '$ROOT/current' 2>/dev/null"; }
build_of() { echo "$1" | awk '{print $3}'; } # "<set> <version> <build>"

# start_zone <tag> <bin-dir> [env assignment]: a dynamic zone, its log in /server/logs/d5-2b-<tag>.log, its pid in
# /tmp/d5-2b-<tag>.pid inside the container
start_zone() {
	local tag=$1 bin=$2 envs=${3:-}
	dx "[ -x '$bin/zone' ]" || { echo "no zone binary in $bin (inside $C)"; exit 2; }
	docker exec -d "$C" sh -c "echo \$\$ > /tmp/d5-2b-$tag.pid; cd /server && exec env $envs '$bin/zone' > /server/logs/d5-2b-$tag.log 2>&1"
	sleep 1
}

stop_zone() {
	local tag=$1
	dx "[ -f /tmp/d5-2b-$tag.pid ] && kill \$(cat /tmp/d5-2b-$tag.pid) 2>/dev/null; rm -f /tmp/d5-2b-$tag.pid" || true
}

# wait_for <file> <regex> <seconds>. The console log moves a comma that follows a bracket inside it ("build [x,]"), so
# the build patterns allow one.
wait_for() {
	local f=$1 re=$2 secs=$3 i
	for ((i = 0; i < secs * 2; i++)); do
		dx "sed 's/\x1b\[[0-9;]*m//g' '$f' 2>/dev/null | grep -qE '$re'" && return 0
		sleep 0.5
	done
	return 1
}

zone_line() { # the zone's first line matching <regex>, colours stripped
	dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2b-$1.log | grep -E '$2' | head -1"
}

check() {
	echo "registry folder $ROOT:"
	dx "cd '$ROOT' && for f in current current.*; do [ -f \"\$f\" ] && printf '  %-26s %s' \"\$f\" \"\$(cat \"\$f\")\" && echo; done"
	local cur a
	cur=$(legacy)
	[ -n "$cur" ] || { fail "no $ROOT/current"; return; }
	a=$(build_of "$cur")
	if [ "$(dx "cat '$ROOT/current.$a' 2>/dev/null")" = "$cur" ]; then
		pass "current.$a names what the legacy current does: $cur"
	else
		fail "current.$a is missing or differs from the legacy current ($cur): world is not a D5-2b build?"
	fi
	local log
	log=$(world_log)
	dx "sed 's/\x1b\[[0-9;]*m//g' '$log' | grep -E 'Content registry: set \[' | tail -1" | sed 's/^/  world: /'
	dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/zone/*.log 2>/dev/null | grep -ohE 'this zone is build \[[0-9a-f]+\]' | sort | uniq -c" | sed 's/^/  zones: /'
}

side_by_side() {
	local before_legacy a before_a out b
	before_legacy=$(legacy)
	[ -n "$before_legacy" ] || { fail "no $ROOT/current: is world up?"; return; }
	a=$(build_of "$before_legacy")
	before_a=$(dx "cat '$ROOT/current.$a' 2>/dev/null")
	echo "release A: build $a, current.$a = $before_a"

	# 1. release B's segments
	local envb=""
	[ -n "$FAKE" ] && envb="HS_CONTENT_LAYOUT=$FAKE"
	out=$(dx "cd /server && env $envb '$NEW/world' content:build-segments 2>&1")
	local rc=$?
	echo "$out" | grep -E 'content:build-segments' | sed 's/^/  /'
	b=$(echo "$out" | grep -oE 'wrote \[current\.[0-9a-f]{16}\]' | grep -oE '[0-9a-f]{16}' | tail -1)
	if [ $rc = 0 ] && [ -n "$b" ]; then
		pass "build-segments of release B wrote current.$b"
		[ -n "$FAKE" ] && dx "echo $b > /tmp/d5-2b-b.hash"
	else
		fail "world content:build-segments (exit $rc) wrote no current.<B>"
		return
	fi
	[ "$b" != "$a" ] && pass "B's build hash differs from A's" || fail "B's build hash is A's ($a): set FAKE, or NEW to a release of another layout"
	[ "$(legacy)" = "$before_legacy" ] && pass "the legacy current is unchanged" || fail "the legacy current changed: $(legacy)"
	[ "$(dx "cat '$ROOT/current.$a'")" = "$before_a" ] && pass "current.$a is unchanged" || fail "current.$a changed"

	# 2. a zone of B boots from B's segments
	start_zone b "$NEW" "$envb"
	if wait_for /server/logs/d5-2b-b.log "Content registry: set \[[0-9a-f]+\] version \[[0-9]+\] build \[$b,?\]" "$WAIT"; then
		pass "a zone of release B boots from B's segments"
		zone_line b 'this zone is build|Content registry: set \['
	else
		fail "the zone of B did not log 'Content registry: set [...] build [$b]' within $WAIT s"
		zone_line b 'Content registry|Loading items'
	fi
	sleep 5 # world's version message reaches it: it must take its own build's segments, not refuse
	if dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2b-b.log | grep -qE 'not taken|did not prepare'"; then
		fail "the zone of B refused world's version message"
		zone_line b 'not taken|did not prepare'
	else
		pass "the zone of B took world's version message (no 'not taken')"
	fi

	# 3. a zone of a third layout maps nothing
	start_zone c "$NEW" "HS_CONTENT_LAYOUT=$OTHER"
	if wait_for /server/logs/d5-2b-c.log 'Loading items and spells failed: .*another layout' "$REFUSE_WAIT"; then
		pass "a zone of a third layout maps neither A's nor B's segments"
		zone_line c 'Loading items and spells failed'
	else
		fail "the zone of the third layout did not give up with 'another layout' within $REFUSE_WAIT s"
	fi
	if dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2b-c.log | grep -qE 'Content registry: set \['"; then
		fail "the zone of the third layout mapped segments"
	fi
	stop_zone c

	# 4. a zone of A still boots from A's
	start_zone a "$OLD"
	if wait_for /server/logs/d5-2b-a.log "Content registry: set \[[0-9a-f]+\] version \[[0-9]+\] build \[$a,?\]" "$WAIT"; then
		pass "a zone of release A boots from A's segments"
	else
		fail "the zone of A did not log 'Content registry: set [...] build [$a]' within $WAIT s"
		zone_line a 'Content registry|Loading items'
	fi

	# 5. world's files are unchanged
	[ "$(legacy)" = "$before_legacy" ] && pass "the legacy current is still A's" || fail "the legacy current changed: $(legacy)"
	[ "$(dx "cat '$ROOT/current.$a'")" = "$before_a" ] && pass "current.$a is still $before_a" || fail "current.$a changed"
	stop_zone b
	stop_zone a
	echo "B = $b (run 'cleanup' to remove its files)"
}

# retire: `world content:retire-layout $FAKE` removes the fake layout's current.<B> files and prunes; A's stay
retire() {
	local before_legacy a before_a out rc b
	[ -n "$FAKE" ] || { echo "retire: FAKE is empty (a real second release: D5-6 retires it); skipped"; return; }
	before_legacy=$(legacy)
	a=$(build_of "$before_legacy")
	before_a=$(dx "cat '$ROOT/current.$a' 2>/dev/null")
	b=$(dx "cat /tmp/d5-2b-b.hash 2>/dev/null")
	out=$(dx "cd /server && '$OLD/world' content:retire-layout $FAKE 2>&1")
	rc=$?
	echo "$out" | grep -E 'content:retire-layout' | sed 's/^/  /'
	[ $rc = 0 ] && pass "content:retire-layout $FAKE exited 0" || fail "content:retire-layout $FAKE exited $rc"
	if [ -n "$b" ]; then
		dx "[ ! -e '$ROOT/current.$b' ]" && pass "current.$b (B's) is gone" || fail "current.$b is still there"
	fi
	[ "$(legacy)" = "$before_legacy" ] && pass "the legacy current is unchanged" || fail "the legacy current changed: $(legacy)"
	[ "$(dx "cat '$ROOT/current.$a' 2>/dev/null")" = "$before_a" ] && pass "current.$a is unchanged" || fail "current.$a changed"
}

cleanup() {
	# the builds the fake layouts made, as their zones logged them ("this zone is build [X] (content layout [L])"),
	# never world's own
	# plus the build build-segments printed (side-by-side saved it), even if no zone of B logged its build line
	local a b l builds
	a=$(build_of "$(legacy)")
	builds=$(dx "cat /tmp/d5-2b-b.hash 2>/dev/null")
	for l in $FAKE $OTHER; do
		[ -n "$l" ] || continue
		builds="$builds $(dx "sed 's/\x1b\[[0-9;]*m//g' /server/logs/d5-2b-*.log 2>/dev/null" |
			grep -oE "this zone is build \[[0-9a-f]{16}\] \(content layout \[$l\]\)" | grep -oE '[0-9a-f]{16}' | grep -v "^$l\$")"
	done
	for b in $(echo $builds | tr ' ' '\n' | grep -E '^[0-9a-f]{16}$' | sort -u); do
		[ "$b" = "$a" ] && continue
		dx "rm -f '$ROOT/current.$b'; find '$ROOT' -type f \( -name '*.$b' -o -name 'v*.$b.manifest' \) -delete"
		echo "removed current.$b and the segments of build $b"
	done
	dx "rm -f /server/logs/d5-2b-*.log /tmp/d5-2b-b.hash"
}

cmd=${1:-}; shift || true
case "$cmd" in
	check) check ;;
	side-by-side) side_by_side ;;
	retire) retire ;;
	cleanup) cleanup ;;
	all) check; side_by_side; retire; cleanup ;;
	*) sed -n '2,33p' "$0"; exit 2 ;;
esac
[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
