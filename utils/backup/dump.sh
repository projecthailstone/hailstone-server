#!/bin/bash
# The nightly dump (docs/server/hot-patch-ops.md 12.3, slice D5-10).
#
#   dump.sh scheduled      the nightly run (hs-backupd at DUMP_AT, or at its start when the disk has no dump of the
#                          last 24 hours; skipped when a requested dump is running, and tried again an hour later)
#   dump.sh request <id>   a dump POST backups/run asked for (claims hs_backup_runs row <id>)
#   dump.sh manual         by hand (hs-backup.sh run dump)
#
# Writes $BACKUP_DIR/dumps/<YYYY-MM-DDTHHMMSSZ>/ (UTC), built in dumps/.tmp-<name>/ and renamed when complete:
#
#   player.sql.zst    the player and logs schemas: mariadb-dump --single-transaction --master-data=2 --gtid --routines
#                     --triggers --events --databases <player> <logs>; the content tables ride along while content
#                     shares the player schema (databases.md)
#   content.sql.zst   only when CONTENT_SCHEMA is a schema of its own
#   runtime.sql.zst   the runtime schema (kept RUNTIME_KEEP_DAYS days only)
#   MANIFEST.json     {format 2, name, started, ended, gtid, binlog_file, binlog_pos (player.sql.zst's position),
#                     log_bin, server_version, schemas, files {name: {bytes, sha256, schemas, gtid, binlog_file,
#                     binlog_pos}}, checksums}
#   SHA256SUMS
#
# Every file is its own mariadb-dump transaction, so every file carries its own position (--master-data=2 --gtid, with
# the binary log on): a restore replays each schema's events from that schema's file's GTID, never from another's
# (the runtime dump is taken after the player one: replaying runtime events from the player GTID would apply rows
# runtime.sql.zst already holds). `checksums` (hot-patch-ops.md 12.5 step 3): CHECKSUM TABLE of CHECKSUM_TABLES
# (account, character_data) in the player schema, taken in one consistent snapshot (START TRANSACTION WITH CONSISTENT
# SNAPSHOT) right after the dumps, with that snapshot's binlog position and GTID: {gtid, binlog_file, binlog_pos,
# tables {"schema.table": checksum}}, or {error}. A restore test replays up to checksums.gtid and compares.
#
# Each file is checked with `zstd -t` before the rename. The run is an hs_backup_runs row of kind "dump" (its detail
# is MANIFEST.json, or the error). Afterwards the LAN copy runs (ship.sh after-dump) and the retention (retention.sh).
set -u
. "$(dirname "$0")/lib.sh"
hsb_load_config || exit 2

mode=${1:-}
id=0
case "$mode" in
scheduled | manual) ;;
request)
	id=${2:-}
	hsb_is_uint "$id" || { echo "dump.sh request <id>" >&2; exit 2; }
	;;
*)
	sed -n '2,30p' "$0" >&2
	exit 2
	;;
esac

hsb_check_volume || exit 1
exec 9>"$BACKUP_DIR/state/dump.lock"
if ! flock -n 9; then
	hsb_log dump "a dump is already running"
	[ "$mode" = request ] && hsb_run_claim "$id" && hsb_run_end "$id" 0 "$(hsb_json error "a dump was already running")"
	exit 0
fi

if [ "$mode" = request ]; then
	hsb_run_claim "$id" || { hsb_log dump "run $id was not waiting (claimed elsewhere?)"; exit 0; }
else
	id=$(hsb_run_begin dump "${HSB_WHO:-system}")
	case $? in
	0) ;;
	2)
		# not marked done for the day: hs-backupd tries again in an hour, unless the requested dump (finishing at
		# DUMP_AT or later) marks it
		hsb_log dump "a requested dump is waiting or running: this $mode run is skipped"
		exit 0
		;;
	*) id=0 ;; # no row (the database may be down: the dump will say so)
	esac
fi
# the row is this process's: hs-backupd closes it if the process dies without ending it
hsb_run_own "$id"

fail() {
	hsb_log dump "FAILED: $1"
	[ -n "${tmp:-}" ] && rm -rf "$tmp"
	if [ "$id" != 0 ]; then
		hsb_run_end "$id" 0 "$(hsb_json error "$1" name "${name:-}")"
	else
		hsb_run_record dump 0 "$(hsb_json error "$1" name "${name:-}")"
	fi
	exit 1
}

free=$(hsb_free_mb)
[ "${free:-0}" -ge "$MIN_FREE_MB" ] || fail "only ${free} MB free on $BACKUP_DIR (MIN_FREE_MB $MIN_FREE_MB)"

name=$(date -u +%Y-%m-%dT%H%M%SZ)
tmp=$BACKUP_DIR/dumps/.tmp-$name
final=$BACKUP_DIR/dumps/$name
mkdir -p "$tmp" || fail "cannot make $tmp"
started=$(date -u +%Y-%m-%dT%H:%M:%SZ)

server=$(hsb_mariadb --batch --skip-column-names -e 'SELECT @@version, @@log_bin' 2>&1) || fail "cannot reach the database: $server"
server_version=${server%%$'\t'*}
log_bin=${server##*$'\t'}

# A player dump includes compatibility views, never the rows behind them. Detect an old
# backup.conf after the split before publishing a dump with no item definitions.
if [ "$CONTENT_SCHEMA" = "$PLAYER_SCHEMA" ]; then
	content_check="SELECT COUNT(*) = 0 FROM information_schema.TABLES
		WHERE TABLE_SCHEMA='$PLAYER_SCHEMA' AND TABLE_NAME='items' AND TABLE_TYPE='VIEW'"
else
	content_check="SELECT COUNT(*) = 1 FROM information_schema.TABLES
		WHERE TABLE_SCHEMA='$CONTENT_SCHEMA' AND TABLE_NAME='items' AND TABLE_TYPE='BASE TABLE'"
fi
content_ok=$(hsb_mariadb --batch --skip-column-names -e "$content_check") || fail "cannot check content placement"
[ "$content_ok" = 1 ] || fail "check CONTENT_SCHEMA and backup grants: $CONTENT_SCHEMA.items must be a base table"

# every dump carries its position: --master-data needs the binary log (before D5-9's restart it is off)
position=()
if [ "$log_bin" = 1 ]; then
	position=(--master-data=2 --gtid)
fi

# player + logs (+ content while it shares the player schema): one consistent snapshot
schemas=("$PLAYER_SCHEMA")
[ "$LOGS_SCHEMA" != "$PLAYER_SCHEMA" ] && schemas+=("$LOGS_SCHEMA")

dump_to() {
	local out=$1
	shift
	set -o pipefail
	hsb_mariadb_dump "$@" 2>"$tmp/.err" | zstd -q -T0 -3 -o "$out"
	local rc=$?
	set +o pipefail
	return $rc
}
hsb_mariadb_dump() {
	mariadb-dump --defaults-extra-file="$DB_DEFAULTS_FILE" -h "$DB_HOST" -P "$DB_PORT" --single-transaction --quick \
		--hex-blob --routines --triggers --events "$@"
}

hsb_log dump "$name: ${schemas[*]}${position:+ with the binary log position}"
# each file with its own position (see the header)
files='{}'
dump_file() { # file, schema...
	local f=$1
	shift
	dump_to "$tmp/$f" "${position[@]}" --databases "$@" || fail "mariadb-dump $*: $(head -c 400 "$tmp/.err")"
	local p g="" bf="" bp=0
	if [ "$log_bin" = 1 ]; then
		p=$(zstd -dc "$tmp/$f" 2>/dev/null | hsb_dump_position) || fail "$f has no GTID position (mariadb-dump --master-data=2 --gtid)"
		IFS=$'\t' read -r g bf bp <<<"$p"
	fi
	files=$(jq -c --arg n "$f" --arg sc "$*" --arg g "$g" --arg bf "$bf" --argjson bp "${bp:-0}" \
		'. + {($n): {schemas: ($sc | split(" ")), gtid: $g, binlog_file: $bf, binlog_pos: $bp}}' <<<"$files")
}

dump_file player.sql.zst "${schemas[@]}"
all_schemas=("${schemas[@]}")
if [ "$CONTENT_SCHEMA" != "$PLAYER_SCHEMA" ] && [ "$CONTENT_SCHEMA" != "$LOGS_SCHEMA" ]; then
	dump_file content.sql.zst "$CONTENT_SCHEMA"
	all_schemas+=("$CONTENT_SCHEMA")
fi
if [ -n "$RUNTIME_SCHEMA" ] && [ "$RUNTIME_SCHEMA" != "$PLAYER_SCHEMA" ]; then
	dump_file runtime.sql.zst "$RUNTIME_SCHEMA"
	all_schemas+=("$RUNTIME_SCHEMA")
fi
rm -f "$tmp/.err"

# the top-level position is player.sql.zst's (the player and logs schemas: what a restore must not lose)
gtid=$(jq -r '."player.sql.zst".gtid' <<<"$files")
binlog_file=$(jq -r '."player.sql.zst".binlog_file' <<<"$files")
binlog_pos=$(jq -r '."player.sql.zst".binlog_pos' <<<"$files")

checksums=$(hsb_take_checksums)

for f in "$tmp"/*.sql.zst; do
	zstd -q -t "$f" || fail "zstd -t $(basename "$f") failed"
	sum=$(sha256sum "$f" | cut -d' ' -f1)
	files=$(jq -c --arg n "$(basename "$f")" --argjson b "$(hsb_size "$f")" --arg s "$sum" '.[$n] += {bytes: $b, sha256: $s}' <<<"$files")
done
(cd "$tmp" && sha256sum -- *.sql.zst >SHA256SUMS) || fail "SHA256SUMS"

ended=$(date -u +%Y-%m-%dT%H:%M:%SZ)
manifest=$(jq -cn --arg name "$name" --arg started "$started" --arg ended "$ended" --arg gtid "$gtid" \
	--arg bf "$binlog_file" --argjson bp "${binlog_pos:-0}" \
	--argjson log_bin "${log_bin:-0}" --arg version "$server_version" --argjson files "$files" \
	--arg schemas "${all_schemas[*]}" --argjson checksums "$checksums" \
	'{format: 2, name: $name, started: $started, ended: $ended, gtid: $gtid, binlog_file: $bf, binlog_pos: $bp,
	  log_bin: ($log_bin == 1),
	  server_version: $version, schemas: ($schemas | split(" ")), files: $files, checksums: $checksums}')
echo "$manifest" | jq . >"$tmp/MANIFEST.json" || fail "MANIFEST.json"
mv "$tmp" "$final" || fail "cannot rename $tmp"
tmp=""
# today's dump is made once one finishes at DUMP_AT or later, whoever asked for it (a dump at start before DUMP_AT,
# or one requested before it, leaves the nightly one to run)
hsb_past_dump_at && date +%F >"$BACKUP_DIR/state/last_dump_day"

total=$(jq '[.[] .bytes] | add' <<<"$files")
hsb_log dump "$name done: $total bytes, gtid ${gtid:-none}"
if [ "$id" != 0 ]; then
	hsb_run_end "$id" 1 "$manifest" || hsb_log dump "the run row was not updated"
else
	hsb_run_record dump 1 "$manifest" "${HSB_WHO:-system}" || true
fi

"$(dirname "$0")/retention.sh" apply >/dev/null || hsb_log dump "retention failed (see above)"
if [ "$LAN_METHOD" != none ]; then
	"$(dirname "$0")/ship.sh" after-dump || true
fi
exit 0
