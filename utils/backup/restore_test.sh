#!/bin/bash
# The restore test (docs/server/hot-patch-ops.md 12.5 and 12.5.1, slice D5-11). Restores the backups into a
# throwaway MariaDB server of its own and checks the copy:
#
#   restore_test.sh scheduled              the weekly run (hs-backupd, RESTORE_WEEKDAY at RESTORE_AT; from the LAN copy
#                                          every RESTORE_LAN_EVERY_WEEKS-th week)
#   restore_test.sh request <id> [opts]    a run POST backups/run {kind: "restore_test"} asked for (claims row <id>)
#   restore_test.sh manual [opts]          by hand (hs-backup.sh restore-test runs it in a throwaway container)
#
#   --from disk|lan        the backup disk (default), or the LAN copy (restic restore / rsync of what is needed into the
#                          scratch folder; never written back)
#   --source DIR           a folder holding dumps/ and binlog/ instead (the broken-dump test)
#   --dump NAME            this dump (dumps/NAME), not the newest that ended before the target
#   --to 'YYYY-MM-DD HH:MM:SS'   the target time, UTC (default: RESTORE_MINUTES_AGO, 10, minutes ago)
#   --no-live              no comparison with the live server at the end (RESTORE_LIVE=0)
#   --result FILE          also write the result JSON to FILE
#   --keep DIR             manual only: when every check passed, keep the restored data folder as DIR (it must not
#                          exist yet, and not be on the backup disk), the scratch server stopped cleanly first. The
#                          quarterly drill starts a MariaDB container on it (docs/server/runbook-restore.md)
#
# The scratch server: mariadbd 11.8 from this image, started by this script with its own data folder under
# RESTORE_DIR (never on the backup disk), --skip-networking (a socket only: nothing can reach it and it can reach
# nothing), no binary log; stopped and deleted at the end, whatever happens. The live server (DB_HOST) is only read,
# as the backup user (SELECT on the schemas; the only table it may write is hs_backup_runs, this run's row).
#
# Steps (each recorded in the result's `steps`; the first failure ends the run):
#   1. source     the backup disk, the LAN copy fetched, or --source
#   2. dump       the newest dump that ended at or before the target (taken with the binary log on); SHA256SUMS,
#                 every file's sha256 against MANIFEST.json, zstd -t
#   3. archive    the binary log files from the dump's oldest position on: check_gtids.sh PASS (no gap), and an
#                 event at or after the target (else the archive ends before it), or, from the disk, an archive whose
#                 newest GTID is the server's (an idle server)
#   4. load       each dump file into the scratch server
#   5. target     the GTID position of the target time: the last transaction of each domain before it
#                 (mariadb-binlog --stop-datetime)
#   6. replay to the checksum point (MANIFEST.json checksums.gtid), each dump file from its own GTID and filtered to
#                 its own schemas (mariadb-binlog --database, one schema at a time), then
#   7. checksums  CHECKSUM TABLE of CHECKSUM_TABLES equal to the dump job's (skipped, not failed, when the dump's
#                 checksums were not taken consistently, or the checksum point is after the target)
#   8. replay to the target, every schema from the checksum point
#   9. tables     every base table the live server had at the target time (information_schema CREATE_TIME) exists
#  10. counts     COUNT(*) of RESTORE_COUNT_TABLES (player schema) and hs_audit_log (logs schema) in the range
#                 expected from the live counts now (RESTORE_COUNT_SLACK_ROWS rows or RESTORE_COUNT_SLACK_PCT %)
#  11. audit      hs_audit_log's hash chain verifies on the restored copy (lib.sh hsb_audit_verify_sql)
#  12. live       (from the disk, RESTORE_LIVE=1) a consistent snapshot of the live server: its binary log position,
#                 the counts and a row checksum (hsb_rowsum_sql) of CHECKSUM_TABLES; the archive waited for up to
#                 RESTORE_LIVE_WAIT_S to reach it; the copy replayed to it; counts, row checksums and the list of base
#                 tables must be equal
#
# A replay passes when it reached its stop position in every domain that moved: a read error at the end of the
# newest file (the stream is writing it) is then harmless. When the scratch server refuses a replay and the window
# holds DDL naming a table of another schema than its session's default one (replayed out of order with that table's
# rows, see hot-patch-ops.md 12.5.1), the run fails as "inconclusive" (result `inconclusive: true`; GET backups raises
# restore_inconclusive, a warning, not restore_failed). Only GTID event headers are read as GTIDs (lib.sh
# HSB_GTID_HEADER_ERE), never a statement's text.
#
# The result is printed as JSON on stdout; exit 0 when every check passed, 1 when one failed, 2 on bad arguments. The
# progress goes to stderr. A standard run (scheduled, requested, or manual without --source, --dump and --to) is also
# an hs_backup_runs row of kind "restore_test" (detail: the result JSON), which GET backups' summary and its alerts
# read; a manual run with --source, --dump or --to tests something else (a copy, an older dump, another time) and
# writes no row (result `recorded: false`).
set -u
set -o pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/lib.sh"
hsb_load_config || exit 2

usage() {
	sed -n '2,23p' "$0" >&2
	exit 2
}

mode=${1:-}
[ $# -gt 0 ] && shift
id=0
case "$mode" in
scheduled | manual) ;;
request)
	id=${1:-}
	hsb_is_uint "$id" || usage
	shift
	;;
*) usage ;;
esac

from=disk
source_dir=""
dump_name=""
to=""
live=$RESTORE_LIVE
result_file=""
keep=""
while [ $# -gt 0 ]; do
	case "$1" in
	--from) from=${2:-}; shift 2 ;;
	--source) source_dir=${2:-}; from=dir; shift 2 ;;
	--dump) dump_name=${2:-}; shift 2 ;;
	--to) to=${2:-}; shift 2 ;;
	--no-live) live=0; shift ;;
	--result) result_file=${2:-}; shift 2 ;;
	--keep) keep=${2:-}; shift 2 ;;
	*) usage ;;
	esac
done
if [ -n "$keep" ]; then
	[ "$mode" = manual ] || usage
	case "$keep" in /?*) ;; *) echo "--keep needs an absolute path" >&2; exit 2 ;; esac
	case "$keep/" in "$BACKUP_DIR"/*) echo "--keep must not be on the backup disk" >&2; exit 2 ;; esac
	[ ! -e "$keep" ] || { echo "--keep $keep exists already" >&2; exit 2; }
	[ -d "$(dirname "$keep")" ] || { echo "--keep: no folder $(dirname "$keep")" >&2; exit 2; }
fi
case "$from" in disk | lan | dir) ;; -) from=disk ;; *) usage ;; esac
[ -z "$dump_name" ] || [[ "$dump_name" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{6}Z$ ]] || usage
if [ "$mode" = scheduled ]; then
	from=$(hsb_restore_source "$(date +%V)")
fi

# the target time, UTC
if [ -n "$to" ]; then
	[[ "$to" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}[\ T][0-9]{2}:[0-9]{2}:[0-9]{2}Z?$ ]] || usage
	to=${to/T/ }
	to=${to%Z}
	t_epoch=$(date -u -d "$to" +%s) || usage
else
	t_epoch=$(($(hsb_now) - RESTORE_MINUTES_AGO * 60))
fi
t_sql=$(date -u -d "@$t_epoch" '+%Y-%m-%d %H:%M:%S')
t_iso=$(date -u -d "@$t_epoch" '+%Y-%m-%dT%H:%M:%SZ')

# --- the run's row ---

recorded=true
if [ "$mode" = request ]; then
	hsb_run_claim "$id" || { hsb_log restore "run $id was not waiting (claimed elsewhere?)" >&2; exit 0; }
elif [ -n "$source_dir$dump_name$to" ]; then
	# not the backups as they stand (a copy, a chosen dump or time): no row, so the summary's restore alerts and
	# last_good_restore_test only ever follow standard runs
	recorded=false
	id=0
	hsb_log restore "a $mode run with --source, --dump or --to: not recorded in hs_backup_runs" >&2
else
	id=$(hsb_run_begin restore_test "${HSB_WHO:-system}")
	case $? in
	0) ;;
	2)
		hsb_log restore "a restore test is already requested or running: this $mode run is skipped" >&2
		exit 1
		;;
	*) id=0 ;; # no row (the database may be down; the run still runs and prints its result)
	esac
fi
hsb_run_own "$id"

started=$(hsb_now)
work=""
scratch_pid=""
watch_pid=""
steps=$(mktemp)
result_extra='{}'
inconclusive=false

# extra fields of the result: key and a JSON value
put() {
	result_extra=$(jq -c --arg k "$1" --argjson v "$2" '. + {($k): $v}' <<<"$result_extra")
}

step() { # name, ok (true/false/null for skipped), detail (text)
	# the space watch stopped the scratch server: no step after it passes, whatever its client said
	if [ "$2" = true ] && [ -n "$work" ] && [ -s "$work/space.low" ]; then
		fail "$1" "the scratch server was stopped"
	fi
	jq -cn --arg n "$1" --argjson ok "$2" --arg d "${3:-}" '{name: $n, ok: $ok, detail: $d}' >>"$steps"
	hsb_log restore "$1: $([ "$2" = true ] && echo ok || { [ "$2" = null ] && echo skipped || echo FAILED; }) ${3:-}" >&2
	[ "$id" = 0 ] || hsb_run_progress "$id" "$(jq -cn --arg s "$1" --arg t "$t_iso" --arg f "$from" '{step: $s, target_time: $t, from: $f}')" || true
}

cleanup() {
	if [ -n "$watch_pid" ]; then
		kill "$watch_pid" 2>/dev/null
		wait "$watch_pid" 2>/dev/null
		watch_pid=""
	fi
	if [ -n "$scratch_pid" ]; then
		kill -TERM "$scratch_pid" 2>/dev/null
		for _ in $(seq 60); do
			kill -0 "$scratch_pid" 2>/dev/null || break
			sleep 1
		done
		kill -KILL "$scratch_pid" 2>/dev/null
		wait "$scratch_pid" 2>/dev/null
		scratch_pid=""
	fi
	# only this run's own folder under RESTORE_DIR
	case "$work" in "$RESTORE_DIR"/run-*) rm -rf "$work" ;; esac
	rm -f "$HSB_RUN_DIR/$id.pid" 2>/dev/null
}
trap 'cleanup; rm -f "$steps"' EXIT
trap 'finish 0 "interrupted"' TERM INT

finish() { # ok (1/0), error
	local ok=$1 err=${2:-} r
	if [ "$ok" = 1 ] && [ -n "$keep" ] && [ -n "$scratch_pid" ]; then
		# the drill's copy: without this run's own check schema, the server stopped cleanly, the folder moved
		scratch_sql -e 'DROP DATABASE IF EXISTS hs_restore_check' >/dev/null 2>&1
		[ -n "$watch_pid" ] && { kill "$watch_pid" 2>/dev/null; wait "$watch_pid" 2>/dev/null; watch_pid=""; }
		kill -TERM "$scratch_pid" 2>/dev/null
		wait "$scratch_pid" 2>/dev/null
		scratch_pid=""
		if mv "$work/data" "$keep" 2>"$work/keep.err"; then
			put kept "$(jq -cn --arg d "$keep" '$d')"
		else
			ok=0
			err="keep: $(head -c 200 "$work/keep.err")"
		fi
	fi
	r=$(jq -cn --argjson ok "$([ "$ok" = 1 ] && echo true || echo false)" --arg from "$from" --arg t "$t_iso" \
		--argjson secs $(($(hsb_now) - started)) --arg err "$err" --slurpfile steps "$steps" --argjson x "$result_extra" \
		--argjson rec "$recorded" --argjson inc "$inconclusive" \
		'{ok: $ok, from: $from, target_time: $t, seconds: $secs, recorded: $rec, steps: $steps} + $x
		 + (if $inc then {inconclusive: true} else {} end) + (if $err == "" then {} else {error: $err} end)')
	cleanup
	echo "$r"
	[ -n "$result_file" ] && echo "$r" >"$result_file"
	if [ "$id" != 0 ]; then
		hsb_run_end "$id" "$ok" "$r" || hsb_log restore "the run row was not updated" >&2
	fi
	if [ "$ok" = 1 ]; then
		hsb_log restore "PASS: restored to $t_iso" >&2
		exit 0
	fi
	hsb_log restore "FAIL: $err" >&2
	exit 1
}

fail() { # step, why (when the space watch stopped the scratch server, that is the why)
	local why=$2
	[ -n "$work" ] && [ -s "$work/space.low" ] && why="$(cat "$work/space.low") ($why)"
	step "$1" false "$why"
	finish 0 "$1: $why"
}

for tool in mariadbd mariadb-install-db mariadb mariadb-binlog zstd jq sha256sum; do
	command -v "$tool" >/dev/null || fail setup "$tool is not installed (run it in the backup image)"
done

mkdir -p "$RESTORE_DIR" || fail setup "cannot make RESTORE_DIR $RESTORE_DIR"
work=$RESTORE_DIR/run-$(date -u +%Y%m%dT%H%M%SZ)-$$
mkdir -p "$work" || fail setup "cannot make $work"
chmod 700 "$work"
free_mb() { df -Pm "$RESTORE_DIR" | awk 'NR == 2 { print $4 }'; }
free=$(free_mb)
[ "${free:-0}" -ge "$RESTORE_MIN_FREE_MB" ] || fail setup "only ${free} MB free in $RESTORE_DIR (RESTORE_MIN_FREE_MB $RESTORE_MIN_FREE_MB)"
put restore_dir "$(jq -cn --arg d "$RESTORE_DIR" '$d')"

# --- 1. the source ---

src=""
fetch_lan() {
	local dest=$work/lan names n first files f
	mkdir -p "$dest"
	[ -f "$HSB_SSH_CONFIG" ] || hsb_write_ssh_config || true
	case "$LAN_METHOD" in
	restic)
		export RESTIC_REPOSITORY=$LAN_TARGET RESTIC_PASSWORD_FILE RESTIC_CACHE_DIR=$work/restic-cache
		local ropts=() snap
		[ -f "$HSB_SSH_CONFIG" ] && ropts=(-o "sftp.args=-F $HSB_SSH_CONFIG")
		snap=$(restic "${ropts[@]}" snapshots --host "$RESTIC_HOST" --tag hailstorm --latest 1 --json 2>"$work/restic.err" |
			jq -r 'map(select(.id != null)) | sort_by(.time) | last | "\(.id)\t\(.time)"' 2>/dev/null)
		[ -n "$snap" ] && [ "$snap" != "null	null" ] || fail source "no restic snapshot at $LAN_TARGET: $(tail -n 2 "$work/restic.err" | tr '\n' ' ')"
		put lan "$(jq -cn --arg id "${snap%%$'\t'*}" --arg t "${snap#*$'\t'}" --arg target "$LAN_TARGET" '{method: "restic", target: $target, snapshot: $id, time: $t}')"
		snap=${snap%%$'\t'*}
		restic "${ropts[@]}" restore "$snap" --target "$dest" --include "$BACKUP_DIR/dumps/*/MANIFEST.json" \
			>/dev/null 2>"$work/restic.err" || fail source "restic restore of the manifests: $(tail -n 2 "$work/restic.err" | tr '\n' ' ')"
		src=$dest$BACKUP_DIR
		pick_dump
		first=$(dump_first_binlog)
		# the binary log files from the dump's on, and the dump itself: no more than the restore needs
		names=$(restic "${ropts[@]}" ls "$snap" "$BACKUP_DIR/binlog" 2>"$work/restic.err" |
			grep -E "^$BACKUP_DIR/binlog/[^/]+\.[0-9]{6,}$" | sed 's|.*/||' | sort -t. -k2,2n |
			awk -v f="$first" '$0 == f { on = 1 } on')
		[ -n "$names" ] || fail source "the LAN copy has no binary log from $first on"
		local inc=(--include "$BACKUP_DIR/dumps/$dump")
		for n in $names; do inc+=(--include "$BACKUP_DIR/binlog/$n"); done
		restic "${ropts[@]}" restore "$snap" --target "$dest" "${inc[@]}" >/dev/null 2>"$work/restic.err" ||
			fail source "restic restore: $(tail -n 2 "$work/restic.err" | tr '\n' ' ')"
		;;
	rsync)
		local ssh_cmd=(ssh)
		[ -f "$HSB_SSH_CONFIG" ] && ssh_cmd=(ssh -F "$HSB_SSH_CONFIG")
		case "$LAN_TARGET" in
		/*)
			# a folder (a NAS mount): read in place
			src=$LAN_TARGET
			put lan "$(jq -cn --arg target "$LAN_TARGET" '{method: "rsync", target: $target}')"
			pick_dump
			return 0
			;;
		esac
		put lan "$(jq -cn --arg target "$LAN_TARGET" '{method: "rsync", target: $target}')"
		mkdir -p "$dest/dumps" "$dest/binlog"
		rsync -a -e "${ssh_cmd[*]}" --include='*/' --include='MANIFEST.json' --exclude='*' "$LAN_TARGET/dumps/" "$dest/dumps/" \
			2>"$work/rsync.err" || fail source "rsync of the manifests: $(tail -n 2 "$work/rsync.err" | tr '\n' ' ')"
		src=$dest
		pick_dump
		first=$(dump_first_binlog)
		rsync -a -e "${ssh_cmd[*]}" "$LAN_TARGET/dumps/$dump/" "$dest/dumps/$dump/" 2>"$work/rsync.err" ||
			fail source "rsync of dump $dump: $(tail -n 2 "$work/rsync.err" | tr '\n' ' ')"
		files=$(rsync -e "${ssh_cmd[*]}" --list-only "$LAN_TARGET/binlog/" 2>"$work/rsync.err" | awk '{ print $NF }' |
			grep -E '^[^/]+\.[0-9]{6,}$' | sort -t. -k2,2n | awk -v f="$first" '$0 == f { on = 1 } on')
		[ -n "$files" ] || fail source "the LAN copy has no binary log from $first on"
		echo "$files" >"$work/binlog.list"
		rsync -a -e "${ssh_cmd[*]}" --files-from="$work/binlog.list" "$LAN_TARGET/binlog/" "$dest/binlog/" 2>"$work/rsync.err" ||
			fail source "rsync of the binary logs: $(tail -n 2 "$work/rsync.err" | tr '\n' ' ')"
		;;
	*) fail source "no LAN copy configured (LAN_METHOD $LAN_METHOD)" ;;
	esac
}

dump=""
pick_dump() {
	if [ -n "$dump_name" ]; then
		[ -f "$src/dumps/$dump_name/MANIFEST.json" ] || fail dump "no dump $dump_name in $src/dumps"
		dump=$dump_name
		# A dump has no undo log. A target before the last file completed cannot be reconstructed.
		jq -e --arg target "$t_iso" '(.ended | fromdateiso8601) <= ($target | fromdateiso8601)' \
			"$src/dumps/$dump/MANIFEST.json" >/dev/null 2>&1 ||
			fail dump "$dump must have a valid end time at or before $t_iso. Choose an older dump or a later --to."
	else
		dump=$(hsb_dump_pick "$src/dumps" "$t_iso") ||
			fail dump "no dump in $src/dumps ended at or before $t_iso with the binary log on"
	fi
}

# the oldest binary log position any dump file starts from
dump_first_binlog() {
	# shellcheck disable=SC2046
	hsb_binlog_lowest $(jq -r '.files[] | .binlog_file // empty' "$src/dumps/$dump/MANIFEST.json")
}

case "$from" in
disk)
	hsb_check_volume >/dev/null 2>&1 || [ -f "$BACKUP_DIR/$HSB_MARKER" ] || fail source "$BACKUP_DIR is not the backup disk (no $HSB_MARKER)"
	src=$BACKUP_DIR
	pick_dump
	;;
lan) fetch_lan ;;
dir)
	[ -d "$source_dir/dumps" ] && [ -d "$source_dir/binlog" ] || fail source "$source_dir has no dumps/ and binlog/"
	src=$(cd "$source_dir" && pwd)
	pick_dump
	;;
esac
step source true "$from: $src"

# --- 2. the dump ---

d=$src/dumps/$dump
m=$d/MANIFEST.json
jq -e . "$m" >/dev/null 2>&1 || fail dump "$dump: MANIFEST.json does not read"
[ "$(jq -r '.log_bin' "$m")" = true ] || fail dump "$dump was taken with the binary log off: no position to replay from"
(cd "$d" && sha256sum -c --quiet SHA256SUMS >"$work/sums.out" 2>&1) || fail dump "$dump: SHA256SUMS does not match: $(head -c 300 "$work/sums.out")"
# Content must exist before MariaDB creates the player's compatibility views.
# Each file still replays from its own GTID, independent of this load order.
mapfile -t files < <(jq -r '.files | keys | sort_by(. != "content.sql.zst", . != "player.sql.zst")[]' "$m")
[ "${#files[@]}" -gt 0 ] || fail dump "$dump: no files in MANIFEST.json"
for f in "${files[@]}"; do
	[[ "$f" =~ ^[a-z]+\.sql\.zst$ ]] || fail dump "$dump: odd file name [$f] in MANIFEST.json"
	[ -f "$d/$f" ] || fail dump "$dump: $f is missing"
	want=$(jq -r --arg f "$f" '.files[$f].sha256 // ""' "$m")
	have=$(sha256sum "$d/$f" | cut -d' ' -f1)
	[ "$want" = "$have" ] || fail dump "$dump: $f's sha256 is not MANIFEST.json's"
	[ -n "$(jq -r --arg f "$f" '.files[$f].gtid // ""' "$m")" ] || fail dump "$dump: $f has no GTID position"
	zstd -q -t "$d/$f" 2>"$work/zstd.err" || fail dump "$dump: zstd -t $f: $(head -c 200 "$work/zstd.err")"
done
# the space the restored copy needs, from the dump's size (RESTORE_DIR is on the host's root filesystem: the live
# database's disk on a one-disk host)
dump_bytes=$(jq '[.files[] | .bytes // 0] | add // 0' "$m")
hsb_is_uint "$dump_bytes" || dump_bytes=0
[ "$dump_bytes" -gt 0 ] || for f in "${files[@]}"; do dump_bytes=$((dump_bytes + $(hsb_size "$d/$f"))); done
need_mb=$(hsb_restore_need_mb "$dump_bytes")
free=$(free_mb)
put space "$(jq -cn --argjson b "$dump_bytes" --argjson n "$need_mb" --argjson f "${free:-0}" --argjson fl "$RESTORE_FLOOR_MB" '{dump_bytes: $b, need_mb: $n, free_mb: $f, floor_mb: $fl}')"
[ "${free:-0}" -ge "$need_mb" ] ||
	fail space "only ${free} MB free in $RESTORE_DIR, the restore of $dump ($dump_bytes bytes) needs $need_mb MB (RESTORE_MIN_FREE_MB $RESTORE_MIN_FREE_MB + RESTORE_FREE_FACTOR $RESTORE_FREE_FACTOR x the dump)"
put dump "$(jq -c --arg n "$dump" '{name: $n, ended: .ended, gtid: .gtid, files: (.files | map_values({gtid, schemas, bytes}))}' "$m")"
step dump true "$dump (ended $(jq -r .ended "$m")): ${#files[@]} file(s), sums and zstd -t good"

# --- 3. the archive ---

first=$(dump_first_binlog)
[ -n "$first" ] || fail archive "$dump: MANIFEST.json names no binary log file"
mapfile -t binlogs < <(hsb_binlog_files_from "$src/binlog" "$first") || true
[ "${#binlogs[@]}" -gt 0 ] || fail archive "the archive ($src/binlog) does not hold $first, where $dump starts"
paths=()
for f in "${binlogs[@]}"; do paths+=("$src/binlog/$f"); done
gt=$("$here/check_gtids.sh" "$src/binlog" --from "$first" 2>&1)
echo "$gt" | tail -n 1 | grep -qx PASS || fail archive "check_gtids.sh: $(echo "$gt" | grep -E '^PROBLEM|^FAIL' | head -n 3 | tr '\n' ' ')"
newest=${binlogs[${#binlogs[@]} - 1]}
start0=""
for f in "${files[@]}"; do
	start0=$(hsb_gtid_min "$start0" "$(jq -r --arg f "$f" '.files[$f].gtid' "$m")")
done
binlog_text() { # mariadb-binlog's headers (no row bodies, no row events' SQL), extra options first
	TZ=UTC mariadb-binlog --skip-gtid-strict-mode --base64-output=decode-rows --skip-annotate-row-events "$@" 2>>"$work/binlog.err"
}
covered=$(binlog_text --start-datetime="$t_sql" "${paths[@]}" | grep -m 1 -E "$HSB_GTID_HEADER_ERE")
if [ -z "$covered" ]; then
	# an idle server: the newest position the archive holds, from every file from the dump's on (a domain may
	# appear only in an older file) and the newest file's Gtid list (after a rotation with nothing since, the newest
	# file holds no GTID event), and the dump's own start
	last_archived=$(hsb_gtid_merge "$(binlog_text "${paths[@]}" | hsb_gtids_last)" "$(binlog_text "$src/binlog/$newest" | hsb_gtid_list_first)")
	last_archived=$(hsb_gtid_merge "$last_archived" "$start0")
	server_pos=""
	[ "$from" = disk ] && server_pos=$(hsb_mariadb --batch --skip-column-names -e 'SELECT @@gtid_binlog_pos' 2>/dev/null)
	if [ -n "$server_pos" ] && [ -n "$last_archived" ] && hsb_gtid_le "$server_pos" "$last_archived"; then
		covered="idle: the archive holds the server's newest transaction ($last_archived)"
	else
		fail archive "the archive ends before $t_iso (its newest file $newest ends at ${last_archived:-?}): no transaction after the target"
	fi
fi
step archive true "${#binlogs[@]} file(s) $first .. $newest, $(echo "$gt" | grep '^domain' | tr '\n' ' ')"

# --- the scratch server ---

sock=$work/mysqld.sock
scratch_sql() { # statements on stdin, or -e
	mariadb --no-defaults --protocol=SOCKET --socket="$sock" -uroot --batch --skip-column-names --max-allowed-packet=1G "$@"
}

start_scratch() {
	local data=$work/data user_opt=()
	mkdir -p "$data"
	[ "$(id -u)" = 0 ] && user_opt=(--user=root)
	mariadb-install-db --no-defaults --datadir="$data" "${user_opt[@]}" --auth-root-authentication-method=normal \
		--skip-test-db --skip-name-resolve >"$work/install.log" 2>&1 ||
		fail load "mariadb-install-db: $(tail -n 3 "$work/install.log" | tr '\n' ' ')"
	mariadbd --no-defaults --datadir="$data" "${user_opt[@]}" --socket="$sock" --pid-file="$work/mysqld.pid" \
		--skip-networking --skip-log-bin --log-error="$work/mysqld.err" --skip-name-resolve \
		--innodb-buffer-pool-size="${RESTORE_BUFFER_POOL_MB}M" --innodb-log-file-size=512M \
		--innodb-flush-log-at-trx-commit=0 --innodb-doublewrite=0 --max-allowed-packet=1G \
		--event-scheduler=OFF --character-set-server=utf8mb4 --collation-server=utf8mb4_general_ci \
		--log-bin-trust-function-creators=1 >/dev/null 2>&1 &
	scratch_pid=$!
	for _ in $(seq 120); do
		scratch_sql -e 'SELECT 1' >/dev/null 2>&1 && return 0
		kill -0 "$scratch_pid" 2>/dev/null || break
		sleep 1
	done
	fail load "the scratch server did not start: $(tail -n 5 "$work/mysqld.err" 2>/dev/null | tr '\n' ' ')"
}

# --- 4. load ---

start_scratch
# while the scratch server runs: below RESTORE_FLOOR_MB free in RESTORE_DIR, it is stopped (its load or replay then
# fails), so a restore never fills the disk the live database may share
(
	while sleep "${HSB_SPACE_WATCH_S:-5}"; do
		f=$(df -Pm "$RESTORE_DIR" 2>/dev/null | awk 'NR == 2 { print $4 }')
		if [ -n "$f" ] && [ "$f" -lt "$RESTORE_FLOOR_MB" ]; then
			echo "only $f MB free in $RESTORE_DIR (RESTORE_FLOOR_MB $RESTORE_FLOOR_MB): the scratch server was stopped" >"$work/space.low"
			kill -KILL "$scratch_pid" 2>/dev/null
			exit 0
		fi
	done
) &
watch_pid=$!
for f in "${files[@]}"; do
	zstd -dc "$d/$f" | scratch_sql >"$work/load.out" 2>&1 || fail load "$f: $(head -c 400 "$work/load.out")"
done
step load true "${#files[@]} file(s) loaded into the scratch server"

# --- 5. the target's position ---

: >"$work/binlog.err"
reached=$(binlog_text --start-position="$start0" --stop-datetime="$t_sql" "${paths[@]}" | hsb_gtids_last)
target=$(hsb_gtid_merge "$start0" "$reached")
put target_gtid "$(jq -cn --arg g "$target" '$g')"
step target true "$t_iso is GTID $target (the dump starts at $start0)"

# --- the replay ---

# Replays every schema of every dump file into the scratch server, from `start` (or, with "file", each file's own
# GTID) to `stop`, one mariadb-binlog per schema (--database). A replay must reach `stop` in every domain that moved:
# checked by a header read of the same range without the schema filter (a GTID event is printed whatever its
# schema, but a schema with nothing near the end must not look short). Exit 1 with the reason in $work/replay.why.
# After a refusal: DDL in the range that names a table of another of the dump's schemas than its session's default
# one is replayed by the wrong pass, out of order with that table's rows (hot-patch-ops.md 12.5.1), so the refusal
# says nothing about the backups. Marks the run inconclusive and names the statements in replay.why.
cross_schema_ddl() { # start stop
	local found
	found=$(binlog_text --start-position="$1" --stop-position="$2" "${paths[@]}" | hsb_cross_schema_ddl "$(jq -r '.schemas | join(" ")' "$m")" | head -n 3)
	[ -n "$found" ] || return 0
	inconclusive=true
	{
		echo -n "inconclusive: the range holds DDL on another schema's table than its session's (replayed one schema at a time, so out of order): "
		echo "$found" | awk -F'\t' '{ printf "%s%s (use %s): %s", (NR > 1 ? "; " : ""), $1, $2, $3 }'
		echo -n "; the refusal: "
		head -c 300 "$work/replay.out"
	} >"$work/replay.why.new" && mv "$work/replay.why.new" "$work/replay.why"
}

declare -A reach_cache=()
reach=""
reach_of() { # start stop: sets $reach, the last GTID of each domain mariadb-binlog reads in that range (cached)
	local key="$1|$2|${#paths[@]}"
	if [ -z "${reach_cache[$key]+x}" ]; then
		reach_cache[$key]=$(binlog_text --start-position="$1" --stop-position="$2" "${paths[@]}" | hsb_gtids_last)
	fi
	reach=${reach_cache[$key]}
}
replay() { # step name, start ("file" or a list), stop
	local name=$1 start=$2 stop=$3 f s from_g need got rc
	for f in "${files[@]}"; do
		from_g=$start
		[ "$start" = file ] && from_g=$(jq -r --arg f "$f" '.files[$f].gtid' "$m")
		need=$(hsb_gtid_ahead "$from_g" "$stop")
		[ -n "$need" ] || continue # nothing happened in between
		reach_of "$from_g" "$stop"
		got=$reach
		if ! hsb_gtid_le "$need" "$got"; then
			echo "$name: the archive from $from_g reaches ${got:-nothing}, not $need: $(tail -c 300 "$work/binlog.err")" >"$work/replay.why"
			return 1
		fi
		for s in $(jq -r --arg f "$f" '.files[$f].schemas[]' "$m"); do
			hsb_is_name "$s" || { echo "odd schema [$s] in MANIFEST.json" >"$work/replay.why"; return 1; }
			TZ=UTC mariadb-binlog --skip-gtid-strict-mode --database="$s" --start-position="$from_g" --stop-position="$stop" \
				"${paths[@]}" 2>"$work/replay.err" | scratch_sql >"$work/replay.out" 2>&1
			rc=("${PIPESTATUS[@]}")
			if [ "${rc[1]}" != 0 ]; then
				echo "$s from $from_g to $stop: the scratch server refused it: $(head -c 400 "$work/replay.out")" >"$work/replay.why"
				[ -s "$work/space.low" ] || cross_schema_ddl "$from_g" "$stop"
				return 1
			fi
			# a read error after the stop (the newest file is being written) is harmless; any other error is not
			if [ "${rc[0]}" != 0 ] && grep -v -E "read error|Could not read entry|Error in Log_event::read_log_event|^$" "$work/replay.err" | grep -q .; then
				echo "$s from $from_g to $stop: mariadb-binlog: $(head -c 300 "$work/replay.err")" >"$work/replay.why"
				return 1
			fi
		done
	done
	return 0
}

# --- 6-8. to the checksum point, the checksums, to the target ---

cs_gtid=$(jq -r '.checksums.gtid // ""' "$m")
cs_ok=$(jq -r '(.checksums.consistent == true) and ((.checksums.error // "") == "") and ((.checksums.tables // {}) | length > 0)' "$m")
if [ -n "$cs_gtid" ] && [ "$cs_ok" = true ] && hsb_gtid_le "$cs_gtid" "$target"; then
	replay replay_checksum_point file "$cs_gtid" || fail replay_checksum_point "$(cat "$work/replay.why")"
	step replay_checksum_point true "every schema from its own file's GTID to $cs_gtid"
	# A table with FLOAT or DOUBLE columns cannot match: the dump writes those values as text that does not give the
	# same binary value back (1234.5678 is dumped as 1234.57), and CHECKSUM TABLE reads the stored bytes. Such tables
	# (character_data's x, y, z, heading) are left out here; the live comparison's row checksums, which read the values
	# as text on both sides, still cover them.
	cs_in=$(jq -r '.checksums.tables | keys | map("'"'"'" + . + "'"'"'") | join(",")' "$m")
	inexact=$(scratch_sql -e "SELECT DISTINCT CONCAT(TABLE_SCHEMA, '.', TABLE_NAME) FROM information_schema.COLUMNS
		WHERE DATA_TYPE IN ('float', 'double') AND CONCAT(TABLE_SCHEMA, '.', TABLE_NAME) IN ($cs_in)" 2>&1) ||
		fail checksums "the checksummed tables' columns: $inexact"
	cs_tables=$(jq -c --arg skip "$inexact" '($skip | split("\n") | map(select(length > 0))) as $s |
		.checksums.tables | with_entries(select(.key as $k | $s | index($k) | not))' "$m")
	skipped=$(echo "$inexact" | grep -v '^$' | paste -sd, - | sed 's/,/, /g')
	if [ "$cs_tables" = "{}" ]; then
		step checksums null "every checksummed table has FLOAT or DOUBLE columns, which the dump's text does not give back exactly ($skipped)"
	else
		cs_list=$(echo "$cs_tables" | jq -r 'keys | map(split(".") | map("`" + . + "`") | join(".")) | join(", ")')
		sums=$(scratch_sql -e "CHECKSUM TABLE $cs_list" 2>&1) ||
			fail checksums "CHECKSUM TABLE: $sums"
		mism=$(echo "$cs_tables" | jq -r --arg got "$sums" '
			($got | split("\n") | map(select(length > 0) | split("\t")) | map({(.[0]): (.[1] | tonumber? // null)}) | add // {}) as $g |
			to_entries | map(select($g[.key] != .value) | "\(.key): restored \($g[.key]), dump \(.value)") | join("; ")')
		[ -z "$mism" ] || fail checksums "$mism"
		step checksums true "$(echo "$cs_tables" | jq -r 'keys | join(", ")') equal at $cs_gtid${skipped:+; not compared (FLOAT or DOUBLE columns, inexact in the dump text): $skipped}"
	fi
	replay replay_target "$cs_gtid" "$target" || fail replay_target "$(cat "$work/replay.why")"
	step replay_target true "every schema from $cs_gtid to $target"
else
	why="the dump's checksums were not taken consistently"
	[ -z "$cs_gtid" ] && why="the dump has no checksums"
	[ -n "$cs_gtid" ] && [ "$cs_ok" = true ] && why="the checksum point $cs_gtid is after the target"
	replay replay_target file "$target" || fail replay_target "$(cat "$work/replay.why")"
	step replay_target true "every schema from its own file's GTID to $target"
	step checksums null "$why"
fi

# --- 9. tables ---

schemas=$(jq -r '.schemas | join(" ")' "$m")
in_list=$(for s in $schemas; do hsb_is_name "$s" && printf "'%s'," "$s"; done | sed 's/,$//')
tables_sql="SELECT CONCAT(TABLE_SCHEMA, '.', TABLE_NAME) FROM information_schema.TABLES WHERE TABLE_SCHEMA IN ($in_list) AND TABLE_TYPE = 'BASE TABLE'"
restored_tables=$(scratch_sql -e "$tables_sql ORDER BY 1" 2>&1) || fail tables "$restored_tables"
live_ok=1
live_tables=$(hsb_mariadb --batch --skip-column-names -e "$tables_sql AND CREATE_TIME IS NOT NULL AND UNIX_TIMESTAMP(CREATE_TIME) <= $t_epoch ORDER BY 1" 2>"$work/live.err") || live_ok=0
required="$PLAYER_SCHEMA.account"
for t in $CHECKSUM_TABLES $RESTORE_COUNT_TABLES; do required="$required $PLAYER_SCHEMA.$t"; done
required="$required $LOGS_SCHEMA.hs_audit_log"
# For historical restores use the schema recorded at dump time, even after a rollback.
if jq -e '.files | has("content.sql.zst")' "$m" >/dev/null; then
	content=$(jq -r '.files."content.sql.zst".schemas[0] // ""' "$m")
	hsb_is_name "$content" || fail tables "invalid content schema in MANIFEST.json"
	required="$required $content.items"
elif [ "$recorded" = true ] && [ "$CONTENT_SCHEMA" != "$PLAYER_SCHEMA" ] && [ "$CONTENT_SCHEMA" != "$LOGS_SCHEMA" ]; then
	fail tables "the current split requires content.sql.zst"
fi
missing=""
for t in $required $([ "$live_ok" = 1 ] && echo "$live_tables"); do
	grep -qxF "$t" <<<"$restored_tables" || missing="$missing $t"
done
missing=$(echo "$missing" | tr ' ' '\n' | sed '/^$/d' | sort -u | tr '\n' ' ' | sed 's/ $//')
[ -z "$missing" ] || fail tables "missing in the restored copy: $missing"
if [ "$live_ok" = 1 ]; then
	step tables true "$(wc -l <<<"$restored_tables" | tr -d ' ') tables; all $(wc -l <<<"$live_tables" | tr -d ' ') the live server had at the target are there"
else
	step tables true "the live server's list could not be read ($(head -c 200 "$work/live.err")): the required tables are there"
fi

# --- 10. counts ---

count_tables=""
for t in $RESTORE_COUNT_TABLES; do count_tables="$count_tables $PLAYER_SCHEMA.$t"; done
count_tables="$count_tables $LOGS_SCHEMA.hs_audit_log"
counts='{}'
problems=""
for t in $count_tables; do
	q="SELECT COUNT(*) FROM $(hsb_ident "${t%%.*}").$(hsb_ident "${t#*.}")"
	r=$(scratch_sql -e "$q" 2>&1) || fail counts "$t: $r"
	l=$(hsb_mariadb --batch --skip-column-names -e "$q" 2>/dev/null) || l=""
	counts=$(jq -c --arg t "$t" --argjson r "$r" --arg l "$l" '. + {($t): {at_target: $r, live_now: ($l | tonumber? // null)}}' <<<"$counts")
	if [ -n "$l" ] && ! hsb_count_in_range "$r" "$l"; then
		problems="$problems $t: $r at the target, $l live now;"
	fi
done
put counts "$counts"
[ -z "$problems" ] || fail counts "out of the expected range (RESTORE_COUNT_SLACK_ROWS $RESTORE_COUNT_SLACK_ROWS, RESTORE_COUNT_SLACK_PCT $RESTORE_COUNT_SLACK_PCT):$problems"
step counts true "$(jq -r 'to_entries | map("\(.key) \(.value.at_target)") | join(", ")' <<<"$counts")"

# --- 11. the audit chain ---

av=$(hsb_audit_verify_sql "$LOGS_SCHEMA" | scratch_sql 2>&1) || fail audit "the check did not run: $(head -c 300 <<<"$av")"
av=$(tail -n 1 <<<"$av")
IFS=$'\t' read -r a_checked a_head a_problem <<<"$av"
hsb_is_uint "${a_checked:-x}" || fail audit "odd answer [$av]"
put audit "$(jq -cn --argjson c "$a_checked" --argjson h "${a_head:-0}" --arg p "${a_problem:-}" '{checked: $c, head_seq: $h} + (if $p == "" then {} else {problem: $p} end)')"
[ -z "${a_problem:-}" ] || fail audit "$a_problem"
step audit true "$a_checked sealed row(s), the chain holds to seal_seq $a_head"

# --- 12. the live server ---

if [ "$from" != disk ] || [ "$live" != 1 ]; then
	step live null "$([ "$from" != disk ] && echo "restored from $from: the live server is newer than this copy" || echo "RESTORE_LIVE=0")"
	finish 1
fi
[ "$live_ok" = 1 ] || fail live "the live server cannot be read: $(head -c 200 "$work/live.err")"
# the columns of the checksummed tables, then one consistent snapshot: position, counts, row checksums
q="SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ; START TRANSACTION WITH CONSISTENT SNAPSHOT; SHOW STATUS LIKE 'Binlog_snapshot_%';"
rowsum_q=()
for t in $CHECKSUM_TABLES; do
	cols=$(hsb_mariadb --batch --skip-column-names -e "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = '$PLAYER_SCHEMA' AND TABLE_NAME = '$t' ORDER BY ORDINAL_POSITION" 2>&1) ||
		fail live "columns of $t: $cols"
	mapfile -t colarr <<<"$cols"
	rowsum_q+=("$(hsb_rowsum_sql "$PLAYER_SCHEMA" "$t" "${colarr[@]}")")
	q="$q SELECT 'sum', '$PLAYER_SCHEMA.$t', x.* FROM (${rowsum_q[${#rowsum_q[@]} - 1]}) x;"
done
for t in $count_tables; do
	q="$q SELECT 'count', '$t', COUNT(*) FROM $(hsb_ident "${t%%.*}").$(hsb_ident "${t#*.}");"
done
q="$q SELECT 'in_transaction', @@in_transaction; COMMIT;"
snap=$(hsb_mariadb --batch --skip-column-names -e "$q" 2>&1) || fail live "the snapshot: $(head -c 300 <<<"$snap")"
s_file=$(awk -F'\t' '$1 == "Binlog_snapshot_file" { print $2 }' <<<"$snap")
s_pos=$(awk -F'\t' '$1 == "Binlog_snapshot_position" { print $2 }' <<<"$snap")
[ "$(awk -F'\t' '$1 == "in_transaction" { print $2 }' <<<"$snap")" = 1 ] || fail live "the snapshot's transaction did not hold"
[[ "$s_file" =~ ^[A-Za-z0-9_.-]+$ ]] && hsb_is_uint "$s_pos" || fail live "no binary log position in the snapshot [$s_file $s_pos]"
s_gtid=$(hsb_mariadb --batch --skip-column-names -e "SELECT BINLOG_GTID_POS('$s_file', $s_pos)" 2>&1) || fail live "BINLOG_GTID_POS: $s_gtid"
s_gtid=$(hsb_gtid_norm "$s_gtid")
[ -n "$s_gtid" ] || fail live "no GTID for $s_file:$s_pos"
live_now_tables=$(hsb_mariadb --batch --skip-column-names -e "$tables_sql ORDER BY 1" 2>&1) || fail live "tables: $live_now_tables"
put live_gtid "$(jq -cn --arg g "$s_gtid" '$g')"

# the archive must reach the snapshot: its file at least that long, or a later file
reached_s=0
for _ in $(seq "$RESTORE_LIVE_WAIT_S"); do
	if [ -f "$src/binlog/$s_file" ] && [ "$(hsb_size "$src/binlog/$s_file")" -ge "$s_pos" ]; then
		reached_s=1
		break
	fi
	if [ -n "$(hsb_binlog_files_from "$src/binlog" | awk -v f="$s_file" -F. 'BEGIN { split(f, a, "."); n = a[length(a)] + 0 } $NF + 0 > n')" ]; then
		reached_s=1
		break
	fi
	sleep 1
done
[ "$reached_s" = 1 ] || fail live "the archive did not reach $s_file:$s_pos within $RESTORE_LIVE_WAIT_S s (is the stream running?)"
mapfile -t binlogs < <(hsb_binlog_files_from "$src/binlog" "$first")
paths=()
for f in "${binlogs[@]}"; do paths+=("$src/binlog/$f"); done
replay replay_live "$target" "$s_gtid" || fail live "replay to the snapshot: $(cat "$work/replay.why")"

problems=""
i=0
for t in $CHECKSUM_TABLES; do
	got=$(scratch_sql -e "${rowsum_q[$i]}" 2>&1 | tr '\t' ' ')
	want=$(awk -F'\t' -v t="$PLAYER_SCHEMA.$t" '$1 == "sum" && $2 == t { print $3 " " $4 }' <<<"$snap")
	[ "$got" = "$want" ] || problems="$problems $PLAYER_SCHEMA.$t row checksum: restored [$got], live [$want];"
	i=$((i + 1))
done
live_counts='{}'
for t in $count_tables; do
	got=$(scratch_sql -e "SELECT COUNT(*) FROM $(hsb_ident "${t%%.*}").$(hsb_ident "${t#*.}")" 2>&1)
	want=$(awk -F'\t' -v t="$t" '$1 == "count" && $2 == t { print $3 }' <<<"$snap")
	live_counts=$(jq -c --arg t "$t" --arg g "$got" --arg w "$want" '. + {($t): {restored: ($g | tonumber? // $g), live: ($w | tonumber? // $w)}}' <<<"$live_counts")
	[ "$got" = "$want" ] || problems="$problems $t: restored $got, live $want;"
done
restored_now=$(scratch_sql -e "$tables_sql ORDER BY 1" 2>&1)
only_live=$(comm -13 <(sort <<<"$restored_now") <(sort <<<"$live_now_tables") | tr '\n' ' ' | sed 's/ $//')
only_restored=$(comm -23 <(sort <<<"$restored_now") <(sort <<<"$live_now_tables") | tr '\n' ' ' | sed 's/ $//')
[ -z "$only_live" ] || problems="$problems tables only live: $only_live;"
[ -z "$only_restored" ] || problems="$problems tables only restored: $only_restored;"
put live "$(jq -cn --arg g "$s_gtid" --arg f "$s_file" --argjson p "$s_pos" --argjson c "$live_counts" '{gtid: $g, binlog_file: $f, binlog_pos: $p, counts: $c}')"
[ -z "$problems" ] || fail live "at the live snapshot $s_gtid:$problems"
step live true "replayed on to the live snapshot $s_gtid: $(echo "$CHECKSUM_TABLES" | wc -w | tr -d ' ') row checksum(s), $(echo "$count_tables" | wc -w | tr -d ' ') count(s) and $(wc -l <<<"$restored_now" | tr -d ' ') tables equal"
finish 1
