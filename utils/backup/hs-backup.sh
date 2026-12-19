#!/bin/bash
# The backup container from the host (docs/server/hot-patch-ops.md 12.3.1, slice D5-10). <dir> is the install
# folder (e.g. test-server/backup): docker-compose.yml, .env, backup.conf, secrets/.
#
#   hs-backup.sh build                               the image hailstorm-backup:11.8 (from this folder)
#   hs-backup.sh init-volume <path>                  makes <path> the backup disk: the marker, binlog/, dumps/,
#                                                    state/. Run it on the mounted SSD (a test folder until then)
#   hs-backup.sh install <dir> --backup-dir <path> [--lan-method none|rsync|restic] [--lan-target T]
#                    [--lan-dir <host path>] [--network N] [--container NAME] [--tz ZONE]
#                                                    writes <dir>: compose file, .env, backup.conf (kept when there),
#                                                    secrets/ (0700). Run again to change a setting
#   hs-backup.sh db-user <dir> [--host-pattern %]    makes the database user hs_backup (as root, in DB_CONTAINER)
#                                                    and writes secrets/db.cnf (0600; an existing password is kept)
#   hs-backup.sh restic-key <dir>                    secrets/restic.pass (random; kept when there)
#   hs-backup.sh ssh-key <dir> <lan host>            secrets/id_lan (ed25519) and known_hosts (ssh-keyscan); prints
#                                                    the public key for the LAN host's authorized_keys
#   hs-backup.sh up|down|restart|logs <dir>
#   hs-backup.sh status <dir>                        the container, the disk, the stream's position, the last runs
#   hs-backup.sh run <dir> dump|archive|restore_test a dump, a LAN copy or a restore test now (in the container)
#   hs-backup.sh restore-test <dir> [--from disk|lan] [--source <host dir>] [--dump NAME] [--to 'YYYY-MM-DD HH:MM:SS']
#                    [--no-live] [--keep <host dir>]
#                                                    the restore test (restore_test.sh, slice D5-11) in a throwaway
#                                                    container of the image (docker run --rm): the backup disk and
#                                                    --source mounted read-only, its scratch server inside it, on the
#                                                    database's network only to read the live server and write the
#                                                    run's row. Prints the result JSON; exit 0 PASS, 1 FAIL.
#                                                    --keep: the restored data folder kept as <host dir>/data when
#                                                    every check passed (the drill, runbook-restore.md)
#   hs-backup.sh check-gtids <dir> [--from FILE]     the archive has no gap (check_gtids.sh)
#   hs-backup.sh list <dir>                          what the LAN target holds
#
#   DB_CONTAINER (default hailstorm-db): the database container db-user runs root's statements in, with its own
#   MARIADB_ROOT_PASSWORD (never printed).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
IMAGE=${IMAGE:-hailstorm-backup:11.8}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}

usage() {
	sed -n '2,36p' "$0" >&2
	exit 2
}

die() {
	echo "hs-backup: $*" >&2
	exit 1
}

need_dir() {
	[ -n "${1:-}" ] && [ -f "$1/docker-compose.yml" ] || die "no install folder [${1:-}] (hs-backup.sh install first)"
}

env_get() { sed -n "s/^$2=//p" "$1/.env" | tail -n 1; }
container() { env_get "$1" BACKUP_CONTAINER; }

compose() {
	local dir=$1
	shift
	(cd "$dir" && docker compose "$@")
}

cmd=${1:-}
[ -n "$cmd" ] || usage
shift

case "$cmd" in
build)
	# the ids the container runs as must exist in the image (ssh needs a passwd entry): the installing user's
	docker build --build-arg BACKUP_UID="${BACKUP_UID:-$(id -u)}" --build-arg BACKUP_GID="${BACKUP_GID:-$(id -g)}" -t "$IMAGE" "$here"
	;;

init-volume)
	p=${1:-}
	[ -n "$p" ] || usage
	mkdir -p "$p/binlog" "$p/dumps" "$p/state"
	if [ ! -f "$p/.hs-backup-volume" ]; then
		printf 'Hailstorm backup disk (hs-backup.sh init-volume, %s). The backup container writes here only while this file exists.\n' \
			"$(date -u +%FT%TZ)" >"$p/.hs-backup-volume"
	fi
	if command -v findmnt >/dev/null && ! findmnt -n --target "$p" -o TARGET | grep -qxF "$(cd "$p" && pwd -P)"; then
		echo "note: $p is not a mount point itself (fine for a test folder; the SSD should be mounted here)"
	fi
	echo "ready: $p ($(df -Ph "$p" | awk 'NR==2 {print $4}') free)"
	;;

install)
	dir=${1:-}
	[ -n "$dir" ] || usage
	shift
	backup_dir="" lan_method="" lan_target="" lan_dir="" network="" cname="" tz=""
	while [ $# -gt 0 ]; do
		case "$1" in
		--backup-dir) backup_dir=$2 ;;
		--lan-method) lan_method=$2 ;;
		--lan-target) lan_target=$2 ;;
		--lan-dir) lan_dir=$2 ;;
		--network) network=$2 ;;
		--container) cname=$2 ;;
		--tz) tz=$2 ;;
		*) usage ;;
		esac
		shift 2
	done
	mkdir -p "$dir/secrets" "$dir/lan-unused"
	chmod 700 "$dir/secrets"
	cp "$here/docker-compose.yml" "$dir/docker-compose.yml"
	[ -f "$dir/backup.conf" ] || cp "$here/backup.conf.example" "$dir/backup.conf"
	# .env: what is given now, else what was there, else the default
	old() { [ -f "$dir/.env" ] && env_get "$dir" "$1" || true; }
	backup_dir=${backup_dir:-$(old BACKUP_HOST_DIR)}
	[ -n "$backup_dir" ] || die "--backup-dir is needed (the backup disk's mount point)"
	backup_dir=$(cd "$backup_dir" 2>/dev/null && pwd -P) || die "--backup-dir: no such folder (mount the disk, then hs-backup.sh init-volume)"
	[ -f "$backup_dir/.hs-backup-volume" ] || die "$backup_dir has no marker: hs-backup.sh init-volume $backup_dir first"
	lan_dir=${lan_dir:-$(old LAN_HOST_DIR)}
	[ -z "$lan_dir" ] || { mkdir -p "$lan_dir" && lan_dir=$(cd "$lan_dir" && pwd -P); }
	cat >"$dir/.env" <<EOF
# hs-backup.sh install, $(date -u +%FT%TZ). No secrets here: they are files in secrets/.
BACKUP_HOST_DIR=$backup_dir
LAN_HOST_DIR=${lan_dir}
BACKUP_UID=${BACKUP_UID:-$(old BACKUP_UID | grep . || id -u)}
BACKUP_GID=${BACKUP_GID:-$(old BACKUP_GID | grep . || id -g)}
BACKUP_TZ=${tz:-$(old BACKUP_TZ | grep . || echo UTC)}
DB_NETWORK=${network:-$(old DB_NETWORK | grep . || echo hailstorm-test_default)}
BACKUP_CONTAINER=${cname:-$(old BACKUP_CONTAINER | grep . || echo hailstorm-backup)}
EOF
	# the LAN settings go into backup.conf
	setconf() {
		if grep -q "^$1=" "$dir/backup.conf"; then
			sed -i "s|^$1=.*|$1=$2|" "$dir/backup.conf"
		else
			echo "$1=$2" >>"$dir/backup.conf"
		fi
	}
	[ -z "$lan_method" ] || setconf LAN_METHOD "$lan_method"
	[ -z "$lan_target" ] || setconf LAN_TARGET "$lan_target"
	# the configuration must load (same parser as the container)
	(HS_BACKUP_CONF=$dir/backup.conf; . "$here/lib.sh"; hsb_load_config >/dev/null) ||
		die "backup.conf does not load: $(HS_BACKUP_CONF=$dir/backup.conf bash -c ". '$here/lib.sh'; hsb_load_config" 2>&1 | tail -n 1)"
	echo "installed in $dir: backup disk $backup_dir${lan_dir:+, LAN folder $lan_dir as /lan}"
	echo "next: hs-backup.sh db-user $dir; restic-key or ssh-key when the LAN copy needs them; hs-backup.sh up $dir"
	;;

db-user)
	dir=${1:-}
	need_dir "$dir"
	shift
	host_pattern=%
	[ "${1:-}" = --host-pattern ] && host_pattern=$2
	case "$host_pattern" in *[!A-Za-z0-9.%_-]*) die "bad host pattern" ;; esac
	# the schemas, from the configuration
	eval "$(HS_BACKUP_CONF=$dir/backup.conf bash -c ". '$here/lib.sh'; hsb_load_config >/dev/null || exit 1
		printf 'P=%s L=%s C=%s R=%s U=%s\n' \"\$PLAYER_SCHEMA\" \"\$LOGS_SCHEMA\" \"\$CONTENT_SCHEMA\" \"\$RUNTIME_SCHEMA\" \"\$RUNS_SCHEMA\"")"
	cnf=$dir/secrets/db.cnf
	pw=""
	[ -f "$cnf" ] && pw=$(sed -n 's/^password *= *//p' "$cnf" | tail -n 1)
	[ -n "$pw" ] || pw=$(head -c 32 /dev/urandom | base64 | tr -dc 'A-Za-z0-9' | head -c 32)
	grants=""
	for s in $(printf '%s\n' "$P" "$L" "$C" "$R" | sed '/^$/d' | sort -u); do
		grants="$grants GRANT SELECT, SHOW VIEW, TRIGGER, EVENT, LOCK TABLES, SHOW CREATE ROUTINE ON \`$s\`.* TO 'hs_backup'@'$host_pattern';"
	done
	# the stream (REPLICATION SLAVE), SHOW BINARY LOGS (BINLOG MONITOR), --master-data's short global read lock
	# (RELOAD); its own runs table (and nothing else) written
	docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names' <<EOF
CREATE USER IF NOT EXISTS 'hs_backup'@'$host_pattern' IDENTIFIED BY '$pw' WITH MAX_USER_CONNECTIONS 10;
ALTER USER 'hs_backup'@'$host_pattern' IDENTIFIED BY '$pw' WITH MAX_USER_CONNECTIONS 10;
GRANT REPLICATION SLAVE, BINLOG MONITOR, RELOAD ON *.* TO 'hs_backup'@'$host_pattern';
$grants
GRANT SELECT, INSERT, UPDATE, DELETE ON \`$U\`.\`hs_backup_runs\` TO 'hs_backup'@'$host_pattern';
EOF
	umask 077
	printf '[client]\nuser=hs_backup\npassword=%s\n' "$pw" >"$cnf.new" && mv "$cnf.new" "$cnf"
	echo "hs_backup@'$host_pattern' ready; credentials in $cnf (0600)"
	echo "note: GRANT on $U.hs_backup_runs works before migration 27 makes the table; the runs are recorded once it exists"
	;;

restic-key)
	dir=${1:-}
	need_dir "$dir"
	f=$dir/secrets/restic.pass
	if [ -s "$f" ]; then
		echo "$f exists: kept"
	else
		umask 077
		head -c 48 /dev/urandom | base64 | tr -dc 'A-Za-z0-9' | head -c 48 >"$f"
		echo "$f written. Keep a copy of it away from this machine: without it the LAN copy cannot be restored"
	fi
	;;

ssh-key)
	dir=${1:-}
	need_dir "$dir"
	host=${2:-}
	[ -n "$host" ] || usage
	case "$host" in *[!A-Za-z0-9.:_-]*) die "bad host name" ;; esac
	k=$dir/secrets/id_lan
	[ -f "$k" ] || ssh-keygen -q -t ed25519 -N '' -C "hailstorm-backup@$(hostname)" -f "$k"
	ssh-keyscan -H "$host" 2>/dev/null >>"$dir/secrets/known_hosts"
	sort -u -o "$dir/secrets/known_hosts" "$dir/secrets/known_hosts"
	chmod 600 "$k" "$dir/secrets/known_hosts"
	echo "Add this line to ~/.ssh/authorized_keys of the backup account on $host (restrict it as the docs show):"
	cat "$k.pub"
	;;

up)
	need_dir "${1:-}"
	uid=$(env_get "$1" BACKUP_UID)
	gid=$(env_get "$1" BACKUP_GID)
	if ! docker image inspect "$IMAGE" >/dev/null 2>&1 ||
		! docker run --rm --entrypoint getent "$IMAGE" passwd "${uid:-0}" >/dev/null 2>&1; then
		BACKUP_UID=${uid:-0} BACKUP_GID=${gid:-0} "$0" build
	fi
	compose "$1" up -d
	;;
down) need_dir "${1:-}" && compose "$1" down ;;
restart) need_dir "${1:-}" && compose "$1" restart ;;
logs) need_dir "${1:-}" && docker logs --tail "${TAIL:-100}" "$(container "$1")" ;;

status)
	dir=${1:-}
	need_dir "$dir"
	c=$(container "$dir")
	docker ps -a --filter "name=^$c\$" --format '{{.Names}}: {{.Status}}'
	bd=$(env_get "$dir" BACKUP_HOST_DIR)
	echo "disk: $bd, $(df -Ph "$bd" | awk 'NR==2 {print $4 " free of " $2}'), $(du -sh "$bd/binlog" 2>/dev/null | cut -f1) binlogs, $(find "$bd/dumps" -mindepth 1 -maxdepth 1 -type d ! -name '.tmp-*' | wc -l) dumps"
	echo "stream: $(docker exec "$c" binlog_stream.sh status 2>/dev/null || echo 'not readable')"
	echo "last runs:"
	docker exec "$c" bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null && hsb_sql "SELECT id, kind, state, ok, requested_by, started_at, ended_at, LEFT(detail, 160) FROM hs_backup_runs ORDER BY id DESC LIMIT 12"' 2>&1 | sed 's/^/  /'
	;;

run)
	dir=${1:-}
	need_dir "$dir"
	case "${2:-}" in
	dump) docker exec -e HSB_WHO=hs-backup.sh "$(container "$dir")" dump.sh manual ;;
	archive) docker exec -e HSB_WHO=hs-backup.sh "$(container "$dir")" ship.sh manual ;;
	restore_test) shift 2; docker exec -e HSB_WHO=hs-backup.sh "$(container "$dir")" restore_test.sh manual "$@" ;;
	*) usage ;;
	esac
	;;

restore-test)
	dir=${1:-}
	need_dir "$dir"
	shift
	args=()
	mounts=()
	while [ $# -gt 0 ]; do
		case "$1" in
		--from | --dump | --to) args+=("$1" "${2:-}"); shift 2 ;;
		--no-live) args+=("$1"); shift ;;
		--keep)
			mkdir -p "${2:-}" && kd=$(cd "${2:-}" && pwd -P) || die "--keep: cannot make [${2:-}]"
			[ ! -e "$kd/data" ] || die "--keep: $kd/data exists already"
			mounts+=(-v "$kd:/restore-keep")
			args+=(--keep /restore-keep/data)
			shift 2
			;;
		--source)
			sd=$(cd "${2:-}" 2>/dev/null && pwd -P) || die "--source: no such folder [${2:-}]"
			mounts+=(-v "$sd:/restore-src:ro")
			args+=(--source /restore-src)
			shift 2
			;;
		*) usage ;;
		esac
	done
	docker image inspect "$IMAGE" >/dev/null 2>&1 || die "no image $IMAGE (hs-backup.sh build)"
	docker run --rm --entrypoint cat "$IMAGE" /opt/hs-backup/restore_test.sh >/dev/null 2>&1 ||
		die "$IMAGE has no restore_test.sh: rebuild it (hs-backup.sh build)"
	# the container's paths come from backup.conf (BACKUP_DIR, default /backup)
	bdir=$(HS_BACKUP_CONF=$dir/backup.conf bash -c ". '$here/lib.sh'; hsb_load_config >/dev/null && echo \"\$BACKUP_DIR\"") ||
		die "backup.conf does not load"
	host_disk=$(env_get "$dir" BACKUP_HOST_DIR)
	lan_dir=$(env_get "$dir" LAN_HOST_DIR)
	[ -z "$lan_dir" ] || mounts+=(-v "$lan_dir:/lan:ro")
	name=hs-restore-test-$(date -u +%Y%m%dT%H%M%SZ)
	echo "restore test in the throwaway container $name (its scratch server is deleted with it)" >&2
	docker run --rm --name "$name" --init \
		--user "$(env_get "$dir" BACKUP_UID | grep . || echo 0):$(env_get "$dir" BACKUP_GID | grep . || echo 0)" \
		--network "$(env_get "$dir" DB_NETWORK | grep . || echo hailstorm-test_default)" \
		-e TZ=UTC -e HS_BACKUP_CONF=/etc/hs-backup/backup.conf -e HSB_WHO=hs-backup.sh \
		-v "$host_disk:$bdir:ro" -v "$(cd "$dir" && pwd)/backup.conf:/etc/hs-backup/backup.conf:ro" \
		-v "$(cd "$dir" && pwd)/secrets:/etc/hs-backup/secrets:ro" --tmpfs /run/hs-backup:mode=1777 \
		"${mounts[@]}" --entrypoint /opt/hs-backup/restore_test.sh "$IMAGE" manual "${args[@]}"
	;;

check-gtids)
	dir=${1:-}
	need_dir "$dir"
	shift
	docker exec "$(container "$dir")" check_gtids.sh "$@"
	;;

list)
	need_dir "${1:-}"
	docker exec "$(container "$1")" ship.sh list
	;;

*) usage ;;
esac
