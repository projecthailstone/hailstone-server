#!/usr/bin/env bash
# Strict DB timeouts on a running zone, slice DBT live check (docs/server/zone-state.md 16.17; step5-plan.md
# section 4, owner answer 2026-12-15 after wave 10): at Hailstorm:UnitMode 2 a zone cut from the DB stops within about
# 3-4 s (S5-13b's "the renewer could not renew it on the DB in this lapse"), not the 35 s wave 10 measured. Run on
# the Docker host of the test server with world and zones built from a branch with DBT; no process for ZONE:PORT.
#
#   SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' utils/zone_state/smoke/dbt_db_cut.sh
#
#   SQL             runs SQL on its stdin against the player DB (rule_values, hs_zone_owner). Never printed
#   ZONE            the zone under test (default qeynos2)
#   PORT            the UDP port of the zone process started by hand (default 7099)
#   ZONE_BIN        the zone binary in the container (default /server/bin/zone, run from /server)
#   HSC_CONTAINER   the server container (default hailstorm-server): the zone runs in it, the cut is in its network
#                   namespace
#   DB_PORT         the DB's TCP port as the zone connects to it (default 3306)
#   HELPER_IMAGE    the helper's image (default ubuntu:24.04); iptables and iproute2 are installed in it when missing
#                   (apt, before the cut)
#   CUT_LIMIT       seconds from the cut to the zone's "lost its ownership" line that pass (default 5; the design's
#                   3 s plus a tick and the renewer's round); the process's end is reported as INFO
#   FINAL_UNIT_MODE Hailstorm:UnitMode at the end, also after a failure or Ctrl-C (default 0)
#   DBT_LOGS        where the zone output is copied (default /tmp/dbt_db_cut)
#
# The cut: a helper container (hs-dbt-cut, NET_ADMIN, sharing the server container's network and PID namespaces)
# drops the zone process's own DB connections by source port and every new connection to DB_PORT from the namespace.
# World's existing connections are not touched (a world reconnect during the cut would be dropped: the cut lasts
# seconds). The rules are deleted and the helper removed at the end, also after a failure or Ctrl-C.
#
# Steps (PASS/FAIL per check, exit 1 if any failed):
#   1. Hailstorm:UnitMode 2; the process boots ZONE, takes it, and logs "Zone connection options for
#      Hailstorm:UnitMode [2], zone running: connect [2] s, read and write [3] s, down hold [2000] ms" (SyncPhase)
#   2. 10 s idle: still running, no "is down" line
#   3. the cut; the zone logs "lost its ownership" within CUT_LIMIT s (polled), the process ends (its time is INFO);
#      the zone logged "lost its ownership" with "the renewer could not
#      renew it on the DB in this lapse"; INFO: the "[db] ... is down" lines and the watchdog's "zone.stuck" (none
#      expected: no tick lasts 10 s)
#   4. the rules and the helper go; UnitMode back to FINAL_UNIT_MODE
set -u
[ -n "${SQL:-}" ] || { sed -n '6,24p' "$0"; exit 2; }
container=${HSC_CONTAINER:-hailstorm-server}
zone=${ZONE:-qeynos2}
port=${PORT:-7099}
zone_bin=${ZONE_BIN:-/server/bin/zone}
db_port=${DB_PORT:-3306}
image=${HELPER_IMAGE:-ubuntu:24.04}
limit=${CUT_LIMIT:-5}
final_mode=${FINAL_UNIT_MODE:-0}
logs=${DBT_LOGS:-/tmp/dbt_db_cut}
helper=hs-dbt-cut
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B"; }
mkdir -p "$logs"
[[ $zone =~ ^[a-z0-9_]+$ ]] || { echo "ZONE must be a short name"; exit 2; }
[[ $db_port =~ ^[0-9]+$ ]] || { echo "DB_PORT must be a number"; exit 2; }

pid_of() { docker exec "$container" pgrep -f "^$zone_bin $zone:$port\$" | head -1; }
out_of() { docker exec "$container" sh -c "cat /tmp/dbt_$1.out 2>/dev/null"; }
grep_out() { out_of "$1" | tr -d '[]' | grep -q -- "$2"; }
wait_for() { # wait_for SECONDS CMD...
	local n=0 lim=$1
	shift
	while ! "$@"; do
		[ "$n" -ge "$lim" ] && return 1
		sleep 1
		n=$((n + 1))
	done
}
set_rule() { # set_rule NAME VALUE: every rule set; a row is made where none is
	sql "UPDATE rule_values SET rule_value = '$2' WHERE rule_name = '$1'" || return 1
	sql "INSERT INTO rule_values (ruleset_id, rule_name, rule_value, notes) SELECT rs.ruleset_id, '$1', '$2',
		'dbt smoke' FROM rule_sets rs WHERE NOT EXISTS (SELECT 1 FROM rule_values v WHERE v.ruleset_id =
		rs.ruleset_id AND v.rule_name = '$1')" || return 1
	[ "$(sql "SELECT COUNT(*) FROM rule_values WHERE rule_name = '$1' AND rule_value <> '$2'")" = 0 ]
}
in_helper() { docker exec "$helper" sh -c "$1"; }
stop_zone() {
	local pid
	pid=$(pid_of)
	[ -n "$pid" ] || return 0
	docker exec "$container" kill -TERM "$pid"
	wait_for 30 sh -c "! docker exec $container kill -0 $pid 2>/dev/null" || docker exec "$container" kill -KILL "$pid"
}
rules_file=/tmp/dbt_cut_rules # in the helper: one iptables rule spec per line, deleted at the end
uncut() {
	docker ps -q -f "name=^$helper\$" | grep -q . || return 0
	in_helper "[ -f $rules_file ] && while read -r r; do iptables -D OUTPUT \$r; done <$rules_file; rm -f $rules_file" &&
		echo "the cut's iptables rules are deleted" || echo "!! delete the cut's rules by hand: iptables -S OUTPUT in $container's namespace"
	docker rm -f "$helper" >/dev/null && echo "helper $helper removed"
}
cleanup() {
	uncut
	stop_zone
	docker exec "$container" sh -c "cat /tmp/dbt_cut.out 2>/dev/null" >"$logs/cut.out"
	set_rule Hailstorm:UnitMode "$final_mode" && echo "Hailstorm:UnitMode is back to $final_mode" ||
		echo "!! set Hailstorm:UnitMode back to $final_mode by hand (rule_values)"
	echo "== zone output copied to $logs"
}
trap cleanup EXIT

[ -z "$(pid_of)" ] || { failed "a process for $zone:$port already runs"; exit 1; }
docker rm -f "$helper" >/dev/null 2>&1

# the helper first (its apt needs the network the cut takes away)
docker run -d --name "$helper" --net "container:$container" --pid "container:$container" --cap-add NET_ADMIN \
	"$image" sleep 3600 >/dev/null || { failed "could not start the helper ($image)"; exit 1; }
if ! in_helper 'command -v iptables >/dev/null && command -v ss >/dev/null'; then
	info "installing iptables and iproute2 in the helper"
	in_helper 'apt-get update -qq >/dev/null && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq iptables iproute2 >/dev/null' ||
		{ failed "could not install iptables in the helper"; exit 1; }
fi
in_helper 'iptables -S OUTPUT >/dev/null' && pass "the helper can change $container's iptables" ||
	{ failed "iptables does not work in the helper (NET_ADMIN?)"; exit 1; }

set_rule Hailstorm:UnitMode 2 && pass "Hailstorm:UnitMode 2 set" || { failed "could not set Hailstorm:UnitMode 2"; exit 1; }

# --- 1. boot at UnitMode 2: the strict options once the zone runs
tag=cut
docker exec "$container" rm -f "/tmp/dbt_$tag.out"
docker exec -d "$container" sh -c "cd /server && exec $zone_bin $zone:$port >/tmp/dbt_$tag.out 2>&1"
wait_for 90 grep_out "$tag" "ZoneOwner: took zone $zone" && pass "the process took $zone" ||
	{ failed "no 'ZoneOwner: took zone [$zone]' within 90 s"; exit 1; }
if wait_for 30 grep_out "$tag" "Zone connection options for Hailstorm:UnitMode 2, zone running: connect 2 s, read and write 3 s, down hold 2000 ms"; then
	pass "the running zone took the strict options"
else
	failed "no strict options line after the boot"
	out_of "$tag" | grep "Zone connection options" | sed 's/^/  /'
fi
grep_out "$tag" "Host connections: strict DB timeouts" && pass "the host connections took the strict options" ||
	failed "no 'Host connections: strict DB timeouts' line"

# --- 2. idle, connected
sleep 10
pid=$(pid_of)
[ -n "$pid" ] && pass "the process runs (pid $pid) 10 s after its boot" || { failed "the process ended"; exit 1; }
! grep_out "$tag" "is down:" && pass "no DB connection went down before the cut" || failed "a DB connection went down before the cut"

# --- 3. the cut
# the process's sockets, matched by inode against /proc/net/tcp in the server container (the process's own user reads
# its fds there; the helper's `ss -p` sees no other container's process fds without CAP_SYS_PTRACE)
hexport=$(printf '%04X' "$db_port")
sports=$(docker exec "$container" sh -c "
	for i in \$(ls -l /proc/$pid/fd 2>/dev/null | sed -n 's/.*socket:\\[\\([0-9]*\\)\\].*/\\1/p'); do
		awk -v i=\$i '\$10 == i && \$3 ~ /:$hexport\$/ && \$4 == \"01\" { split(\$2, a, \":\"); print a[2] }' /proc/net/tcp /proc/net/tcp6
	done" | while read -r h; do printf '%d\n' "0x$h"; done | sort -u)
n=$(printf '%s\n' "$sports" | grep -c .)
[ "$n" -ge 2 ] && pass "the process holds $n DB connections (source ports $(echo $sports))" ||
	failed "only $n DB connections of pid $pid found (expected the zone's, the host's and the renewer's)"
{
	echo "-p tcp --dport $db_port -m conntrack --ctstate NEW -j DROP"
	for p in $sports; do echo "-p tcp --dport $db_port --sport $p -j DROP"; done
} | docker exec -i "$helper" sh -c "cat >$rules_file"
t0=$(date +%s.%N)
in_helper "while read -r r; do iptables -I OUTPUT \$r || exit 1; done <$rules_file" && info "cut at $(date -d @"${t0%.*}" +%T)" ||
	{ failed "could not add the cut's rules"; exit 1; }
# the zone's own stop (its "lost its ownership" line) is what the limit times; the process's end comes after its
# teardown (the renewer's in-flight statement and its holder row on their own connection), reported as INFO
t_stop=""
t_exit=""
for _ in $(seq 1 $((limit * 5 + 150))); do # every 0.2 s or so, up to CUT_LIMIT + 30 s
	if [ -z "$t_stop" ] && grep_out "$tag" "lost its ownership"; then
		t_stop=$(date +%s.%N)
	fi
	if ! docker exec "$container" kill -0 "$pid" 2>/dev/null; then
		t_exit=$(date +%s.%N)
		[ -n "$t_stop" ] || ! grep_out "$tag" "lost its ownership" || t_stop=$t_exit
		break
	fi
	sleep 0.2
done
uncut
secs() { awk -v a="$t0" -v b="$1" 'BEGIN { printf "%.1f", b - a }'; }
if [ -n "$t_stop" ]; then
	took=$(secs "$t_stop")
	if awk -v t="$took" -v l="$limit" 'BEGIN { exit !(t <= l) }'; then
		pass "the zone stopped itself $took s after the cut (seen in its log; limit $limit s; wave 10 without DBT: about 35 s)"
	else
		failed "the zone stopped itself $took s after the cut, over $limit s"
	fi
else
	failed "the zone logged no 'lost its ownership' within $((limit + 30)) s of the cut"
fi
if [ -n "$t_exit" ]; then
	info "the process ended $(secs "$t_exit") s after the cut (its teardown included)"
else
	failed "the process still runs $((limit + 30)) s after the cut"
fi
if grep_out "$tag" "lost its ownership" && grep_out "$tag" "the renewer could not renew it on the DB in this lapse"; then
	pass "the zone stopped itself: the renewer could not renew it on the DB in this lapse"
	out_of "$tag" | grep "lost its ownership" | tail -1 | sed 's/^/  /'
else
	failed "no 'lost its ownership ... the renewer could not renew it on the DB in this lapse'"
fi
info "DB connections that went down: $(out_of "$tag" | grep -c 'is down:')"
out_of "$tag" | grep 'is down:' | head -3 | sed 's/^/  /'
grep_out "$tag" "zone.stuck" && info "the watchdog reported zone.stuck (a tick of 10 s or more: not expected)" ||
	info "no zone.stuck report"
docker exec "$container" sh -c "cat /tmp/dbt_$tag.out" >"$logs/$tag.out"
exit $fail
