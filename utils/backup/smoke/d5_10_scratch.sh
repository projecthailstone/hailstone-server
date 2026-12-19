#!/bin/bash
# Slice D5-10 on a scratch stack of its own (not the test server, not its database): a MariaDB 11.8 with db-main's
# settings (utils/db/db-main.cnf: binary log, GTIDs, sync_binlog), a writer that commits a row every 200 ms, an
# ssh server standing in for the LAN machine, and the backup container with a folder standing in for the second SSD.
#
#   d5_10_scratch.sh up [work]     starts it all (work: default ~/hs-d5-10-scratch: ssd/, lan/, install/)
#   d5_10_scratch.sh check [work]  the checks below; PASS/FAIL lines, exit 0 when all pass
#   d5_10_scratch.sh down [work]   removes the containers, the network and the DB volume (the folders stay)
#
# check: the stream runs and its heartbeat is fresh; the archive's GTIDs are continuous (check_gtids.sh); a dump
# exists with a GTID position and its files pass zstd -t and SHA256SUMS; the restic repository on the LAN machine
# (sftp over ssh) lists snapshots; a requested dump (as POST backups/run inserts it) is claimed and finished; an rsync
# copy to a local folder (/lan/mirror) works.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/../.." && pwd)
cmd=${1:-}
work=${2:-$HOME/hs-d5-10-scratch}
NET=hsb-scratch
DB=hsb-scratch-db
LAN=hsb-scratch-lan
LOAD=hsb-scratch-load
BK=hsb-scratch-backup

root_sql() { docker exec -i "$DB" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'; }
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "PASS $*"; }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }

# hs_backup_runs as custom migration 27 makes it (common/database/database_update_manifest_custom.h)
runs_sql() {
	sed -n '/\.description = "2026_12_14_hs_backup_runs"/,/^)",/p' "$repo/common/database/database_update_manifest_custom.h" |
		sed -n '/^CREATE TABLE/,/^) ENGINE/p'
}

up() {
	mkdir -p "$work/ssd" "$work/lan" "$work/install"
	docker network inspect "$NET" >/dev/null 2>&1 || docker network create "$NET" >/dev/null
	if ! docker inspect "$DB" >/dev/null 2>&1; then
		docker run -d --name "$DB" --network "$NET" -e MARIADB_ROOT_PASSWORD="$(head -c 24 /dev/urandom | base64 | tr -dc A-Za-z0-9)" \
			-v hsb-scratch-binlog:/var/lib/mysql-binlog -v "$repo/utils/db/db-main.cnf:/etc/mysql/conf.d/90-hailstorm-db-main.cnf:ro" \
			--entrypoint sh mariadb:11.8 -c 'chown mysql:mysql /var/lib/mysql-binlog && exec docker-entrypoint.sh mariadbd' >/dev/null
		for _ in $(seq 60); do
			echo 'SELECT 1' | root_sql >/dev/null 2>&1 && break
			sleep 2
		done
		{
			echo "CREATE DATABASE IF NOT EXISTS peq; CREATE DATABASE IF NOT EXISTS peq_logs; CREATE DATABASE IF NOT EXISTS peq_runtime;"
			echo "USE peq;"
			runs_sql
			echo "CREATE TABLE IF NOT EXISTS peq.character_data (id int unsigned NOT NULL AUTO_INCREMENT PRIMARY KEY, name varchar(64), at datetime(3)) ENGINE=InnoDB;"
			echo "CREATE TABLE IF NOT EXISTS peq_logs.hs_audit_log (id bigint unsigned NOT NULL AUTO_INCREMENT PRIMARY KEY, action varchar(64), at datetime(3)) ENGINE=InnoDB;"
			echo "CREATE TABLE IF NOT EXISTS peq_runtime.spawn2_disabled (id int unsigned NOT NULL AUTO_INCREMENT PRIMARY KEY, at datetime(3)) ENGINE=InnoDB;"
			echo "CREATE USER IF NOT EXISTS 'load'@'%' IDENTIFIED BY 'load'; GRANT INSERT, SELECT, DELETE ON peq.* TO 'load'@'%';"
			echo "GRANT INSERT ON peq_logs.* TO 'load'@'%'; GRANT INSERT ON peq_runtime.* TO 'load'@'%';"
		} | root_sql || { echo "schema setup failed" >&2; exit 1; }
	fi
	# the writer: a commit every 200 ms (a character row; every 10th an audit and a runtime row)
	if ! docker inspect "$LOAD" >/dev/null 2>&1; then
		docker run -d --name "$LOAD" --network "$NET" --restart unless-stopped --entrypoint bash mariadb:11.8 -c '
			i=0
			while true; do
				i=$((i+1))
				q="INSERT INTO peq.character_data (name, at) VALUES (CONCAT(\"c\", $i), NOW(3));"
				[ $((i % 10)) = 0 ] && q="$q INSERT INTO peq_logs.hs_audit_log (action, at) VALUES (\"load\", NOW(3)); INSERT INTO peq_runtime.spawn2_disabled (at) VALUES (NOW(3));"
				[ $((i % 3000)) = 0 ] && q="$q DELETE FROM peq.character_data WHERE at < NOW() - INTERVAL 1 HOUR;"
				mariadb -h '"$DB"' -uload -pload -e "$q" 2>/dev/null || sleep 2
				sleep 0.2
			done' >/dev/null
	fi
	# the LAN machine: sshd with a backup account
	if ! docker image inspect hsb-scratch-lan:1 >/dev/null 2>&1; then
		printf 'FROM mariadb:11.8\nRUN apt-get update && apt-get install -y --no-install-recommends openssh-server rsync && rm -rf /var/lib/apt/lists/* && mkdir -p /run/sshd && useradd -m -s /bin/bash hsb && mkdir -p /srv/backup && chown hsb /srv/backup\nENTRYPOINT []\nCMD ["/usr/sbin/sshd","-D","-e"]\n' |
			docker build -q -t hsb-scratch-lan:1 - >/dev/null
	fi
	docker image inspect hailstorm-backup:11.8 >/dev/null 2>&1 && docker run --rm --entrypoint getent hailstorm-backup:11.8 passwd "$(id -u)" >/dev/null ||
		"$here/hs-backup.sh" build >/dev/null
	"$here/hs-backup.sh" init-volume "$work/ssd" >/dev/null
	"$here/hs-backup.sh" install "$work/install" --backup-dir "$work/ssd" --lan-dir "$work/lan" --network "$NET" \
		--container "$BK" --lan-method restic --lan-target "sftp:hsb@$LAN:/srv/backup/restic" >/dev/null || exit 1
	# a quick schedule for the scratch run: heartbeat 20 s, copies every 2 minutes
	sed -i -e 's/^DB_HOST=.*/DB_HOST='"$DB"'/' -e 's/^STREAM_STATUS_S=.*/STREAM_STATUS_S=20/' -e 's/^LAN_EVERY_S=.*/LAN_EVERY_S=120/' \
		-e 's/^MIN_FREE_MB=.*/MIN_FREE_MB=1024/' "$work/install/backup.conf"
	DB_CONTAINER=$DB "$here/hs-backup.sh" db-user "$work/install" >/dev/null || exit 1
	"$here/hs-backup.sh" restic-key "$work/install" >/dev/null
	k=$work/install/secrets/id_lan
	[ -f "$k" ] || ssh-keygen -q -t ed25519 -N '' -C hsb-scratch -f "$k"
	if ! docker inspect "$LAN" >/dev/null 2>&1; then
		docker run -d --name "$LAN" --network "$NET" hsb-scratch-lan:1 >/dev/null
		sleep 2
	fi
	docker exec -i "$LAN" sh -c 'mkdir -p ~hsb/.ssh && cat > ~hsb/.ssh/authorized_keys && chown -R hsb ~hsb/.ssh && chmod 600 ~hsb/.ssh/authorized_keys' <"$k.pub"
	docker run --rm --network "$NET" --entrypoint ssh-keyscan hailstorm-backup:11.8 "$LAN" 2>/dev/null >"$work/install/secrets/known_hosts"
	chmod 600 "$work/install/secrets/known_hosts" "$k"
	"$here/hs-backup.sh" up "$work/install" >/dev/null 2>&1 || { echo "backup container did not start" >&2; exit 1; }
	echo "up: work $work; logs: docker logs -f $BK"
}

check() {
	local c=$BK st
	st=$(docker exec "$c" binlog_stream.sh status 2>/dev/null)
	[ -n "$st" ] && [ "$(jq -r .server_ok <<<"$st")" = true ] && ok "stream position: $st" || bad "stream status [$st]"
	local lag
	lag=$(jq -r .lag_bytes <<<"$st")
	[ "${lag:--1}" -ge 0 ] && [ "${lag:--1}" -lt 1048576 ] && ok "stream lag $lag bytes" || bad "stream lag [$lag]"
	local row
	row=$(docker exec "$c" bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null; hsb_sql "SELECT id, TIMESTAMPDIFF(SECOND, COALESCE(updated_at, started_at), NOW(3)) FROM hs_backup_runs WHERE kind = '"'stream'"' AND state = '"'running'"'"')
	[ -n "$row" ] && [ "$(cut -f2 <<<"$row")" -le 60 ] && ok "stream run $(cut -f1 <<<"$row") running, heartbeat $(cut -f2 <<<"$row") s ago" ||
		bad "no running stream row with a fresh heartbeat [$row]"
	local g
	g=$(docker exec "$c" check_gtids.sh 2>&1)
	echo "$g" | tail -n 1 | grep -qx PASS && ok "GTIDs continuous: $(echo "$g" | grep '^domain' | tr '\n' ' ')" || bad "GTID check: $g"
	local d
	d=$(find "$work/ssd/dumps" -mindepth 1 -maxdepth 1 -type d ! -name '.tmp-*' | sort | tail -n 1)
	if [ -n "$d" ] && [ -f "$d/MANIFEST.json" ]; then
		local gt
		gt=$(jq -r .gtid "$d/MANIFEST.json")
		[ -n "$gt" ] && ok "dump $(basename "$d") at GTID $gt" || bad "dump $(basename "$d") has no GTID"
		docker exec -w "/backup/dumps/$(basename "$d")" "$c" sh -c 'sha256sum -c --quiet SHA256SUMS && zstd -q -t *.sql.zst' &&
			ok "dump files pass SHA256SUMS and zstd -t" || bad "dump files damaged"
	else
		bad "no dump on the disk"
	fi
	local snaps
	snaps=$(docker exec "$c" ship.sh list 2>&1)
	echo "$snaps" | grep -qE '^[0-9a-f]{8} ' && ok "restic snapshots on the LAN machine: $(echo "$snaps" | grep -cE '^[0-9a-f]{8} ')" || bad "restic list: $snaps"
	# a requested dump, as POST backups/run makes it
	local rid
	rid=$(docker exec "$c" bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null; hsb_sql "INSERT INTO hs_backup_runs (kind, state, pending, requested_by, requested_at) VALUES ('"'dump','requested','dump','scratch'"', NOW(3)); SELECT LAST_INSERT_ID();"' | tail -n 1)
	local state=""
	for _ in $(seq 60); do
		state=$(docker exec "$c" bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null; hsb_sql "SELECT CONCAT(state, '"' '"', IFNULL(ok, '"'-'"')) FROM hs_backup_runs WHERE id = '"$rid"'"')
		[ "$state" = "done 1" ] && break
		sleep 3
	done
	[ "$state" = "done 1" ] && ok "requested dump run $rid claimed and done" || bad "requested dump run $rid: [$state]"
	# rsync to a local folder (the LAN as a mounted share)
	docker exec -e LAN_METHOD=rsync -e LAN_TARGET=/lan/mirror "$c" ship.sh manual >/dev/null 2>&1 &&
		[ -f "$work/lan/mirror/.hs-backup-volume" ] && [ -n "$(ls "$work/lan/mirror/binlog")" ] && ok "rsync copy to /lan/mirror" || bad "rsync copy"
	echo "$pass passed, $fail failed"
	[ "$fail" = 0 ]
}

case "$cmd" in
up) up ;;
check) check ;;
down)
	docker rm -fv "$BK" "$LOAD" "$LAN" "$DB" >/dev/null 2>&1
	docker volume rm hsb-scratch-binlog >/dev/null 2>&1
	docker network rm "$NET" >/dev/null 2>&1
	echo "down (the folders in $work stay; files the container wrote are yours: BACKUP_UID)"
	;;
*)
	sed -n '2,16p' "$0" >&2
	exit 2
	;;
esac
