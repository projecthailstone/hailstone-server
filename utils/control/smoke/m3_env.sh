# Sourced by the slice M3 live checks (feed_via_control.sh, busy.sh, journal_ahead.sh; docs/server/management.md
# slice 3). Run on the Docker host of the test server with world, zones, hs-control and hsctl from the M3 build, and
# hs-control running in the server container (see skeleton.sh) connected to world.
#
#   HSC_CONTAINER  the server container (default hailstorm-server)
#   HSC_OWNER      an hs-control owner account (default probe_owner, the one auth.sh made); the checks mint a 1 h API
#                  token for it with `hs-control admin:token` (audited, cli-local)
#   MARIADB        the client command for the content database, as one string (default: mariadb), for example
#                  MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Never printed.
#   PLAYPROBE      the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR set as for live_smoke.sh
#   M3_LOGS        where the probe logs are copied (default /tmp)
# Needs jq on the host.

container=${HSC_CONTAINER:-hailstorm-server}
owner=${HSC_OWNER:-probe_owner}
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
smoke_dir=$(cd "$(dirname "$0")" && pwd)
feed_smoke=$(cd "$smoke_dir/../../content_feed/smoke" && pwd)
work=$(mktemp -d)
failed=0
probe_pid=

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }

m3_cleanup() {
	[ -n "$probe_pid" ] && kill "$probe_pid" 2>/dev/null
	[ -n "${holder:-}" ] && kill "$holder" 2>/dev/null
	rm -rf "$work"
}
trap m3_cleanup EXIT

command -v jq >/dev/null || { echo "FAIL jq is not installed on this host"; exit 1; }

bridge=$(docker exec "$container" sh -c "hostname -i | awk '{print \$1}'")
token=$(docker exec "$container" /server/bin/hs-control admin:token "$owner" --expires 1h --name m3-smoke 2>/dev/null |
	sed -n 's/^Token: //p')
[ -n "$token" ] || { echo "FAIL no API token for $owner (run auth.sh first, or set HSC_OWNER)"; exit 1; }

# hsctl in the container, as the owner's token
hsctl() { docker exec -i -e HSCTL_TOKEN="$token" "$container" /server/bin/hsctl --url "http://$bridge:3010" "$@"; }

sql() { $mariadb --skip-column-names "$@"; }

# The version world serves now (content.status through hs-control), or "" when it does not answer.
served_version() { hsctl --json status 2>/dev/null | jq -r 'select(.feed.current == true) | .feed.version'; }

# The newest audit row for ACTION in the last 10 minutes, as JSON (or "null").
last_audit() { hsctl --json audit --action "$1" --since 10m --limit 1 2>/dev/null | jq -c '.items[0]'; }

# start_probe NAME QUEST HOST USER PASS CHAR: plays QUEST in the background; its log is $work/NAME.log
start_probe() {
	name=$1 quest=$2
	shift 2
	timeout 420 stdbuf -oL "$probe" "$1" "$2" "$3" --char "$4" --seconds 240 --quest "$quest" >"$work/$name.log" 2>&1 &
	probe_pid=$!
}

# wait_marker NAME REGEX SECONDS: waits for a line of the probe's log; false when the probe ended or time ran out
wait_marker() {
	end=$(($(date +%s) + $3))
	while [ "$(date +%s)" -lt "$end" ]; do
		grep -q -- "$2" "$work/$1.log" 2>/dev/null && return 0
		kill -0 "$probe_pid" 2>/dev/null || { grep -q -- "$2" "$work/$1.log" 2>/dev/null; return $?; }
		sleep 1
	done
	return 1
}

# finish_probe NAME: waits for the probe and reports its summary
finish_probe() {
	rc=0
	wait "$probe_pid" || rc=$?
	probe_pid=
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		fail "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
	fi
	cp "$work/$1.log" "${M3_LOGS:-/tmp}/$1.log" 2>/dev/null || true
}

# play NAME QUEST HOST USER PASS CHAR: start_probe then finish_probe
play() {
	start_probe "$@"
	finish_probe "$1"
}
