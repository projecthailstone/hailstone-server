#!/usr/bin/env bash
# W5-9's live chat check (docs/server/world-ha.md 10 and section 16's W5-9 row; hot-patch-ops.md 8.4): chat (UCS)
# under hs-node, its address the control address, and chat across a world handover and a UCS restart. Run by the
# integrator on the Docker host of the test server (hailstorm-server on the test host, under hs-node since D5-4b), with world
# built from W5-9 or later and hs-ucs-probe installed (below). Parts, in this order (default: config handover restart):
#
#   config    hs-node's `ucs` entry runs; server.ucs.host is server.world.address (the control address the zones hand
#             out); the leader world's log has the UCS link and UCS's log "Connected to world".
#   handover  Needs D5-5 (`hsctl world handover`, a standby world started through hs-node). Two chat probes (the load
#             characters CHAR_A and CHAR_B, offline) log in to UCS, join CHANNEL; A says a line before the handover,
#             two while it runs and one after. PASS when: the leader's pid changed and world_epoch rose by one; B got
#             all four lines; neither probe's chat link went down and each logged in once (a world handover does not
#             touch the clients' UCS links); the new leader logged the UCS link (the time from the handover call is
#             printed; FAIL past 15 s, the design's "chat back within 15 s"; the target is the handover's 5 s) and
#             UCS logged "Connected to world" again. Also A mails B through UCS during the handover (the mail row is
#             checked and deleted). The relay hold (the server change of W5-9): the new leader must log "UCS link up
#             [N] ms after the hold opened" (its hold opened at listen and was released when UCS connected) and no
#             "Dropped [..] message(s) for UCS". With ZONE_UCS set (below), a world-routed message is also sent from a
#             zone during the handover and its mail row must be there. NOTE: the zones' "UCS Server is now [online]".
#   restart   UCS restarted in place (`hsctl proc restart ucs`): the two probes' links go down (expected: a UCS restart
#             drops every chat link; clients reconnect by themselves), UCS is back on world, and a fresh pair logs in and
#             passes a channel line, all within 15 s of the restart. world must log a new "UCS link up ... held for it"
#             (its hold opened again on the lost link) and no "Dropped [..] message(s) for UCS".
#   manual    Prints the in-game steps (a Hailstone client; the probes cannot show the client's own retry and rejoin).
#
# Install the probe first (it is a test tool, built with the server: build/bin/hs-ucs-probe):
#   docker cp <worktree>/build/bin/hs-ucs-probe hailstorm-server:/server/bin/   # or PROBE=/src/.worktrees/<wt>/build/bin/hs-ucs-probe
#   docker exec hailstorm-server /server/bin/hs-ucs-probe --self-test /src/utils/patches/mail_opcodes.conf   # SELFTEST PASS
#
# Writes to the player DB (put back on exit): the two characters' accounts get karma 100 for the run (UCS refuses
# global-channel lines below level 8 with karma under 72), their character_data.mailkey is set to a key of this run
# (world writes a new one at their next login), and A's test mail to B is deleted.
#
# Environment: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server folder beside eqemu),
# SCRATCH (the API token's folder, as live-d5-4b.sh: ../scratch-d5-4b), OWNER, HSCTL_URL (as live-d5-4b.sh), PROBE
# (the probe's path in the container, default /server/bin/hs-ucs-probe), CHAR_A and CHAR_B (default Wloadaa and Wloadab,
# utils/world_ha/load_setup.sh's first two; any two offline characters), CHANNEL (default hsw59), HANDOVER (the
# command that runs the handover, default `hsctl world handover`), LOGS (default /tmp/w5_9: the probes' output),
# ZONE_UCS (optional: a command, run while the handover runs, that makes a zone send UCS mail through world, i.e. a quest
# calling eq.send_mail(W59_TO, "w5-9", W59_SUBJECT, ...) with the W59_TO and W59_SUBJECT it is given in its
# environment; for example a GM playprobe saying a line to an NPC whose test quest does that. Channel lines and the
# probes' mail go client -> UCS and never through world: only this exercises the hold end to end. Unset: the part
# says so in a NOTE; the hold's wiring is then covered by the unit tests (HsUcsRelayTest Link*) and the log lines).
# No password is printed.
set -uo pipefail
# a probe that saw its link go DOWN exits, and a later `send` to its FIFO would kill the script with SIGPIPE before
# the summary checks (which FAIL on downs>0) run: ignore it, `send` reports the write error instead
trap '' PIPE

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-d5-4b}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
PROBE=${PROBE:-/server/bin/hs-ucs-probe}
CHAR_A=${CHAR_A:-Wloadaa}
CHAR_B=${CHAR_B:-Wloadab}
CHANNEL=${CHANNEL:-hsw59}
LOGS=${LOGS:-/tmp/w5_9}
run=$(date +%s)
mkdir -p "$LOGS"
work=$(mktemp -d)

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
note() { echo "NOTE: $*"; }
die() { echo "w5_9_chat: $*" >&2; exit 1; }
command -v jq >/dev/null || die "needs jq"
ms() { date +%s%3N; }

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
dbq() {
	docker exec "$DB_CONTAINER" sh -c 'mariadb -N -B -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" -e "$1"' sh "$1"
}
token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		[ -n "$owner" ] || owner=$(dbq "SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1" 2>/dev/null)
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name w5-9-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }
handover() { if [ -n "${HANDOVER:-}" ]; then sh -c "$HANDOVER"; else hsctl world handover; fi; }

cfg() { jq -r "$1" "$TS/runtime/eqemu_config.json"; }
short_name() { cfg '.server.world.shortname'; }
leader() { dbq "SELECT pid FROM hs_holders WHERE kind = 1 AND role = 1 ORDER BY heartbeat_at DESC LIMIT 1"; }
epoch() { dbq "SELECT value FROM hs_counters WHERE name = 'world_epoch'"; }
world_log() { in_c "cat /server/logs/world_$1.log 2>/dev/null"; }
ucs_log() { in_c "cat /server/logs/ucs_$1.log 2>/dev/null"; }
count() { grep -c -- "$2" <<< "$1"; }

# ---- the two characters: karma for the run, this run's mail key ----
restore_sql=
cleanup() {
	exec 3>&- 4>&- 2>/dev/null
	if [ -n "$restore_sql" ]; then
		dbq "$restore_sql" && echo "NOTE: the test accounts' karma put back; test mail deleted"
	fi
	cp "$work"/*.log "$LOGS"/ 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT

char_row() { dbq "SELECT id, account_id FROM character_data WHERE name = '$1' AND deleted_at IS NULL"; }
prepared=
prepare() {
	[ -n "$prepared" ] && return 0
	local a b ka kb
	a=$(char_row "$CHAR_A") b=$(char_row "$CHAR_B")
	[ -n "$a" ] && [ -n "$b" ] || die "characters $CHAR_A and $CHAR_B must exist (utils/world_ha/load_setup.sh, or set CHAR_A/CHAR_B)"
	A_ID=$(cut -f1 <<< "$a") A_ACC=$(cut -f2 <<< "$a") B_ID=$(cut -f1 <<< "$b") B_ACC=$(cut -f2 <<< "$b")
	ka=$(dbq "SELECT karma FROM account WHERE id = $A_ACC") kb=$(dbq "SELECT karma FROM account WHERE id = $B_ACC")
	restore_sql="UPDATE account SET karma = $ka WHERE id = $A_ACC; UPDATE account SET karma = $kb WHERE id = $B_ACC;
		DELETE FROM mail WHERE charid = $B_ID AND subject LIKE 'w59-%';"
	dbq "UPDATE account SET karma = 100 WHERE id IN ($A_ACC, $B_ACC)" || die "cannot set karma"
	KEY_A=$(printf '%08X' $((RANDOM * 32768 + RANDOM))) KEY_B=$(printf '%08X' $((RANDOM * 32768 + RANDOM)))
	SHORT=$(short_name)
	[ -n "$SHORT" ] && [ "$SHORT" != null ] || die "no server.world.shortname in $TS/runtime/eqemu_config.json"
	prepared=1
}
# set the keys UCS checks: with Chat:EnableMailKeyIPVerification the address UCS sees (127.0.0.1) comes first
set_keys() { # ip|plain
	local pa=$KEY_A pb=$KEY_B
	if [ "$1" = ip ]; then
		pa=$(docker exec "$C" "$PROBE" --db-key 127.0.0.1 "$KEY_A") pb=$(docker exec "$C" "$PROBE" --db-key 127.0.0.1 "$KEY_B")
	fi
	dbq "UPDATE character_data SET mailkey = '$pa' WHERE id = $A_ID; UPDATE character_data SET mailkey = '$pb' WHERE id = $B_ID"
}

# a probe whose commands come from a FIFO on fd $3 (3 or 4); its output in $work/<name>.log
start_probe() { # name char key fd
	local f=$work/$1.in
	rm -f "$f"; mkfifo "$f"
	docker exec -i "$C" "$PROBE" --short "$SHORT" --char "$2" --key "$3" --linger-ms 1500 < "$f" > "$work/$1.log" 2>&1 &
	eval "exec $4>\"$f\""
}
send() { # fd line
	{ echo "$2" >&"$1"; } 2>/dev/null || note "the probe on fd $1 is gone (see its DOWN line); not sent: $2"
}
logged_in() { grep -q ' LOGIN ok' "$work/$1.log" 2>/dev/null; }
wait_login() { # name -> 0 when logged in within 10 s
	for _ in $(seq 1 100); do
		logged_in "$1" && return 0
		grep -q ' DOWN\| LOGIN refused' "$work/$1.log" 2>/dev/null && return 1
		sleep 0.1
	done
	return 1
}
# both probes in: the key with the address first; if UCS refuses it, the plain key (the rule off)
login_pair() { # tag
	local mode
	for mode in ip plain; do
		set_keys "$mode" || die "cannot set the mail keys"
		start_probe "a$1" "$CHAR_A" "$KEY_A" 3
		start_probe "b$1" "$CHAR_B" "$KEY_B" 4
		if wait_login "a$1" && wait_login "b$1"; then
			note "chat login with the $mode key"
			return 0
		fi
		exec 3>&- 4>&-
		wait
	done
	fail "the probes could not log in to UCS (see $LOGS/a$1.log, b$1.log; UCS log: Chat Key ... does not match?)"
	return 1
}
end_pair() { exec 3>&- 4>&-; wait; }
summary() { sed -n 's/^SUMMARY //p' "$work/$1.log"; }

part_config() {
	say "config: UCS under hs-node, its address the control address"
	local state pid host addr w u
	state=$(proc_field ucs state) pid=$(proc_field ucs pid)
	[ "$state" = running ] && [ "$pid" != 0 ] && pass "hs-node's ucs entry runs (pid $pid)" || fail "hs-node's ucs entry: state $state pid $pid"
	host=$(cfg '.server.ucs.host') addr=$(cfg '.server.world.address')
	[ -n "$host" ] && [ "$host" = "$addr" ] && pass "server.ucs.host $host is the control address (server.world.address)" ||
		fail "server.ucs.host [$host] is not server.world.address [$addr]: zones hand out server.ucs.host as the chat server"
	w=$(leader)
	[ -n "$w" ] && [ "$(count "$(world_log "$w")" 'New UCS Server connection')" -ge 1 ] && pass "the leader world (pid $w) has the UCS link" ||
		fail "the leader world (pid ${w:-none}) logged no UCS connection"
	u=$(ucs_log "$pid")
	[ "$(count "$u" 'Connected to world')" -ge 1 ] && pass "UCS logged its world link" ||
		note "no 'Connected to world' in ucs_$pid.log (a UCS built before W5-9 does not log it)"
}

part_handover() {
	say "handover: chat across a world handover"
	prepare; token
	local w0 e0 u0 ucs_pid t0 t_leader= t_link= w1 e1 lines got m
	w0=$(leader) e0=$(epoch) ucs_pid=$(proc_field ucs pid)
	[ -n "$w0" ] || { fail "no leader world row"; return; }
	u0=$(count "$(ucs_log "$ucs_pid")" 'Connected to world')
	login_pair h || return
	local zone_ucs_rc=
	send 3 "join $CHANNEL"; send 4 "join $CHANNEL"; sleep 1
	send 3 "say $CHANNEL w59-$run-1 before"; sleep 1
	t0=$(ms)
	note "leader world pid $w0, world_epoch $e0; handover at $(date +%T.%3N)"
	handover > "$work/handover.out" 2>&1 &
	local hpid=$!
	sleep 0.3; send 3 "say $CHANNEL w59-$run-2 during"
	send 3 "mail $CHAR_B w59-$run|sent through UCS during the handover"
	if [ -n "${ZONE_UCS:-}" ]; then
		W59_TO=$CHAR_B W59_SUBJECT=w59-$run-q sh -c "$ZONE_UCS" > "$work/zone_ucs.out" 2>&1
		zone_ucs_rc=$?
	fi
	sleep 1; send 3 "say $CHANNEL w59-$run-3 during"
	for _ in $(seq 1 300); do # 30 s
		w1=$(leader)
		if [ -z "$t_leader" ] && [ -n "$w1" ] && [ "$w1" != "$w0" ]; then t_leader=$(ms); fi
		if [ -n "$t_leader" ] && [ "$(count "$(world_log "$w1")" 'New UCS Server connection')" -ge 1 ]; then t_link=$(ms); break; fi
		sleep 0.1
	done
	wait "$hpid"; local hrc=$?
	sed 's/^/  handover: /' "$work/handover.out"
	[ "$hrc" = 0 ] || fail "the handover command exited $hrc (D5-5's hsctl world handover; a standby must be ready)"
	send 3 "say $CHANNEL w59-$run-4 after"; sleep 2
	end_pair
	e1=$(epoch)
	[ -n "$t_leader" ] && pass "new leader pid $w1 $((t_leader - t0)) ms after the handover call" || fail "no new leader within 30 s (still pid $(leader))"
	[ "$e1" = $((e0 + 1)) ] && pass "world_epoch $e0 -> $e1" || fail "world_epoch $e0 -> $e1 (one higher expected)"
	if [ -n "$t_link" ]; then
		local d=$((t_link - t0))
		[ "$d" -le 15000 ] && pass "UCS on the new world $d ms after the handover call (target 5000)" || fail "UCS on the new world only after $d ms"
	else
		fail "the new world (pid ${w1:-?}) logged no UCS connection within 30 s"
	fi
	[ "$(count "$(ucs_log "$ucs_pid")" 'Connected to world')" -gt "$u0" ] && pass "UCS (same pid $ucs_pid) reconnected to world" ||
		note "UCS logged no new 'Connected to world' (a UCS built before W5-9 does not log it)"
	[ "$(proc_field ucs pid)" = "$ucs_pid" ] && pass "UCS was not restarted (pid $ucs_pid)" || fail "UCS pid changed: $ucs_pid -> $(proc_field ucs pid)"
	# UCS names the channel capitalized (Hsw59): match without case (wave 14 live run)
	lines=0
	for n in 1 2 3 4; do
		if grep -qi "RECV channel=$CHANNEL from=$SHORT.$CHAR_A text=w59-$run-$n " "$work/bh.log"; then lines=$((lines + 1)); fi
	done
	[ "$lines" = 4 ] && pass "B got all 4 channel lines (before, 2 during, after)" || fail "B got $lines of 4 channel lines ($LOGS/bh.log)"
	for p in ah bh; do
		got=$(summary "$p")
		grep -q 'logins=1 downs=0' <<< "$got" && pass "probe $p: one login, the chat link never went down ($got)" || fail "probe $p: $got"
	done
	m=$(dbq "SELECT COUNT(*) FROM mail WHERE charid = $B_ID AND subject = 'w59-$run'")
	[ "$m" = 1 ] && pass "A's mail to B through UCS during the handover was stored" || fail "A's mail to B: $m rows"
	local wl1; wl1=$(world_log "$w1")
	got=$(grep -o 'UCS link up .*held for it' <<< "$wl1" | tail -1)
	[ -n "$got" ] && pass "the new world held for UCS from listen and released on its link: $got" ||
		fail "the new world logged no 'UCS link up ... held for it' (no hold opened at listen, it ran out, or a world before W5-9)"
	got=$(grep -o 'Dropped \[[0-9]*\] message(s) for UCS.*' <<< "$wl1" | tail -1)
	[ -z "$got" ] && pass "the new world dropped nothing meant for UCS" || fail "the new world: $got"
	if [ -n "${ZONE_UCS:-}" ]; then
		sed 's/^/  zone_ucs: /' "$work/zone_ucs.out"
		[ "$zone_ucs_rc" = 0 ] || fail "ZONE_UCS exited $zone_ucs_rc"
		m=$(dbq "SELECT COUNT(*) FROM mail WHERE charid = $B_ID AND subject = 'w59-$run-q'")
		[ "$m" = 1 ] && pass "the zone's mail (through world) during the handover was stored" || fail "the zone's mail w59-$run-q: $m rows"
	else
		note "ZONE_UCS unset: no world-routed message was sent during the handover (the hold's delivery is unit-tested)"
	fi
	got=$(in_c "find /server/logs/zone -name '*.log' -newermt @$((t0 / 1000 - 1)) -print0 2>/dev/null | xargs -0 -r grep -h 'UCS Server is now' | tail -3")
	[ -n "$got" ] && note "zones: $(tr '\n' ' ' <<< "$got")"
}

part_restart() {
	say "restart: UCS restarted in place"
	prepare; token
	local w old t0 t_up= t_ok= new u got
	w=$(leader) old=$(proc_field ucs pid)
	login_pair r || return
	send 3 "join $CHANNEL"; send 4 "join $CHANNEL"; sleep 1
	local before held0
	before=$(count "$(world_log "$w")" 'New UCS Server connection')
	held0=$(count "$(world_log "$w")" 'held for it')
	t0=$(ms)
	hsctl proc restart ucs > "$work/restart.out" 2>&1 || fail "hsctl proc restart ucs: $(cat "$work/restart.out")"
	for _ in $(seq 1 300); do
		new=$(proc_field ucs pid)
		if [ -n "$new" ] && [ "$new" != 0 ] && [ "$new" != "$old" ] &&
			[ "$(count "$(world_log "$w")" 'New UCS Server connection')" -gt "$before" ]; then t_up=$(ms); break; fi
		sleep 0.1
	done
	end_pair
	for p in ar br; do
		grep -q ' DOWN' "$work/$p.log" && pass "probe $p's chat link went down with UCS (as every client's does)" ||
			note "probe $p's link did not report DOWN (its keepalive may not have noticed yet)"
	done
	[ -n "$t_up" ] && pass "UCS back (pid $new) and on world $((t_up - t0)) ms after the restart" || { fail "UCS not back on world within 30 s"; return; }
	local wl; wl=$(world_log "$w")
	[ "$(count "$wl" 'held for it')" -gt "$held0" ] &&
		pass "world held for UCS from the lost link: $(grep -o 'UCS link up .*held for it' <<< "$wl" | tail -1)" ||
		fail "world logged no new 'UCS link up ... held for it' after the restart (no hold on the lost link)"
	got=$(grep -o 'Dropped \[[0-9]*\] message(s) for UCS.*' <<< "$wl" | tail -1)
	[ -z "$got" ] && pass "world dropped nothing meant for UCS" || note "world (whole log): $got"
	u=$(ucs_log "$new")
	[ "$(count "$u" 'Connected to world')" -ge 1 ] && pass "the new UCS logged its world link" || note "no 'Connected to world' in ucs_$new.log"
	# a fresh pair: what a client's own retry does (Hailstone: 5 s, then 10, 20, ...)
	login_pair r2 || return
	send 3 "join $CHANNEL"; send 4 "join $CHANNEL"; sleep 1
	send 3 "say $CHANNEL w59-$run-r after the restart"; sleep 2
	t_ok=$(ms)
	end_pair
	if grep -qi "RECV channel=$CHANNEL from=$SHORT.$CHAR_A text=w59-$run-r " "$work/br2.log"; then
		[ $((t_ok - t0)) -le 15000 ] && pass "chat back: a fresh pair logs in and passes a channel line $((t_ok - t0)) ms after the restart" ||
			fail "chat back only $((t_ok - t0)) ms after the restart"
	else
		fail "the fresh pair passed no channel line ($LOGS/br2.log)"
	fi
}

part_manual() {
	cat <<'EOF'
== manual (in game, Hailstone client on the test server; world-ha.md 15 "chat channels after a reconnect")
 1. Log in a character. In the chat window: /join hsw59man ; also put hsw59auto in the auto-join list
    (ChatManager / ChannelAutoJoin in the character's UI ini; camp and log in again to use it).
 2. /tell yourself or a second character, and type in both channels: everything shows.
 3. World handover: utils/world_ha/smoke/w5_9_chat.sh handover (or hsctl world handover). Keep typing in hsw59man.
    Expected: nothing to see: no "chat server" message, both channels keep working (UCS's link to the client is not
    touched; the zone sends OP_SetChatServer again, which a connected Hailstone should ignore). REQUIRED record (the
    probes cannot check this): the client log has NO "chat server: connecting to" line after the handover time. A
    line there means every player's chat reconnects on each handover: record it as a failure in world-ha.md 15.
 4. UCS restart: hsctl proc restart ucs. Expected within 5-15 s: the client reconnects by itself (log line "chat
    server: connecting to ..."), "Autojoining channels..." and hsw59auto is joined again; /tell works.
    hsw59man (joined by hand) is NOT joined again: UCS keeps no channel membership across its restart, and the
    client re-joins only its auto-join list (as the original client). Record what you saw in world-ha.md 15.
EOF
}

parts=${*:-config handover restart}
for p in $parts; do
	case "$p" in
		config) part_config ;;
		handover) part_handover ;;
		restart) part_restart ;;
		manual) part_manual ;;
		*) sed -n '2,44p' "$0"; exit 2 ;;
	esac
done
echo "== $failures failure(s); probe output in $LOGS"
[ "$failures" = 0 ]
