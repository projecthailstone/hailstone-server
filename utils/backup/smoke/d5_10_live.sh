#!/bin/bash
# Slice D5-10's live test on the test server (hot-patch-ops.md 15, D5-10 "Live": the stream running for 24 h with no
# gap, GTIDs continuous; a dump made; the LAN copy listed at the target). Run on the Docker host.
#
# Before: D5-9's db-main restart (binary log on: `utils/db/d5_9_db_settings.sh restart`, the owner's window), and this
# slice's world installed with `world database:updates` run (custom migration 27, hs_backup_runs). Without the binary
# log the stream records "cannot start" and dumps carry no GTID; setup says so and stops.
#
#   d5_10_live.sh setup [ssd] [lan]   stand-ins until the SSD and the LAN machine exist: ssd default
#                                     ~/hailstorm-backup-ssd, lan default ~/hailstorm-backup-lan (a folder seen as
#                                     /lan; the LAN copy is restic in /lan/restic). LAN_TARGET=sftp:user@host:/path
#                                     (with LAN_HOST=host for the ssh key) uses a real LAN machine instead.
#                                     Installs into $TS/backup, makes the DB user, the restic key, starts the container
#   d5_10_live.sh check               the checks (PASS/FAIL lines; exit 1 if any failed): stream running, heartbeat
#                                     fresh, lag under 1 MB; the resume check reads the server's head (binlog_stream.sh
#                                     heads); GTIDs continuous over the whole archive; the newest dump has a GTID in
#                                     every file, checksums with a GTID taken consistently, and passes SHA256SUMS and
#                                     zstd -t; no dump or archive row left running by a dead process; the LAN target
#                                     lists a copy; with
#                                     HSCTL_TOKEN (an owner or admin token): hsctl backup status, a requested dump
#                                     through POST backups/run done within 3 minutes, and a second request refused
#                                     (409) while the first waits
#   d5_10_live.sh day                 after 24 h or more: check, plus the stream rows since setup show no gap and no
#                                     restart other than by hand; prints the first and last GTID and the hours covered
#
#   TS (default: the test-server folder beside eqemu), HSCTL_URL (default http://127.0.0.1:3010 inside the server
#   container, hs-control's own address: see live-d5-6a.sh), BIN (hsctl's folder in the server container, default
#   /server/bin).
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/../.." && pwd)
TS=${TS:-$(cd "$repo/../test-server" 2>/dev/null && pwd)}
DIR=$TS/backup
BIN=${BIN:-/server/bin}
C=hailstorm-server
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "PASS $*"; }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
root_sql() { docker exec -i hailstorm-db sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'; }
bk() { docker exec hailstorm-backup "$@"; }
runs_sql() { bk bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null; hsb_sql "$1"' _ "$1"; }

setup() {
	local ssd=${1:-$HOME/hailstorm-backup-ssd} lan=${2:-$HOME/hailstorm-backup-lan}
	[ -d "$TS" ] || { echo "no test-server folder (TS)" >&2; exit 1; }
	if [ "$(echo 'SELECT @@log_bin' | root_sql)" != 1 ]; then
		echo "the binary log is off on hailstorm-db: D5-9's restart first (utils/db/d5_9_db_settings.sh restart $TS)" >&2
		exit 1
	fi
	[ -n "$(echo "SHOW TABLES FROM peq LIKE 'hs_backup_runs'" | root_sql)" ] ||
		{ echo "peq.hs_backup_runs is missing: world database:updates with this slice's world first (custom 27)" >&2; exit 1; }
	"$here/hs-backup.sh" init-volume "$ssd"
	local target=${LAN_TARGET:-/lan/restic}
	"$here/hs-backup.sh" install "$DIR" --backup-dir "$ssd" --lan-dir "$lan" --lan-method restic --lan-target "$target" || exit 1
	"$here/hs-backup.sh" db-user "$DIR" || exit 1
	"$here/hs-backup.sh" restic-key "$DIR"
	if [ -n "${LAN_HOST:-}" ]; then
		"$here/hs-backup.sh" ssh-key "$DIR" "$LAN_HOST"
		echo "put the key above in the LAN account's authorized_keys, then press Enter"
		read -r _
	fi
	"$here/hs-backup.sh" up "$DIR" || exit 1
	date -u +%FT%TZ >"$DIR/.live-since"
	echo "started; give it a minute, then: $0 check"
}

hsctl() { docker exec -e HSCTL_TOKEN="$HSCTL_TOKEN" -e HSCTL_URL="${HSCTL_URL:-}" -w /server "$C" "$BIN/hsctl" "$@"; }

check() {
	local st lag row g d snaps h
	st=$(bk binlog_stream.sh status 2>/dev/null)
	[ "$(jq -r .server_ok <<<"$st" 2>/dev/null)" = true ] && ok "stream position: $st" || bad "stream status [$st]"
	lag=$(jq -r .lag_bytes <<<"$st" 2>/dev/null)
	[ "${lag:--1}" -ge 0 ] 2>/dev/null && [ "$lag" -lt 1048576 ] && ok "stream lag $lag bytes" || bad "stream lag [$lag]"
	row=$(runs_sql "SELECT id, TIMESTAMPDIFF(SECOND, COALESCE(updated_at, started_at), NOW(3)) FROM hs_backup_runs WHERE kind = 'stream' AND state = 'running'")
	[ -n "$row" ] && [ "$(cut -f2 <<<"$row")" -le 180 ] && ok "stream run $(cut -f1 <<<"$row") running, heartbeat $(cut -f2 <<<"$row") s ago" ||
		bad "no running stream row with a fresh heartbeat [$row]"
	h=$(bk binlog_stream.sh heads 2>&1)
	[ $? = 0 ] && ok "resume check reads both heads: $h" || bad "binlog_stream.sh heads: $h (SHOW BINLOG EVENTS: the backup user's BINLOG MONITOR?)"
	g=$(bk check_gtids.sh 2>&1)
	echo "$g" | tail -n 1 | grep -qx PASS && ok "GTIDs continuous: $(echo "$g" | grep -E '^(files|domain)' | tr '\n' ' ')" || bad "GTID check: $g"
	d=$(bk sh -c 'ls -1d /backup/dumps/[0-9]* 2>/dev/null | sort | tail -n 1')
	if [ -n "$d" ]; then
		[ -n "$(bk jq -r '.gtid // empty' "$d/MANIFEST.json")" ] && ok "dump $(basename "$d") at GTID $(bk jq -r .gtid "$d/MANIFEST.json")" ||
			bad "dump $d has no GTID"
		local nogtid
		nogtid=$(bk jq -r '.files | to_entries[] | select((.value.gtid // "") == "") | .key' "$d/MANIFEST.json" 2>&1)
		[ -z "$nogtid" ] && ok "every dump file has its own GTID: $(bk jq -c '.files | map_values(.gtid)' "$d/MANIFEST.json")" ||
			bad "dump files without a GTID: $nogtid"
		local cs
		cs=$(bk jq -c .checksums "$d/MANIFEST.json" 2>&1)
		[ "$(jq -r '(.consistent == true) and ((.gtid // "") != "") and ((.tables // {}) | length > 0) and ((.tables // {}) | all(. != null))' <<<"$cs" 2>/dev/null)" = true ] &&
			ok "checksums: $cs" || bad "checksums: $cs"
		bk sh -c "cd '$d' && sha256sum -c --quiet SHA256SUMS && zstd -q -t *.sql.zst" && ok "dump files pass SHA256SUMS and zstd -t" || bad "dump files"
	else
		bad "no dump yet (the container dumps at its start when the disk has none of the last 24 hours: give it a few minutes; docker logs hailstorm-backup)"
	fi
	local orphans
	orphans=$(runs_sql "SELECT COUNT(*) FROM hs_backup_runs WHERE state = 'running' AND kind IN ('dump', 'archive') AND started_at < NOW() - INTERVAL 1 HOUR")
	[ "$orphans" = 0 ] && ok "no dump or archive row running for over an hour" || bad "$orphans dump/archive row(s) running for over an hour"
	snaps=$(bk ship.sh list 2>&1)
	echo "$snaps" | grep -qE '^[0-9a-f]{8} ' && ok "LAN copy: $(echo "$snaps" | grep -cE '^[0-9a-f]{8} ') restic snapshot(s)" || bad "LAN listing: $snaps"
	if [ -n "${HSCTL_TOKEN:-}" ]; then
		local out id id2 state=""
		out=$(hsctl backup status 2>&1)
		echo "$out" | grep -q '^Binary log stream: running' && ok "hsctl backup status: $(echo "$out" | head -n 1)" || bad "hsctl backup status: $out"
		out=$(hsctl --json backup run dump 2>&1)
		id=$(jq -r .id <<<"$out" 2>/dev/null)
		[ -n "$id" ] && [ "$id" != null ] && ok "POST backups/run dump: run $id" || bad "POST backups/run: $out"
		out=$(hsctl backup run dump 2>&1)
		echo "$out" | grep -qi 'busy\|already' && ok "a second dump request refused while run $id waits" || bad "second request: $out"
		for _ in $(seq 60); do
			state=$(runs_sql "SELECT CONCAT(state, ' ', IFNULL(ok, '-')) FROM hs_backup_runs WHERE id = ${id:-0}")
			[ "$state" = "done 1" ] && break
			sleep 3
		done
		[ "$state" = "done 1" ] && ok "requested dump $id done" || bad "requested dump $id: [$state]"
		out=$(hsctl backup ls --kind dump --limit 3 2>&1)
		echo "$out" | grep -q " $id " && ok "hsctl backup ls lists run $id" || bad "hsctl backup ls: $out"
	else
		echo "skip hsctl checks (set HSCTL_TOKEN to an owner or admin token)"
	fi
}

day() {
	check
	local since gaps restarts hours
	since=$(cat "$DIR/.live-since" 2>/dev/null)
	[ -n "$since" ] || { bad "no $DIR/.live-since (setup was not run by this script)"; return; }
	since=${since/T/ }
	since=${since%Z}
	gaps=$(runs_sql "SELECT COUNT(*) FROM hs_backup_runs WHERE kind = 'stream' AND requested_at >= '$since' AND JSON_VALUE(detail, '\$.error') REGEXP '^(gap|reset)'")
	[ "$gaps" = 0 ] && ok "no gap or reset recorded since $since" || bad "$gaps gap/reset row(s) since $since"
	restarts=$(runs_sql "SELECT COUNT(*) FROM hs_backup_runs WHERE kind = 'stream' AND requested_at >= '$since'")
	echo "stream runs since $since: $restarts (1 = never restarted; each restart resumes the last file, the GTID check covers it)"
	hours=$(runs_sql "SELECT ROUND(TIMESTAMPDIFF(MINUTE, '$since', NOW()) / 60, 1)")
	echo "covered: $hours h"
	awk -v h="$hours" 'BEGIN { exit !(h >= 24) }' && ok "24 h or more ($hours h)" || bad "only $hours h so far"
	echo "$pass passed, $fail failed"
}

case "${1:-}" in
setup) shift; setup "$@" ;;
check) check; echo "$pass passed, $fail failed"; [ "$fail" = 0 ] ;;
day) day; [ "$fail" = 0 ] ;;
*) sed -n '2,28p' "$0" >&2; exit 2 ;;
esac
