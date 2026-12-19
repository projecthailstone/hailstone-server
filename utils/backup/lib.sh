#!/bin/bash
# Shared by the backup container's scripts (docs/server/hot-patch-ops.md 12.3 and 12.3.1, slice D5-10). Sourced,
# never run. Needs bash, mariadb (client), jq, flock, df.
#
# The configuration is a KEY=value file (HS_BACKUP_CONF, default /etc/hs-backup/backup.conf), read line by line:
# never sourced, so nothing in it runs. Every key has a default below; backup.conf.example documents them.

HS_BACKUP_CONF=${HS_BACKUP_CONF:-/etc/hs-backup/backup.conf}
# ssh's settings for the LAN target, written by hs-backupd (ssh takes ~/.ssh from /etc/passwd, not $HOME, so the file
# is named with -F)
HSB_SSH_CONFIG=${HSB_SSH_CONFIG:-/run/hs-backup/ssh/config}

# --- Configuration ---

# The keys and their defaults. A key the file does not set, and the environment does not set either, keeps these.
hsb_defaults() {
	: "${BACKUP_DIR:=/backup}"
	: "${DB_HOST:=hailstorm-db}"
	: "${DB_PORT:=3306}"
	: "${DB_DEFAULTS_FILE:=/etc/hs-backup/secrets/db.cnf}"
	: "${PLAYER_SCHEMA:=peq}"
	: "${LOGS_SCHEMA:=peq_logs}"
	: "${CONTENT_SCHEMA:=peq}"
	: "${RUNTIME_SCHEMA:=peq_runtime}"
	: "${RUNS_SCHEMA:=}"
	: "${BINLOG_SERVER_ID:=900}"
	: "${BINLOG_KEEP_DAYS:=35}"
	: "${STREAM_STATUS_S:=60}"
	: "${DUMP_AT:=04:00}"
	: "${DUMP_KEEP_DAILY:=7}"
	: "${DUMP_KEEP_WEEKLY:=5}"
	: "${DUMP_KEEP_MONTHLY:=12}"
	: "${RUNTIME_KEEP_DAYS:=7}"
	: "${MIN_FREE_MB:=10240}"
	: "${LAN_METHOD:=none}"
	: "${LAN_TARGET:=}"
	: "${LAN_EVERY_S:=300}"
	: "${LAN_SSH_KEY:=/etc/hs-backup/secrets/id_lan}"
	: "${LAN_KNOWN_HOSTS:=/etc/hs-backup/secrets/known_hosts}"
	: "${LAN_MAX_DELETE:=500}"
	: "${RESTIC_PASSWORD_FILE:=/etc/hs-backup/secrets/restic.pass}"
	: "${RESTIC_HOST:=hailstorm-backup}"
	: "${RESTIC_KEEP_WITHIN:=2d}"
	: "${RESTIC_PRUNE_DAYS:=7}"
	: "${REQUEST_POLL_S:=15}"
	: "${RUNS_KEEP_DAYS:=400}"
	: "${ARCHIVE_COALESCE_S:=3600}"
	: "${LAN_TRUST_HOST:=}"
	: "${CHECKSUM_TABLES:=account character_data}"
	# the restore test (restore_test.sh, slice D5-11)
	: "${RESTORE_DIR:=/var/tmp/hs-restore}"
	: "${RESTORE_MINUTES_AGO:=10}"
	: "${RESTORE_WEEKDAY:=7}"
	: "${RESTORE_AT:=05:00}"
	: "${RESTORE_LAN_EVERY_WEEKS:=4}"
	: "${RESTORE_LIVE:=1}"
	: "${RESTORE_LIVE_WAIT_S:=120}"
	: "${RESTORE_BUFFER_POOL_MB:=512}"
	: "${RESTORE_MIN_FREE_MB:=4096}"
	: "${RESTORE_FREE_FACTOR:=15}"
	: "${RESTORE_FLOOR_MB:=2048}"
	: "${RESTORE_COUNT_TABLES:=character_data inventory character_currency}"
	: "${RESTORE_COUNT_SLACK_PCT:=5}"
	: "${RESTORE_COUNT_SLACK_ROWS:=1000}"
	[ -n "$RUNS_SCHEMA" ] || RUNS_SCHEMA=$PLAYER_SCHEMA
}

HSB_KEYS="BACKUP_DIR DB_HOST DB_PORT DB_DEFAULTS_FILE PLAYER_SCHEMA LOGS_SCHEMA CONTENT_SCHEMA RUNTIME_SCHEMA RUNS_SCHEMA
BINLOG_SERVER_ID BINLOG_KEEP_DAYS STREAM_STATUS_S DUMP_AT DUMP_KEEP_DAILY DUMP_KEEP_WEEKLY DUMP_KEEP_MONTHLY
RUNTIME_KEEP_DAYS MIN_FREE_MB LAN_METHOD LAN_TARGET LAN_EVERY_S LAN_SSH_KEY LAN_KNOWN_HOSTS LAN_MAX_DELETE
RESTIC_PASSWORD_FILE RESTIC_HOST RESTIC_KEEP_WITHIN RESTIC_PRUNE_DAYS REQUEST_POLL_S RUNS_KEEP_DAYS ARCHIVE_COALESCE_S
LAN_TRUST_HOST CHECKSUM_TABLES RESTORE_DIR RESTORE_MINUTES_AGO RESTORE_WEEKDAY RESTORE_AT RESTORE_LAN_EVERY_WEEKS RESTORE_LIVE RESTORE_LIVE_WAIT_S
RESTORE_BUFFER_POOL_MB RESTORE_MIN_FREE_MB RESTORE_FREE_FACTOR RESTORE_FLOOR_MB RESTORE_COUNT_TABLES RESTORE_COUNT_SLACK_PCT
RESTORE_COUNT_SLACK_ROWS"

# Reads $1 (default HS_BACKUP_CONF): KEY=value lines, '#' comments, optional quotes around the value. An unknown key
# is an error (a typo must not fall back to a default silently). The environment wins over the file, so a script or a
# test can override one key.
hsb_load_config() {
	local file=${1:-$HS_BACKUP_CONF} line key value n=0
	if [ -f "$file" ]; then
		while IFS= read -r line || [ -n "$line" ]; do
			n=$((n + 1))
			line=${line%$'\r'}
			case "$line" in '' | '#'* | [[:space:]]'#'*) continue ;; esac
			if [[ ! "$line" =~ ^[[:space:]]*([A-Z_][A-Z0-9_]*)[[:space:]]*=[[:space:]]*(.*)$ ]]; then
				hsb_log config "ERROR $file:$n: not KEY=value"
				return 1
			fi
			key=${BASH_REMATCH[1]}
			value=${BASH_REMATCH[2]}
			value=${value%"${value##*[![:space:]]}"}
			if [[ "$value" =~ ^\"(.*)\"$ ]] || [[ "$value" =~ ^\'(.*)\'$ ]]; then
				value=${BASH_REMATCH[1]}
			fi
			case " $(echo $HSB_KEYS) " in
			*" $key "*) ;;
			*)
				hsb_log config "ERROR $file:$n: unknown key $key"
				return 1
				;;
			esac
			# the environment wins
			if [ -z "${!key+x}" ]; then
				printf -v "$key" '%s' "$value"
			fi
		done <"$file"
	fi
	hsb_defaults
	hsb_check_config
}

hsb_is_uint() { [[ "$1" =~ ^[0-9]+$ ]]; }
hsb_is_name() { [[ "$1" =~ ^[A-Za-z0-9_]+$ ]]; }

# The values that go into SQL, paths and schedules are checked once here.
hsb_check_config() {
	local k
	for k in DB_PORT BINLOG_SERVER_ID BINLOG_KEEP_DAYS STREAM_STATUS_S DUMP_KEEP_DAILY DUMP_KEEP_WEEKLY \
		DUMP_KEEP_MONTHLY RUNTIME_KEEP_DAYS MIN_FREE_MB LAN_EVERY_S LAN_MAX_DELETE RESTIC_PRUNE_DAYS REQUEST_POLL_S \
		RUNS_KEEP_DAYS ARCHIVE_COALESCE_S RESTORE_MINUTES_AGO RESTORE_LAN_EVERY_WEEKS RESTORE_LIVE_WAIT_S RESTORE_BUFFER_POOL_MB RESTORE_MIN_FREE_MB \
		RESTORE_FREE_FACTOR RESTORE_FLOOR_MB RESTORE_COUNT_SLACK_PCT RESTORE_COUNT_SLACK_ROWS; do
		hsb_is_uint "${!k}" || { hsb_log config "ERROR $k must be a whole number, not [${!k}]"; return 1; }
	done
	for k in PLAYER_SCHEMA LOGS_SCHEMA CONTENT_SCHEMA RUNS_SCHEMA; do
		hsb_is_name "${!k}" || { hsb_log config "ERROR $k must be a schema name, not [${!k}]"; return 1; }
	done
	# runtime may be empty: no runtime schema of its own (an unsplit server)
	[ -z "$RUNTIME_SCHEMA" ] || hsb_is_name "$RUNTIME_SCHEMA" || { hsb_log config "ERROR RUNTIME_SCHEMA [$RUNTIME_SCHEMA]"; return 1; }
	[[ "$DUMP_AT" =~ ^([01][0-9]|2[0-3]):[0-5][0-9]$ ]] || { hsb_log config "ERROR DUMP_AT must be HH:MM, not [$DUMP_AT]"; return 1; }
	[[ "$RESTIC_KEEP_WITHIN" =~ ^[0-9]+[ymwdh]$ ]] || { hsb_log config "ERROR RESTIC_KEEP_WITHIN [$RESTIC_KEEP_WITHIN]"; return 1; }
	[ "$BINLOG_SERVER_ID" -gt 0 ] || { hsb_log config "ERROR BINLOG_SERVER_ID must not be 0"; return 1; }
	case "$BACKUP_DIR" in /*) ;; *) hsb_log config "ERROR BACKUP_DIR must be absolute"; return 1 ;; esac
	case "$LAN_METHOD" in
	none) ;;
	rsync | restic)
		[ -n "$LAN_TARGET" ] || { hsb_log config "ERROR LAN_METHOD=$LAN_METHOD needs LAN_TARGET"; return 1; }
		;;
	*)
		hsb_log config "ERROR LAN_METHOD is none, rsync or restic (no cloud target: owner answer 4.28/4.29), not [$LAN_METHOD]"
		return 1
		;;
	esac
	for k in $CHECKSUM_TABLES $RESTORE_COUNT_TABLES; do
		hsb_is_name "$k" || { hsb_log config "ERROR CHECKSUM_TABLES/RESTORE_COUNT_TABLES: [$k] is not a table name"; return 1; }
	done
	[[ "$RESTORE_WEEKDAY" =~ ^[0-7]$ ]] || { hsb_log config "ERROR RESTORE_WEEKDAY is 1 (Monday) to 7 (Sunday), or 0 for never, not [$RESTORE_WEEKDAY]"; return 1; }
	[[ "$RESTORE_AT" =~ ^([01][0-9]|2[0-3]):[0-5][0-9]$ ]] || { hsb_log config "ERROR RESTORE_AT must be HH:MM, not [$RESTORE_AT]"; return 1; }
	[[ "$RESTORE_LIVE" =~ ^[01]$ ]] || { hsb_log config "ERROR RESTORE_LIVE is 0 or 1, not [$RESTORE_LIVE]"; return 1; }
	case "$RESTORE_DIR" in /?*) ;; *) hsb_log config "ERROR RESTORE_DIR must be absolute"; return 1 ;; esac
	case "$RESTORE_DIR/" in "$BACKUP_DIR"/*) hsb_log config "ERROR RESTORE_DIR must not be on the backup disk (BACKUP_DIR)"; return 1 ;; esac
	[ -z "$LAN_TRUST_HOST" ] || [[ "$LAN_TRUST_HOST" =~ ^[A-Za-z0-9.:_-]+$ ]] ||
		{ hsb_log config "ERROR LAN_TRUST_HOST [$LAN_TRUST_HOST]"; return 1; }
	# a LAN copy only (owner answer 4.28/4.29). The cloud back ends restic knows are refused outright; a target on
	# another machine (rest:, sftp:, rsync's host:path) must name a LAN host: hsb_host_is_lan, or LAN_TRUST_HOST
	case "$LAN_TARGET" in
	s3:* | b2:* | azure:* | gs:* | swift:* | rclone:*)
		hsb_log config "ERROR LAN_TARGET [$LAN_TARGET] is a cloud repository: the backups stay on the LAN (owner answer 4.28/4.29)"
		return 1
		;;
	esac
	local host
	host=$(hsb_lan_host "$LAN_TARGET")
	if [ -n "$host" ] && [ "$host" != "$LAN_TRUST_HOST" ] && ! hsb_host_is_lan "$host"; then
		hsb_log config "ERROR LAN_TARGET [$LAN_TARGET]: $host is not a LAN address (a private IP, a name without a dot, or .lan/.local/.home/.internal/.home.arpa). Set LAN_TRUST_HOST=$host if it is a machine on this LAN (owner answer 4.28/4.29: no cloud)"
		return 1
	fi
	return 0
}

# The host a LAN target names (empty for a folder): rest:http(s)://[user[:pw]@]host[:port]/..., sftp:[user@]host:/path,
# sftp://[user@]host[:port]/path, rsync's [user@]host:path. An IPv6 address keeps its brackets off.
hsb_lan_host() {
	local t=$1 h
	case "$t" in
	'' | /* | local:*) return 0 ;;
	rest:*) h=${t#rest:}; h=${h#*://}; h=${h%%/*}; h=${h##*@} ;;
	sftp://*) h=${t#sftp://}; h=${h%%/*}; h=${h##*@} ;;
	sftp:*) h=${t#sftp:}; h=${h##*@}; [[ "$h" == \[* ]] && { h=${h%%]*}; echo "${h#[}"; return 0; }; h=${h%%:*} ;;
	*:*) h=${t%%:*}; h=${h##*@} ;;
	*) return 0 ;;
	esac
	# a port, and IPv6 brackets
	if [[ "$h" == \[* ]]; then
		h=${h%%]*}
		h=${h#[}
	else
		h=${h%%:*}
	fi
	echo "$h"
}

# A host on the LAN: localhost, 127/8, 10/8, 172.16/12, 192.168/16, 169.254/16, an IPv6 ::1, fc00::/7 or fe80::/10,
# a name without a dot (resolved on the LAN), or a name ending .lan, .local, .home, .internal, .home.arpa.
hsb_host_is_lan() {
	local h=${1,,} a b
	case "$h" in
	'') return 1 ;;
	localhost | ::1 | *.lan | *.local | *.home | *.internal | *.home.arpa) return 0 ;;
	fc* | fd* | fe8* | fe9* | fea* | feb*) [[ "$h" == *:* ]] && return 0 ;;
	esac
	if [[ "$h" =~ ^([0-9]+)\.([0-9]+)\.[0-9]+\.[0-9]+$ ]]; then
		a=${BASH_REMATCH[1]}
		b=${BASH_REMATCH[2]}
		[ "$a" = 10 ] || [ "$a" = 127 ] && return 0
		[ "$a" = 192 ] && [ "$b" = 168 ] && return 0
		[ "$a" = 169 ] && [ "$b" = 254 ] && return 0
		[ "$a" = 172 ] && [ "$b" -ge 16 ] && [ "$b" -le 31 ] && return 0
		return 1
	fi
	[[ "$h" == *.* || "$h" == *:* ]] && return 1
	return 0
}

# --- Logging ---

hsb_log() {
	local what=$1
	shift
	printf '%s hs-backup %s: %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$what" "$*"
}

# --- The backup disk ---

HSB_MARKER=.hs-backup-volume

# The disk is the one meant for backups: the marker file `hs-backup.sh init-volume` writes on it. Without it the mount
# point is an empty folder on the root disk (the SSD not mounted), and nothing is written there.
hsb_check_volume() {
	if [ ! -f "$BACKUP_DIR/$HSB_MARKER" ]; then
		hsb_log volume "ERROR $BACKUP_DIR/$HSB_MARKER is missing: the backup disk is not mounted (or not initialised: hs-backup.sh init-volume)"
		return 1
	fi
	mkdir -p "$BACKUP_DIR/binlog" "$BACKUP_DIR/dumps" "$BACKUP_DIR/state"
}

# Free space on the backup disk, in MB.
hsb_free_mb() {
	df -Pm "$BACKUP_DIR" | awk 'NR == 2 { print $4 }'
}

# --- The database ---

# mariadb as the backup user (its credentials file first: --defaults-extra-file must lead).
hsb_mariadb() {
	mariadb --defaults-extra-file="$DB_DEFAULTS_FILE" -h "$DB_HOST" -P "$DB_PORT" "$@"
}

# One statement (or several), tab separated rows, no header, in the runs schema.
hsb_sql() {
	hsb_mariadb --batch --skip-column-names "$RUNS_SCHEMA" -e "$1"
}

# A string as an SQL literal: 'text' with backslashes and quotes escaped.
hsb_sql_quote() {
	local s=$1
	s=${s//\\/\\\\}
	s=${s//\'/\\\'}
	printf "'%s'" "$s"
}

# A JSON object from key value pairs (strings; a value that is a number or JSON stays as such with --argjson style
# prefix "json:").
hsb_json() {
	local args=() expr='{}' k v i=0
	while [ $# -ge 2 ]; do
		k=$1
		v=$2
		shift 2
		i=$((i + 1))
		case "$v" in
		json:*)
			args+=(--argjson "v$i" "${v#json:}")
			;;
		*)
			args+=(--arg "v$i" "$v")
			;;
		esac
		expr="$expr + {\"$k\": \$v$i}"
	done
	jq -cn "${args[@]}" "$expr"
}

# --- hs_backup_runs (custom migration 27) ---
#
# A run is a row: kind (dump, archive, stream, restore_test), state (requested, running, done), pending
# (the kind while requested or running, else NULL: its unique key allows one of each kind at a time), ok, detail. Every
# function here returns non-zero when the row could not be written; the backups themselves never depend on it.

# A new running row for `kind` by `who`: prints its id. Exit 2 when one of that kind is already requested or running
# (the unique key), 1 on any other failure.
hsb_run_begin() {
	local kind=$1 who=${2:-system} out
	out=$(hsb_sql "INSERT INTO hs_backup_runs (kind, state, pending, requested_by, requested_at, started_at, updated_at)
		VALUES ($(hsb_sql_quote "$kind"), 'running', $(hsb_sql_quote "$kind"), $(hsb_sql_quote "$who"), NOW(3), NOW(3), NOW(3));
		SELECT LAST_INSERT_ID();" 2>&1)
	case $? in
	0)
		echo "$out" | tail -n 1
		return 0
		;;
	esac
	case "$out" in *Duplicate*) return 2 ;; esac
	hsb_log runs "row for $kind not written: $(echo "$out" | head -n 1)" >&2
	return 1
}

# A requested row (from POST backups/run) claimed: requested -> running. Exit 0 only when this call claimed it.
hsb_run_claim() {
	local id=$1 n
	hsb_is_uint "$id" || return 1
	n=$(hsb_sql "UPDATE hs_backup_runs SET state = 'running', started_at = NOW(3), updated_at = NOW(3)
		WHERE id = $id AND state = 'requested'; SELECT ROW_COUNT();" 2>/dev/null | tail -n 1)
	[ "$n" = 1 ]
}

# Progress on a running row: detail and updated_at (the stream's heartbeat).
hsb_run_progress() {
	local id=$1 detail=$2
	hsb_is_uint "$id" && [ "$id" != 0 ] || return 1
	hsb_sql "UPDATE hs_backup_runs SET updated_at = NOW(3), detail = $(hsb_sql_quote "$detail") WHERE id = $id" >/dev/null 2>&1
}

# The end of a run: done, ok 0 or 1, detail; pending cleared so the next of its kind can start.
hsb_run_end() {
	local id=$1 ok=$2 detail=$3
	hsb_is_uint "$id" && [ "$id" != 0 ] || return 1
	hsb_sql "UPDATE hs_backup_runs SET state = 'done', pending = NULL, ok = $ok, ended_at = NOW(3), updated_at = NOW(3),
		detail = $(hsb_sql_quote "$detail") WHERE id = $id" >/dev/null 2>&1
}

# A finished row in one statement (a scheduled run that had no row, e.g. a failure before it began).
hsb_run_record() {
	local kind=$1 ok=$2 detail=$3 who=${4:-system}
	hsb_sql "INSERT INTO hs_backup_runs (kind, state, pending, requested_by, requested_at, started_at, ended_at, updated_at, ok, detail)
		VALUES ($(hsb_sql_quote "$kind"), 'done', NULL, $(hsb_sql_quote "$who"), NOW(3), NOW(3), NOW(3), NOW(3), $ok,
		$(hsb_sql_quote "$detail"))" >/dev/null 2>&1
}

# At the daemon's start: rows a previous daemon left running (killed, the container recreated) are finished as failed.
hsb_runs_close_stale() {
	hsb_sql "UPDATE hs_backup_runs SET state = 'done', pending = NULL, ok = 0, ended_at = NOW(3), updated_at = NOW(3),
		detail = JSON_SET(IF(JSON_VALID(detail), detail, '{}'), '\$.error', 'interrupted: the backup daemon restarted')
		WHERE state = 'running'; SELECT ROW_COUNT();" 2>/dev/null | tail -n 1
}

# The requested rows, oldest first: "id<TAB>kind<TAB>requested_by<TAB>from" lines (from: a restore test's source,
# detail.from, disk or lan; "-" when not given).
hsb_runs_requested() {
	hsb_sql "SELECT id, kind, requested_by, IFNULL(NULLIF(JSON_VALUE(detail, '\$.from'), ''), '-') FROM hs_backup_runs
		WHERE state = 'requested' ORDER BY id" 2>/dev/null
}

# Old finished rows go (RUNS_KEEP_DAYS).
hsb_runs_prune() {
	hsb_sql "DELETE FROM hs_backup_runs WHERE state = 'done' AND requested_at < NOW() - INTERVAL $RUNS_KEEP_DAYS DAY" >/dev/null 2>&1
}

# --- The dump's positions and checksums (dump.sh) ---

# A dump's position, from its text on stdin: "gtid<TAB>binlog_file<TAB>binlog_pos". --master-data=2 --gtid writes
# "-- CHANGE MASTER TO MASTER_LOG_FILE='main-bin.000002', MASTER_LOG_POS=75792;" near the top and "-- SET GLOBAL
# gtid_slave_pos='1-1-1234';" (both commented). Exit 1 when there is no GTID.
hsb_dump_position() {
	awk '
		/^-- CHANGE MASTER TO MASTER_LOG_FILE=/ && file == "" {
			s = $0; sub(/^-- CHANGE MASTER TO MASTER_LOG_FILE=\047/, "", s); file = s; sub(/\047.*/, "", file)
			if (match(s, /MASTER_LOG_POS=[0-9]+/)) pos = substr(s, RSTART + 15, RLENGTH - 15)
		}
		/^-- SET GLOBAL gtid_slave_pos=\047/ {
			s = $0; sub(/^-- SET GLOBAL gtid_slave_pos=\047/, "", s); sub(/\047.*/, "", s); gtid = s
		}
		END {
			if (gtid == "") exit 1
			printf "%s\t%s\t%d\n", gtid, file, pos + 0
		}'
}

# The checksums' JSON from the snapshot session's output on stdin ("name<TAB>value" lines: Binlog_snapshot_file,
# Binlog_snapshot_position, in_transaction, then CHECKSUM TABLE's "schema.table<TAB>checksum") and the GTID ($1, from
# BINLOG_GTID_POS of that file and position). `consistent` is false when the transaction did not survive CHECKSUM
# TABLE (an implicit commit would mean the checksums are not of the snapshot).
hsb_checksums_json() {
	local gtid=${1:-}
	awk -F'\t' -v gtid="$gtid" '
		$1 == "Binlog_snapshot_file" { file = $2; next }
		$1 == "Binlog_snapshot_position" { pos = $2 + 0; next }
		$1 == "in_transaction" { intrx = $2; next }
		NF == 2 && $1 ~ /^[A-Za-z0-9_]+\.[A-Za-z0-9_]+$/ { n++; name[n] = $1; sum[n] = ($2 ~ /^[0-9]+$/ ? $2 : "null") }
		END {
			printf "{\"gtid\":\"%s\",\"binlog_file\":\"%s\",\"binlog_pos\":%d,\"consistent\":%s,\"tables\":{", gtid, file, pos, (intrx == "1" ? "true" : "false")
			for (i = 1; i <= n; i++) printf "%s\"%s\":%s", (i > 1 ? "," : ""), name[i], sum[i]
			printf "}}\n"
		}' | jq -c .
}

# CHECKSUM TABLE of CHECKSUM_TABLES (player schema) in one consistent snapshot, with the snapshot's binlog position and
# GTID: hsb_checksums_json's JSON, or {"error": ...}. Never fails the dump.
hsb_take_checksums() {
	local t tables="" out g="" f p
	for t in $CHECKSUM_TABLES; do
		tables="${tables:+$tables, }\`$PLAYER_SCHEMA\`.\`$t\`"
	done
	[ -n "$tables" ] || { echo '{"tables":{}}'; return 0; }
	out=$(hsb_mariadb --batch --skip-column-names -e "START TRANSACTION WITH CONSISTENT SNAPSHOT;
		SHOW STATUS LIKE 'Binlog_snapshot_%';
		CHECKSUM TABLE $tables;
		SELECT 'in_transaction', @@in_transaction;
		COMMIT;" 2>&1) || { hsb_json error "checksums: $(echo "$out" | head -n 1)"; return 0; }
	f=$(awk -F'\t' '$1 == "Binlog_snapshot_file" { print $2 }' <<<"$out")
	p=$(awk -F'\t' '$1 == "Binlog_snapshot_position" { print $2 }' <<<"$out")
	if [ -n "$f" ] && hsb_is_uint "$p" && [[ "$f" =~ ^[A-Za-z0-9_.-]+$ ]]; then
		g=$(hsb_mariadb --batch --skip-column-names -e "SELECT BINLOG_GTID_POS('$f', $p)" 2>/dev/null | tail -n 1)
		[ "$g" = NULL ] && g=""
	fi
	hsb_checksums_json "$g" <<<"$out"
}

# --- Runs whose process is gone ---
#
# A dump.sh or ship.sh that owns a running row writes its pid to HSB_RUN_DIR/<id>.pid (in the container, not on the
# backup disk) and removes it when it exits. hs-backupd closes, at every request poll, the dump and archive rows that
# have been running longer than HSB_ORPHAN_S with no live process behind them (killed by hand or by the OOM killer),
# so their `pending` key does not block every later run of that kind until the container restarts.
HSB_RUN_DIR=${HSB_RUN_DIR:-/run/hs-backup/runs}
HSB_ORPHAN_S=${HSB_ORPHAN_S:-120}

# This process owns run `id` (removed again on exit).
hsb_run_own() {
	local id=$1
	hsb_is_uint "$id" && [ "$id" != 0 ] || return 0
	mkdir -p "$HSB_RUN_DIR" 2>/dev/null && echo "$$" >"$HSB_RUN_DIR/$id.pid"
	HSB_OWNED_RUN=$id
	trap 'rm -f "$HSB_RUN_DIR/$HSB_OWNED_RUN.pid"' EXIT
}

# Exit 0 when run `id`'s process is alive.
hsb_run_alive() {
	local id=$1 pid
	pid=$(cat "$HSB_RUN_DIR/$id.pid" 2>/dev/null) || return 1
	hsb_is_uint "$pid" && [ "$pid" != 0 ] && kill -0 "$pid" 2>/dev/null
}

# "id<TAB>kind" of the dump and archive rows running for longer than HSB_ORPHAN_S, and of the restore tests running for
# longer than HSB_RESTORE_ORPHAN_S (6 h): a restore test may run in a throwaway container (hs-backup.sh restore-test),
# whose pid file is not here, so only one that has run far too long counts.
HSB_RESTORE_ORPHAN_S=${HSB_RESTORE_ORPHAN_S:-21600}
hsb_runs_running_old() {
	hsb_sql "SELECT id, kind FROM hs_backup_runs WHERE state = 'running' AND
		((kind IN ('dump', 'archive') AND started_at < NOW(3) - INTERVAL $HSB_ORPHAN_S SECOND)
		OR (kind = 'restore_test' AND started_at < NOW(3) - INTERVAL $HSB_RESTORE_ORPHAN_S SECOND)) ORDER BY id" 2>/dev/null
}

# Closes a running row as failed (only while it is still running: a run that just ended keeps its own result).
hsb_run_abandon() {
	local id=$1 why=$2
	hsb_is_uint "$id" && [ "$id" != 0 ] || return 1
	hsb_sql "UPDATE hs_backup_runs SET state = 'done', pending = NULL, ok = 0, ended_at = NOW(3), updated_at = NOW(3),
		detail = JSON_SET(IF(JSON_VALID(detail), detail, '{}'), '\$.error', $(hsb_sql_quote "$why"))
		WHERE id = $id AND state = 'running'" >/dev/null 2>&1
}

# hs-backupd's sweep: every old running dump, archive or restore test row without a live process is closed. Prints
# the ids closed.
hsb_runs_close_orphans() {
	local rid kind
	while IFS=$'\t' read -r rid kind; do
		[ -n "$rid" ] || continue
		hsb_run_alive "$rid" && continue
		hsb_run_abandon "$rid" "interrupted: its process is gone (killed?)" && echo "$rid"
	done < <(hsb_runs_running_old)
}

# --- Small helpers ---

# HSB_TEST_NOW (unix seconds) stands in for the clock in the unit tests.
hsb_now() { if [ -n "${HSB_TEST_NOW:-}" ]; then echo "$HSB_TEST_NOW"; else date -u +%s; fi; }

# The newest of `dir`'s binary log files (name.NNNNNN), by number; empty when there is none.
hsb_last_binlog() {
	local dir=$1
	find "$dir" -maxdepth 1 -type f -regextype posix-extended -regex '.*/[^/]+\.[0-9]{6,}$' -printf '%f\n' 2>/dev/null |
		sort -t. -k2,2n | tail -n 1
}

# The number part of a binary log name (main-bin.000042 -> 42).
hsb_binlog_number() {
	local n=${1##*.}
	echo $((10#$n))
}

# Seconds since the newest complete dump in `dir` (dumps/<YYYY-MM-DDTHHMMSSZ>); empty when there is none.
hsb_newest_dump_age() {
	local dir=$1 n t
	n=$(find "$dir" -mindepth 1 -maxdepth 1 -type d -regextype posix-extended \
		-regex '.*/[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{6}Z$' -printf '%f\n' 2>/dev/null | sort | tail -n 1)
	[ -n "$n" ] || return 0
	t=$(date -u -d "${n:0:10} ${n:11:2}:${n:13:2}:${n:15:2}" +%s 2>/dev/null) || return 0
	echo $(($(hsb_now) - t))
}

# Exit 0 when the time of day now (HH:MM, the container's TZ) is DUMP_AT or later.
hsb_past_dump_at() {
	hsb_past_time "$DUMP_AT" "${1:-}"
}

# Exit 0 when the time of day `now` (default: now, HH:MM) is `at` or later.
hsb_past_time() {
	local at=$1 now=${2:-$(date +%H:%M)}
	[ "$now" \> "$at" ] || [ "$now" = "$at" ]
}

# File size in bytes (0 when missing).
hsb_size() {
	stat -c %s "$1" 2>/dev/null || echo 0
}

# --- ssh for the LAN target ---

# The ssh settings for the LAN target (HSB_SSH_CONFIG): the key copied where ssh accepts its mode, strict host keys,
# never a prompt. hs-backupd writes it at its start; restore_test.sh in a throwaway container writes its own.
hsb_write_ssh_config() {
	local sshdir
	sshdir=$(dirname "$HSB_SSH_CONFIG")
	mkdir -p "$sshdir" && chmod 700 "$sshdir" || return 1
	{
		echo "Host *"
		echo "  BatchMode yes"
		echo "  StrictHostKeyChecking yes"
		echo "  ServerAliveInterval 30"
		echo "  ConnectTimeout 20"
		if [ -f "$LAN_SSH_KEY" ]; then
			cp "$LAN_SSH_KEY" "$sshdir/id_lan" && chmod 600 "$sshdir/id_lan"
			echo "  IdentityFile $sshdir/id_lan"
		fi
		if [ -f "$LAN_KNOWN_HOSTS" ]; then
			echo "  UserKnownHostsFile $LAN_KNOWN_HOSTS"
		else
			echo "  UserKnownHostsFile $sshdir/known_hosts"
		fi
	} >"$HSB_SSH_CONFIG"
}

# --- GTID lists (the restore test, slice D5-11) ---
#
# A GTID list is "domain-server-seq" items separated by commas (gtid_slave_pos, BINLOG_GTID_POS, mariadb-binlog's
# --start-position/--stop-position). These helpers keep one item per domain, sorted by domain.

# The list, one item per domain (the highest seq_no of each), sorted by domain. Junk items are dropped.
hsb_gtid_norm() {
	echo "${1:-}" | tr ', ' '\n\n' | awk -F- '
		/^[0-9]+-[0-9]+-[0-9]+$/ { d = $1 + 0; q = $3 + 0; if (!(d in seq) || q >= seq[d]) { seq[d] = q; item[d] = d "-" ($2 + 0) "-" q } }
		END { n = 0; for (d in item) keys[++n] = d
			for (i = 2; i <= n; i++) { k = keys[i]; j = i - 1; while (j > 0 && keys[j] + 0 > k + 0) { keys[j + 1] = keys[j]; j-- } keys[j + 1] = k }
			for (i = 1; i <= n; i++) printf "%s%s", (i > 1 ? "," : ""), item[keys[i]]
			printf "\n" }'
}

# Both lists merged: per domain the higher seq_no.
hsb_gtid_merge() {
	hsb_gtid_norm "${1:-},${2:-}"
}

# Per domain the lower seq_no; a domain in only one list keeps that list's item.
hsb_gtid_min() {
	echo "${1:-},${2:-}" | tr ', ' '\n\n' | awk -F- '
		/^[0-9]+-[0-9]+-[0-9]+$/ { d = $1 + 0; q = $3 + 0; if (!(d in seq) || q < seq[d]) { seq[d] = q; item[d] = d "-" ($2 + 0) "-" q } }
		END { for (d in item) print d "\t" item[d] }' | sort -n | cut -f2 | paste -sd, -
}

# Exit 0 when list A is at or before list B: every domain of A is in B with a seq_no at least A's. An empty A is
# before everything.
hsb_gtid_le() {
	awk -v a="$(hsb_gtid_norm "${1:-}")" -v b="$(hsb_gtid_norm "${2:-}")" 'BEGIN {
		nb = split(b, bi, ","); for (i = 1; i <= nb; i++) { split(bi[i], g, "-"); bs[g[1]] = g[3] + 0 }
		na = split(a, ai, ","); for (i = 1; i <= na; i++) { split(ai[i], g, "-"); if (!(g[1] in bs) || bs[g[1]] < g[3] + 0) exit 1 }
		exit 0 }'
}

# The domains whose seq_no in B is past A's (or not in A): what a replay from A to B must reach. Prints B's items.
hsb_gtid_ahead() {
	awk -v a="$(hsb_gtid_norm "${1:-}")" -v b="$(hsb_gtid_norm "${2:-}")" 'BEGIN {
		na = split(a, ai, ","); for (i = 1; i <= na; i++) { split(ai[i], g, "-"); as[g[1]] = g[3] + 0 }
		nb = split(b, bi, ","); out = ""
		for (i = 1; i <= nb; i++) { split(bi[i], g, "-"); if (!(g[1] in as) || g[3] + 0 > as[g[1]]) out = out (out == "" ? "" : ",") bi[i] }
		print out }'
}

# mariadb-binlog's event header lines (extended regular expressions). Only a header counts: the text also holds
# statements (DDL is printed raw) and, without --skip-annotate-row-events, every row event's SQL ("#Q> UPDATE ...") with
# its string literals, so a player's mail or petition holding " GTID 1-1-999" must not read as a GTID. A header is
# "#YYMMDD HH:MM:SS server id N  end_log_pos N [CRC32 0x...] <TAB>Type ..." (the hour may be space-padded). No
# interval expressions ({n}): mawk reads these too.
HSB_BINLOG_HEADER_ERE='^#[0-9][0-9][0-9][0-9][0-9][0-9] +[0-9]+:[0-9][0-9]:[0-9][0-9] +server id [0-9]+ +end_log_pos [0-9]+( +CRC32 0x[0-9a-fA-F]+)?[[:space:]]+'
HSB_GTID_HEADER_ERE="${HSB_BINLOG_HEADER_ERE}GTID [0-9]+-[0-9]+-[0-9]+([[:space:]]|\$)"
HSB_GTID_LIST_HEADER_ERE="${HSB_BINLOG_HEADER_ERE}Gtid list \\["

# The GTID of each GTID event header in mariadb-binlog's text on stdin, one a line, in order.
hsb_gtid_headers() {
	grep -E "$HSB_GTID_HEADER_ERE" | sed -E 's/.*[[:space:]]GTID ([0-9]+-[0-9]+-[0-9]+)([[:space:]].*)?$/\1/'
}

# The last GTID of each domain in mariadb-binlog's text on stdin (event headers "... GTID 1-1-42 trans"), as a list.
hsb_gtids_last() {
	hsb_gtid_headers | paste -sd, - | {
		read -r l || true
		hsb_gtid_norm "$l"
	}
}

# The first "Gtid list [...]" header's list in mariadb-binlog's text on stdin (a file's position before its first
# event: after a rotation with nothing since, the only position the file holds), normalised. Empty when there is none.
hsb_gtid_list_first() {
	grep -m 1 -E "$HSB_GTID_LIST_HEADER_ERE" | sed -E 's/.*Gtid list \[([^]]*)\].*/\1/' | {
		read -r l || true
		hsb_gtid_norm "$l"
	}
}

# DDL in mariadb-binlog's text on stdin (headers and statements, no annotate lines) that names a table of another
# schema than its session's default one (`use`): the restore test replays one schema at a time (--database follows
# the default schema), so such a statement is applied out of order with that table's row events. `schemas` is the
# dump's schemas (space separated). Prints "GTID<TAB>default schema<TAB>the statement's first 160 characters" a line.
hsb_cross_schema_ddl() {
	HSB_S=$1 HSB_H=$HSB_BINLOG_HEADER_ERE HSB_G=$HSB_GTID_HEADER_ERE awk '
		BEGIN { n = split(ENVIRON["HSB_S"], sc, " "); hdr = ENVIRON["HSB_H"]; ghdr = ENVIRON["HSB_G"] }
		function check(   i, s, t, pat) {
			if (!ddl || stmt == "") return
			t = tolower(stmt)
			for (i = 1; i <= n; i++) {
				s = tolower(sc[i]); if (s == "" || s == db) continue
				pat = "(^|[^a-z0-9_$`])(`" s "`|" s ")[[:space:]]*\\.[[:space:]]*[`a-z0-9_$]"
				if (t ~ pat) { out = stmt; gsub(/[[:space:]]+/, " ", out); printf "%s\t%s\t%s\n", gtid, db, substr(out, 1, 160); break }
			}
			stmt = ""
		}
		$0 ~ ghdr { check(); ddl = ($0 ~ /[[:space:]]GTID [0-9]+-[0-9]+-[0-9]+ ddl/); s = $0; sub(/.*[[:space:]]GTID /, "", s); sub(/[^0-9-].*/, "", s); gtid = s; stmt = ""; next }
		$0 ~ hdr || /^# at [0-9]+/ { next }
		/^#/ { next }
		/^use `[^`]*`\/\*!\*\/;$/ { s = $0; sub(/^use `/, "", s); sub(/`.*/, "", s); db = tolower(s); next }
		/^(SET |DELIMITER |\/\*!|COMMIT|BEGIN|ROLLBACK)/ { if ($0 ~ /^\/\*!\*\/;$/) check(); next }
		{ if (!ddl) next
		  line = $0; ends = sub(/\/\*!\*\/;$/, "", line)
		  stmt = stmt (stmt == "" ? "" : " ") line
		  if (ends) check() }
		END { check() }'
}

# The free space (MB) a restore of a dump of `bytes` (its files' compressed size) needs in RESTORE_DIR:
# RESTORE_MIN_FREE_MB plus RESTORE_FREE_FACTOR times the dump.
hsb_restore_need_mb() {
	echo $((RESTORE_MIN_FREE_MB + (${1:-0} * RESTORE_FREE_FACTOR + 1048575) / 1048576))
}

# --- The restore test's choices (restore_test.sh) ---

# The binary log files of `dir` (name.NNNNNN, top level only: old-*/ is another numbering) from `first` on, oldest
# first; every file when `first` is empty. Exit 1 when `first` is given and not there.
hsb_binlog_files_from() {
	local dir=$1 first=${2:-} out
	out=$(find "$dir" -maxdepth 1 -type f -regextype posix-extended -regex '.*/[^/]+\.[0-9]{6,}$' -printf '%f\n' 2>/dev/null |
		sort -t. -k2,2n)
	if [ -n "$first" ]; then
		echo "$out" | grep -qxF "$first" || return 1
		out=$(echo "$out" | awk -v f="$first" '$0 == f { on = 1 } on')
	fi
	[ -n "$out" ] && echo "$out"
}

# The binary log file with the lowest number among the arguments.
hsb_binlog_lowest() {
	printf '%s\n' "$@" | grep -E '\.[0-9]{6,}$' | sort -t. -k2,2n | head -n 1
}

# The newest dump of `dumps` (a folder of dumps/<YYYY-MM-DDTHHMMSSZ>/) that a restore to `t` (UTC,
# YYYY-MM-DDTHH:MM:SSZ) can start from: its MANIFEST.json says it ended at or before `t` and was taken with the
# binary log on. Prints its name; exit 1 when there is none.
hsb_dump_pick() {
	local dumps=$1 t=$2 n m
	for n in $(find "$dumps" -mindepth 1 -maxdepth 1 -type d -regextype posix-extended \
		-regex '.*/[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{6}Z$' -printf '%f\n' 2>/dev/null | sort -r); do
		m=$dumps/$n/MANIFEST.json
		[ -f "$m" ] || continue
		if jq -e --arg t "$t" '(.log_bin == true) and ((.ended // "") != "") and (.ended <= $t)' "$m" >/dev/null 2>&1; then
			echo "$n"
			return 0
		fi
	done
	return 1
}

# Exit 0 when the weekly restore test is due: today (`dow`, 1-7 as date +%u) is RESTORE_WEEKDAY (0: never), the time
# (`hhmm`) is RESTORE_AT or later, and it has not run today (`last_day` is not `today`).
hsb_restore_due() {
	local dow=$1 hhmm=$2 last_day=$3 today=$4
	[ "$RESTORE_WEEKDAY" != 0 ] && [ "$dow" = "$RESTORE_WEEKDAY" ] && hsb_past_time "$RESTORE_AT" "$hhmm" &&
		[ "$last_day" != "$today" ]
}

# Where the weekly test restores from: the LAN copy in every RESTORE_LAN_EVERY_WEEKS-th ISO week (`week`, date +%V)
# when there is a LAN copy, the backup disk otherwise.
hsb_restore_source() {
	local week=$1
	if [ "$LAN_METHOD" != none ] && [ "$RESTORE_LAN_EVERY_WEEKS" -gt 0 ] && [ $((10#$week % RESTORE_LAN_EVERY_WEEKS)) = 0 ]; then
		echo lan
	else
		echo disk
	fi
}

# Exit 0 when a row count restored to a time is in the range expected from the live count now: within
# RESTORE_COUNT_SLACK_ROWS rows or RESTORE_COUNT_SLACK_PCT percent of it, whichever is more.
hsb_count_in_range() {
	local restored=$1 live=$2
	hsb_is_uint "$restored" && hsb_is_uint "$live" || return 1
	awk -v r="$restored" -v l="$live" -v rows="$RESTORE_COUNT_SLACK_ROWS" -v pct="$RESTORE_COUNT_SLACK_PCT" 'BEGIN {
		slack = l * pct / 100; if (slack < rows) slack = rows
		d = r - l; if (d < 0) d = -d
		exit !(d <= slack) }'
}

# An identifier in backquotes (a backquote inside doubled).
hsb_ident() {
	printf '`%s`' "${1//\`/\`\`}"
}

# A row checksum any MariaDB computes the same way, in plain SQL (a SELECT, so it reads the transaction's snapshot):
# "count<TAB>sum", where sum adds the first 60 bits of each row's MD5 over every column (NULL marked apart from text).
# Arguments: schema, table, the columns in order.
hsb_rowsum_sql() {
	local schema=$1 table=$2 c parts=""
	shift 2
	for c in "$@"; do
		parts="${parts:+$parts, }IFNULL(CONCAT('v', CAST($(hsb_ident "$c") AS BINARY)), 'n')"
	done
	printf "SELECT COUNT(*) AS n, COALESCE(SUM(CONV(LEFT(MD5(CONCAT_WS(X'1F', %s)), 15), 16, 10)), 0) AS s FROM %s.%s" \
		"$parts" "$(hsb_ident "$schema")" "$(hsb_ident "$table")"
}

# The audit chain's check (management.md, "The audit log"; common/hs_audit.cpp ChainVerifier) in SQL, for the
# restored copy: every sealed row of `schema`.hs_audit_log in seal_seq order, seal_seq 1, 2, 3 ... without a hole,
# and each hash = SHA-256(previous hash, or 32 zero bytes, + the row's canonical JSON). The canonical JSON is
# CanonicalJson's: the fields in name order, every value a JSON string of the column's text (numbers and times as the
# text protocol gives them) or null; only '"', '\' and bytes below 0x20 escaped (\u00xx). Made in a schema of its own
# (hs_restore_check) on the scratch server only. Prints "checked<TAB>head_seq<TAB>problem" (problem empty when the
# chain holds).
hsb_audit_verify_sql() {
	local schema=$1
	hsb_is_name "$schema" || return 1
	sed "s/@LOGS@/$schema/g" <<'SQL'
CREATE DATABASE IF NOT EXISTS hs_restore_check;
USE hs_restore_check;
DROP FUNCTION IF EXISTS js;
DROP PROCEDURE IF EXISTS verify_audit;
DELIMITER ;;
CREATE FUNCTION js(v LONGBLOB) RETURNS LONGBLOB DETERMINISTIC
BEGIN
	DECLARE i INT DEFAULT 0;
	IF v IS NULL THEN
		RETURN 'null';
	END IF;
	SET v = REPLACE(v, '\\', '\\\\');
	SET v = REPLACE(v, '"', '\\"');
	WHILE i < 32 DO
		IF LOCATE(CHAR(i), v) > 0 THEN
			SET v = REPLACE(v, CHAR(i), CONCAT('\\u00', LOWER(LPAD(HEX(i), 2, '0'))));
		END IF;
		SET i = i + 1;
	END WHILE;
	RETURN CONCAT('"', v, '"');
END;;
CREATE PROCEDURE verify_audit()
BEGIN
	DECLARE done INT DEFAULT 0;
	DECLARE v_id BIGINT UNSIGNED;
	DECLARE v_seq BIGINT UNSIGNED;
	DECLARE v_hash VARBINARY(32);
	DECLARE v_canon LONGBLOB;
	DECLARE v_next VARBINARY(32);
	DECLARE v_prev VARBINARY(32) DEFAULT UNHEX(REPEAT('00', 32));
	DECLARE v_want BIGINT UNSIGNED DEFAULT 1;
	DECLARE v_checked BIGINT UNSIGNED DEFAULT 0;
	DECLARE v_problem TEXT DEFAULT '';
	DECLARE cur CURSOR FOR
		SELECT `id`, `seal_seq`, `hash`, CONCAT('{',
			'"action":', js(`action`), ',',
			'"admin_id":', js(CAST(`admin_id` AS CHAR)), ',',
			'"admin_name":', js(`admin_name`), ',',
			'"after":', js(`after`), ',',
			'"at":', js(CAST(`at` AS CHAR)), ',',
			'"before":', js(`before`), ',',
			'"changeset_id":', js(CAST(`changeset_id` AS CHAR)), ',',
			'"content_version":', js(CAST(`content_version` AS CHAR)), ',',
			'"id":', js(CAST(`id` AS CHAR)), ',',
			'"message":', js(`message`), ',',
			'"request_id":', js(`request_id`), ',',
			'"result":', js(CAST(`result` AS CHAR)), ',',
			'"role":', js(`role`), ',',
			'"seal_seq":', js(CAST(`seal_seq` AS CHAR)), ',',
			'"source":', js(CAST(`source` AS CHAR)), ',',
			'"target_key":', js(`target_key`), ',',
			'"target_type":', js(`target_type`),
			'}')
		FROM `@LOGS@`.`hs_audit_log` WHERE `seal_seq` IS NOT NULL ORDER BY `seal_seq`;
	DECLARE CONTINUE HANDLER FOR NOT FOUND SET done = 1;
	OPEN cur;
	chain: LOOP
		FETCH cur INTO v_id, v_seq, v_hash, v_canon;
		IF done THEN
			LEAVE chain;
		END IF;
		IF v_seq <> v_want THEN
			SET v_problem = CONCAT('seal_seq ', v_want, ' is missing (row ', v_id, ' has ', v_seq, ')');
			LEAVE chain;
		END IF;
		SET v_next = UNHEX(SHA2(CONCAT(v_prev, v_canon), 256));
		IF v_hash IS NULL OR v_hash <> v_next THEN
			SET v_problem = CONCAT('row ', v_id, ' (seal_seq ', v_seq, ') does not match its hash: changed after sealing');
			LEAVE chain;
		END IF;
		SET v_prev = v_next;
		SET v_want = v_want + 1;
		SET v_checked = v_checked + 1;
	END LOOP;
	CLOSE cur;
	SELECT v_checked, v_want - 1, v_problem;
END;;
DELIMITER ;
CALL verify_audit();
SQL
}
