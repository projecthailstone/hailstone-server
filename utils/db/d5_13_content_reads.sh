#!/usr/bin/env bash
# D5-13's live tests (docs/server/hot-patch-ops.md 12.7 and 15, D5-13 "Live"), run by the integrator on the host
# once world, zone and hs-control of this build are installed. Each test starts its own zone process with
# HS_CONTENT_READS (so hailstorm.json and the running zones are left alone) and reads that zone's log.
#
#   d5_13_content_reads.sh check [SECONDS]
#       the content-only user check: needs `d5_13_content_user.sh apply`. Starts zone $ZONE on port $PORT with
#       {"mode": "check"} and lets it run SECONDS (default 120; walk a character into it meanwhile, or run the smoke
#       set against it, for more coverage). PASS when its log has no "Content reads: REFUSED" line; otherwise every
#       refused query shape is listed: each is fixed (read through `database`) or its table added to ReaderTables().
#       The "write through content_db" lines are listed for information (they run on the primary).
#   d5_13_content_reads.sh replica
#       a publish read through a lagging replica: needs `d5_13_content_user.sh apply` and `d5_13_replica.sh up`.
#       Starts a dynamic zone process with {"mode": "replica", "credentials_file": "content-reads-replica.json"} and
#       publishes a one-row change set (npc_types $NPC lastname) four times:
#         1. replica in step: re-read from the replica within 1 s, version shown = published
#         2. replication paused 3 s around the publish: re-read from the replica after about 3 s, version shown =
#            published (the wait worked: no STALE line)
#         3. paused 8 s: re-read from the primary after about 5 s (gtid_wait_ms), version shown = published; content
#            reads held on the primary until the replica catches up after it resumes
#         4. a hand publish (hsctl content published, no position in the message): the zone reads the primary's
#            position and re-reads from the replica
#       then puts the NPC's lastname back with a fifth change set.
#   d5_13_content_reads.sh all [SECONDS]    check, then replica
#
# Environment: C (container, default hailstorm-server), BIN (this build's bin folder in the container, default
# /server/bin), ZONE (default tutorialb: a zone no player is in; it must not be running already), PORT (default 7098),
# NPC (an npc_types id, required for replica), OWNER (an hs-control owner for the API token, default the first),
# HSCTL_URL (default http://<the container's address>:3010), SCRATCH (token folder, default ../scratch-d5-13).
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
C=${C:-hailstorm-server}
BIN=${BIN:-/server/bin}
ZONE=${ZONE:-tutorialb}
PORT=${PORT:-7098}
SCRATCH=${SCRATCH:-$top/scratch-d5-13}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
WAIT=${WAIT:-30}
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
die() { echo "d5_13_content_reads: $*" >&2; exit 2; }
say() { echo "== $*"; }
dx() { docker exec "$C" sh -c "$1"; }
command -v jq >/dev/null || die "needs jq"
case "$ZONE$PORT" in *[!A-Za-z0-9_]*) die "unexpected ZONE or PORT" ;; esac

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		if [ -z "$owner" ]; then
			local db
			db=$(jq -r '.server.database.db' "$top/test-server/runtime/eqemu_config.json")
			owner=$(docker exec "$DB_CONTAINER" sh -c "mariadb -N -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" $db -e \"SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1\"" 2>/dev/null)
		fi
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" "$BIN/hs-control" admin:token "$owner" --name d5-13-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
[ -n "${HSCTL_URL:-}" ] || HSCTL_URL="http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$HSCTL_URL" -w /server "$C" "$BIN/hsctl" "$@"; }

# start_zone <tag> <settings json> [zone:port]: a zone process of this build, its log /server/logs/d5-13-<tag>.log
start_zone() {
	local tag=$1 settings=$2 arg=${3:-}
	dx "[ -x '$BIN/zone' ]" || die "no zone binary in $BIN (inside $C)"
	docker exec -d -e HS_CONTENT_READS="$settings" "$C" sh -c \
		"echo \$\$ > /tmp/d5-13-$tag.pid; cd /server && exec '$BIN/zone' $arg > /server/logs/d5-13-$tag.log 2>&1"
	sleep 1
}
stop_zone() {
	dx "[ -f /tmp/d5-13-$1.pid ] && kill \$(cat /tmp/d5-13-$1.pid) 2>/dev/null; rm -f /tmp/d5-13-$1.pid" || true
}
log_of() { echo "/server/logs/d5-13-$1.log"; }
clean() { dx "sed 's/\x1b\[[0-9;]*m//g' '$1' 2>/dev/null"; }
wait_for() { # <file> <regex> [seconds]
	local f=$1 re=$2 s=${3:-$WAIT} i
	for ((i = 0; i < s * 2; i++)); do
		clean "$f" | grep -qE "$re" && return 0
		sleep 0.5
	done
	return 1
}

check() {
	local secs=${1:-120} log
	log=$(log_of check)
	dx "[ -f /server/content-reads.json ]" || die "no /server/content-reads.json: run d5_13_content_user.sh apply"
	dx "pgrep -af 'zone $ZONE' | grep -v pgrep" && die "a zone process for $ZONE runs already: set ZONE"
	say "check: zone $ZONE:$PORT with the content-only user, $secs s"
	start_zone check '{"mode": "check"}' "$ZONE:$PORT"
	if wait_for "$log" "Content reads: mode \[check,?\]"; then pass "the zone routes content_db's reads to the content reader"; else fail "no 'Content reads: mode [check]' line in $log"; fi
	wait_for "$log" "Zone [Bb]ootup|Zone booted|Loaded .*zone points|[Zz]one [Ll]oaded" 60 || echo "note: no boot line seen in 60 s"
	sleep "$secs"
	stop_zone check
	local refused writes
	refused=$(clean "$log" | grep -E "Content reads: REFUSED" || true)
	writes=$(clean "$log" | grep -E "Content reads: write through content_db" || true)
	if [ -n "$writes" ]; then
		echo "writes through content_db (run on the primary; information):"
		echo "$writes" | sed 's/^.*Content reads: /  /'
	fi
	if [ -z "$refused" ]; then
		pass "no read refused for the content-only user ($(clean "$log" | wc -l) log lines)"
	else
		fail "$(echo "$refused" | wc -l) query shapes refused for the content-only user (fix each, or add its table to ReaderTables()):"
		echo "$refused" | sed 's/^.*Content reads: /  /'
	fi
}

# publish_one <tag>: a one-row change set on npc_types $NPC, published; prints the content version
publish_one() {
	local tag=$1 id out
	id=$(hsctl cs new "d5-13 $tag" | sed -n 's/^Change set \([0-9]*\) created\./\1/p')
	[ -n "$id" ] || { echo "0"; return 1; }
	hsctl cs set "$id" npc_types "id=$NPC" "lastname=d513$tag" >/dev/null || { echo "0"; return 1; }
	out=$(hsctl cs publish "$id")
	echo "$out" | sed -n 's/^Change set [0-9]* published: content version \([0-9]*\).*/\1/p'
}

# expect <log> <from line> <regex> <what>: a line after <from> matching <regex> within WAIT s
expect() {
	local log=$1 from=$2 re=$3 what=$4 i line=""
	for ((i = 0; i < WAIT * 2; i++)); do
		line=$(clean "$log" | tail -n +$((from + 1)) | grep -E "Content reads: publish re-read" | head -1)
		[ -n "$line" ] && break
		sleep 0.5
	done
	if [ -z "$line" ]; then fail "$what: no re-read line"; return; fi
	echo "  ${line##*Content reads: }"
	if echo "$line" | grep -qE "STALE"; then fail "$what: STALE"; return; fi
	if echo "$line" | grep -qE "$re"; then pass "$what"; else fail "$what (wanted /$re/)"; fi
}
lines() { clean "$1" | wc -l; }

replica() {
	[ -n "${NPC:-}" ] || die "set NPC to an npc_types id"
	case "$NPC" in *[!0-9]*) die "NPC must be a number" ;; esac
	dx "[ -f /server/content-reads-replica.json ]" || die "no /server/content-reads-replica.json: run d5_13_replica.sh up"
	token
	local log v n orig
	log=$(log_of replica)
	orig=$(hsctl --json content get npc_types "id=$NPC" | jq -r '.row.lastname // .lastname // ""')
	say "replica: a dynamic zone reading content from the replica"
	start_zone replica '{"mode": "replica", "credentials_file": "content-reads-replica.json", "gtid_wait_ms": 5000}'
	if wait_for "$log" "Content reads: mode \[replica,?\]"; then pass "the zone reads content from the replica"; else fail "no 'Content reads: mode [replica]' line"; fi
	wait_for "$log" "[Cc]onnected to [Ww]orld|world.*(accepted|connected)" 30 || echo "note: no world connection line seen"
	sleep 3

	say "1. replica in step"
	n=$(lines "$log"); v=$(publish_one a)
	expect "$log" "$n" "from the replica after \[[0-9]{1,3}\] ms.*shows content version \[$v\] publish \[$v\]" "in step: re-read from the replica at once, version $v"

	say "2. replication paused 3 s"
	"$here/d5_13_replica.sh" pause >/dev/null
	n=$(lines "$log"); v=$(publish_one b)
	sleep 3
	"$here/d5_13_replica.sh" resume >/dev/null
	# the wait is the pause left after the publish call returned (its notice can come well before), so any wait of
	# half a second or more shows the zone held the re-read for the replica (wave 6: 1,028 ms)
	expect "$log" "$n" "from the replica after \[([5-9][0-9]{2}|[1-4][0-9]{3})\] ms.*shows content version \[$v\] publish \[$v\]" "lagging 3 s: waited, then the replica shows version $v"

	say "3. replication paused 8 s"
	"$here/d5_13_replica.sh" pause >/dev/null
	n=$(lines "$log"); v=$(publish_one c)
	expect "$log" "$n" "from the primary .* after \[(4[89][0-9]{2}|5[0-9]{3})\] ms.*shows content version \[$v\] publish \[$v\]" "lagging 8 s: the primary after the 5 s wait, version $v"
	sleep 4
	"$here/d5_13_replica.sh" resume >/dev/null
	# the timed-out re-read held content_db on the primary (a respawn meanwhile reads the new row there); the hold
	# ends once the replica has caught up
	if clean "$log" | tail -n +$((n + 1)) | grep -qE "Content reads: (still )?holding content reads on the primary" &&
		wait_for "$log" "Content reads: the replica reached .* content reads go to it again" 10; then
		pass "lagging 8 s: content reads held on the primary until the replica caught up"
	else
		fail "lagging 8 s: no hold, or it did not end after the replica resumed"
	fi

	say "4. hand publish (no position in the message)"
	sleep 2
	n=$(lines "$log")
	hsctl content published --npc-type "$NPC" --summary "d5-13 hand publish" >/dev/null || fail "hsctl content published"
	expect "$log" "$n" "from the replica after .*position \[[0-9]+-[0-9]+-[0-9]+" "hand publish: the primary's position, then the replica"

	say "putting npc_types $NPC lastname back"
	local id
	id=$(hsctl cs new "d5-13 restore" | sed -n 's/^Change set \([0-9]*\) created\./\1/p')
	[ -n "$id" ] && hsctl cs set "$id" npc_types "id=$NPC" "lastname=$orig" >/dev/null && hsctl cs publish "$id" >/dev/null \
		|| echo "note: restore npc_types $NPC lastname to [$orig] by hand"
	stop_zone replica
	"$here/d5_13_replica.sh" status | sed 's/^/  /'
}

case "${1:-}" in
check) check "${2:-120}" ;;
replica) replica ;;
all) check "${2:-120}"; replica ;;
*) sed -n '2,30p' "$0" >&2; exit 2 ;;
esac
[ "$failed" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit "$failed"
