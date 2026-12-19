#!/bin/bash
# The binary log stream (docs/server/hot-patch-ops.md 12.3, slice D5-10): db-main's binary log copied to
# $BACKUP_DIR/binlog/ as it is written, by mariadb-binlog acting as a replica (--read-from-remote-server --raw
# --stop-never), restarted from the last local file whenever it stops.
#
#   binlog_stream.sh run       the loop (hs-backupd starts it; runs until killed)
#   binlog_stream.sh start     prints the file the next stream starts from, and why (no stream)
#   binlog_stream.sh status    prints the stream's position against the server's, as JSON (no stream)
#   binlog_stream.sh heads     the local newest file's first Gtid list against the server's file of that name (exit 0
#                              when both read and equal: the check that tells a resume from a reset works)
#
# Where it starts: the last local file, fetched again whole (mariadb-binlog rewrites it), so a stream that died half
# way through an event loses nothing. With no local file it starts at the server's oldest. When the server no longer
# has the last local file (purged while the stream was down) the copy has a gap: it starts at the server's oldest and
# records the gap (ok 0) in hs_backup_runs. When the server's numbering went backwards (RESET MASTER, a new server)
# the old local files move to binlog/old-<time>/ first, so nothing is overwritten. A server file with the local newest's
# name is the same file only when it starts at the same position (its first "Gtid list" event, the GTID state before
# its first transaction) and is not shorter than the local copy: a server whose numbering restarted and has already
# reached that number (RESET MASTER, a recreated binlog volume, a promoted replica with the same prefix) is a reset,
# never a resume that would overwrite the archived file with other transactions.
#
# One hs_backup_runs row of kind "stream" per stream: running while it streams, with a heartbeat every
# STREAM_STATUS_S seconds (updated_at, and detail = the status JSON); done with the exit code when it stops.
set -u
. "$(dirname "$0")/lib.sh"
hsb_load_config || exit 2

BINLOG_DIR=$BACKUP_DIR/binlog

# "name<TAB>size" lines from SHOW BINARY LOGS (HSB_TEST_SERVER_BINLOGS: a file holding them instead, for the tests).
# Exit 1, with the client's error on stderr, when it cannot be read; every line is checked, so an error text can never
# pass for a file list.
server_binlogs() {
	local out
	if [ -n "${HSB_TEST_SERVER_BINLOGS:-}" ]; then
		out=$(cat "$HSB_TEST_SERVER_BINLOGS") || return 1
	else
		out=$(hsb_mariadb --batch --skip-column-names -e 'SHOW BINARY LOGS') || return 1
	fi
	[ -n "$out" ] || { echo "the server lists no binary log" >&2; return 1; }
	local res
	res=$(awk -F'\t' '
		$1 !~ /^[A-Za-z0-9_.-]+\.[0-9][0-9][0-9][0-9][0-9][0-9]+$/ || $2 !~ /^[0-9]+$/ { bad = 1; exit }
		{ print $1 "\t" $2 }
		END { if (bad) exit 1 }' <<<"$out") || {
		echo "SHOW BINARY LOGS gave an unexpected line: $(head -n 1 <<<"$out")" >&2
		return 1
	}
	echo "$res"
}

# The "Gtid list" of a binary log file's head ("[1-1-2]" without spaces; "[]" for a server's first file), or nothing
# when it cannot be read.
#   server_gtid_list <name>   SHOW BINLOG EVENTS IN <name> LIMIT 4 (BINLOG MONITOR); HSB_TEST_SERVER_GTID_LISTS: a file
#                             of "name<TAB>list" lines instead, for the tests
#   local_gtid_list <path>    the file's first 64 KB decoded with mariadb-binlog; HSB_TEST_LOCAL_GTID_LISTS likewise
server_gtid_list() {
	local name=$1
	if [ -n "${HSB_TEST_SERVER_GTID_LISTS:-}" ]; then
		awk -F'\t' -v n="$name" '$1 == n { print $2; exit }' "$HSB_TEST_SERVER_GTID_LISTS"
		return 0
	fi
	[[ "$name" =~ ^[A-Za-z0-9_.-]+$ ]] || return 0
	hsb_mariadb --batch --skip-column-names -e "SHOW BINLOG EVENTS IN '$name' LIMIT 4" 2>/dev/null |
		awk -F'\t' '$3 == "Gtid_list" { gsub(/ /, "", $6); print $6; exit }'
}
local_gtid_list() {
	local path=$1 head
	if [ -n "${HSB_TEST_LOCAL_GTID_LISTS:-}" ]; then
		awk -F'\t' -v n="$(basename "$path")" '$1 == n { print $2; exit }' "$HSB_TEST_LOCAL_GTID_LISTS"
		return 0
	fi
	head=$(mktemp) || return 0
	head -c 65536 "$path" >"$head" 2>/dev/null
	mariadb-binlog "$head" 2>/dev/null | awk '/Gtid list \[/ { s = $0; sub(/.*Gtid list /, "", s); sub(/\].*/, "]", s); gsub(/ /, "", s); print s; exit }'
	rm -f "$head"
}

# Decides where the stream starts. Prints "file<TAB>reason"; reason is start, resume, gap or reset. Moves the old
# files away on a reset. Exit 1 when the server's list cannot be read (binary log off, no connection).
stream_start() {
	local list first last local_last
	list=$(server_binlogs) || return 1
	first=$(echo "$list" | head -n 1 | cut -f1)
	last=$(echo "$list" | tail -n 1 | cut -f1)
	local_last=$(hsb_last_binlog "$BINLOG_DIR")
	if [ -z "$local_last" ]; then
		printf '%s\tstart\n' "$first"
		return 0
	fi
	local same_name
	same_name=$(echo "$list" | awk -F'\t' -v n="$local_last" '$1 == n { print $2; exit }')
	if [ -n "$same_name" ]; then
		# the same file? its head's Gtid list, and the server's copy no shorter than ours
		local lsize lgl sgl
		lsize=$(hsb_size "$BINLOG_DIR/$local_last")
		lgl=$(local_gtid_list "$BINLOG_DIR/$local_last")
		sgl=$(server_gtid_list "$local_last")
		if [ -z "$lgl" ]; then
			# nothing readable here yet (the file is shorter than its header): nothing to overwrite
			printf '%s\tresume\n' "$local_last"
			return 0
		fi
		if [ -z "$sgl" ]; then
			# a stream that never starts is worse than this check missing: resume, and say so (`binlog_stream.sh
			# heads` shows both heads; the live check runs it)
			echo "WARNING cannot read the head of the server's $local_last (SHOW BINLOG EVENTS, BINLOG MONITOR): resuming without checking it is the same file" >&2
			printf '%s\tresume\n' "$local_last"
			return 0
		fi
		if [ "$lgl" = "$sgl" ] && [ "$same_name" -ge "$lsize" ]; then
			printf '%s\tresume\n' "$local_last"
			return 0
		fi
		echo "the server's $local_last is another file (starts at $sgl, $same_name bytes; ours starts at $lgl, $lsize bytes)" >&2
		reset_old "$first" "$last" "$local_last"
		return $?
	fi
	# the last local file is gone from the server
	if [ "${local_last%.*}" = "${first%.*}" ] && [ "$(hsb_binlog_number "$first")" -gt "$(hsb_binlog_number "$local_last")" ]; then
		printf '%s\tgap\n' "$first"
		return 0
	fi
	# numbering went backwards or the prefix changed
	reset_old "$first" "$last" "$local_last"
}

# A reset: the old local files go to binlog/old-<time>/ (nothing is overwritten); the stream starts at the server's
# oldest file.
reset_old() {
	local first=$1 last=$2 local_last=$3 old
	old=$BINLOG_DIR/old-$(date -u +%Y%m%dT%H%M%SZ)
	mkdir -p "$old" && find "$BINLOG_DIR" -maxdepth 1 -type f -exec mv -t "$old" {} + || return 1
	printf '%s\treset\n' "$first"
	echo "the server's binary logs ($first..$last) do not follow the local $local_last: the old files moved to $old" >&2
	return 0
}

# The stream's position against the server's, as JSON: file and bytes here, the server's newest file and size,
# lag_bytes (what the server has that is not here yet, over the files from the local newest on).
stream_status() {
	local list local_last local_bytes
	local_last=$(hsb_last_binlog "$BINLOG_DIR")
	local_bytes=$(hsb_size "$BINLOG_DIR/$local_last")
	list=$(server_binlogs 2>/dev/null) || list=""
	local files
	files=$(find "$BINLOG_DIR" -maxdepth 1 -type f -regextype posix-extended -regex '.*/[^/]+\.[0-9]{6,}$' | wc -l)
	echo "$list" | awk -F'\t' -v ll="$local_last" -v lb="$local_bytes" -v files="$files" '
		NF >= 2 { name[++n] = $1; size[n] = $2 }
		END {
			lag = 0; seen = 0; sf = ""; ss = 0
			for (i = 1; i <= n; i++) {
				sf = name[i]; ss = size[i]
				if (name[i] == ll) { seen = 1; lag += (size[i] > lb ? size[i] - lb : 0); continue }
				if (seen) { lag += size[i] }  # a file past the local newest is not here at all
			}
			if (!seen && n > 0) { lag = -1 }  # the local newest is not on the server (a gap, or no stream yet)
			printf "{\"file\":\"%s\",\"bytes\":%d,\"files\":%d,\"server_file\":\"%s\",\"server_bytes\":%d,\"lag_bytes\":%d,\"server_ok\":%s}\n", \
				ll, lb, files, sf, ss, lag, (n > 0 ? "true" : "false")
		}'
}

run_loop() {
	local backoff=5 child=0 id=0
	trap 'stop=1; [ "$child" -gt 0 ] && kill "$child" 2>/dev/null' TERM INT
	stop=0
	local last_error="" last_error_at=0
	while [ "$stop" = 0 ]; do
		hsb_check_volume || { sleep 60; continue; }
		local start reason why
		start=$(stream_start 2>"$BACKUP_DIR/state/stream.err")
		if [ $? -ne 0 ] || [ -z "$start" ]; then
			why=$(head -n 1 "$BACKUP_DIR/state/stream.err")
			# a failure is recorded once, then again only when it changes or every hour
			if [ "$why" != "$last_error" ] || [ $(($(hsb_now) - last_error_at)) -ge 3600 ]; then
				hsb_log stream "cannot start: $why (retrying)"
				hsb_run_record stream 0 "$(hsb_json error "cannot start: $why")"
				last_error=$why
				last_error_at=$(hsb_now)
			fi
			sleep "$backoff"
			backoff=$((backoff < 300 ? backoff * 2 : 300))
			continue
		fi
		why=$(cat "$BACKUP_DIR/state/stream.err")
		reason=${start#*$'\t'}
		start=${start%%$'\t'*}
		last_error=""
		id=$(hsb_run_begin stream system)
		case $? in
		0) ;;
		2)
			# a stream row still pending (another stream? a row hs-backupd could not close): close it, it is ours
			hsb_sql "UPDATE hs_backup_runs SET state = 'done', pending = NULL, ok = 0, ended_at = NOW(3)
				WHERE pending = 'stream'" >/dev/null 2>&1
			id=$(hsb_run_begin stream system) || id=0
			;;
		*) id=0 ;;
		esac
		case "$reason" in
		gap | reset)
			hsb_log stream "WARNING $reason: starting at $start. $why"
			hsb_run_record stream 0 "$(hsb_json error "$reason before $start" detail "$why" local_last "$(hsb_last_binlog "$BINLOG_DIR")")"
			;;
		esac
		[ "$reason" = resume ] && [ -n "$why" ] && hsb_log stream "$why"
		hsb_log stream "streaming from $start ($reason) into $BINLOG_DIR, as replica server id $BINLOG_SERVER_ID (run $id)"
		local started_at
		started_at=$(hsb_now)
		(cd "$BINLOG_DIR" && exec mariadb-binlog --defaults-extra-file="$DB_DEFAULTS_FILE" -h "$DB_HOST" -P "$DB_PORT" \
			--read-from-remote-server --raw --stop-never --stop-never-slave-server-id="$BINLOG_SERVER_ID" \
			--result-file="$BINLOG_DIR/" "$start") 2>"$BACKUP_DIR/state/stream.stderr" &
		child=$!
		while kill -0 "$child" 2>/dev/null; do
			local i=0
			while [ $i -lt "$STREAM_STATUS_S" ] && kill -0 "$child" 2>/dev/null; do
				sleep 1
				i=$((i + 1))
			done
			kill -0 "$child" 2>/dev/null || break
			hsb_run_progress "$id" "$(stream_status | jq -c --arg from "$start" --arg reason "$reason" '. + {from: $from, reason: $reason}')"
		done
		wait "$child"
		local rc=$?
		child=0
		local err
		err=$(tail -n 3 "$BACKUP_DIR/state/stream.stderr" | tr '\n' ' ')
		[ "$stop" = 1 ] && err="stopped${err:+: $err}"
		hsb_log stream "mariadb-binlog exited ($rc) after $(($(hsb_now) - started_at)) s: $err"
		hsb_run_end "$id" 0 "$(stream_status | jq -c --arg from "$start" --argjson exit "$rc" --arg error "$err" '. + {from: $from, exit: $exit, error: $error}')"
		# a stream that ran a while restarts at once; one that keeps failing backs off
		if [ $(($(hsb_now) - started_at)) -ge 60 ]; then
			backoff=5
		else
			backoff=$((backoff < 300 ? backoff * 2 : 300))
		fi
		[ "$stop" = 1 ] || sleep "$backoff"
	done
}

case "${1:-}" in
run) run_loop ;;
start)
	hsb_check_volume || exit 1
	BINLOG_DIR=$BACKUP_DIR/binlog
	# a dry look: no move on a reset
	list=$(server_binlogs) || exit 1
	ll=$(hsb_last_binlog "$BINLOG_DIR")
	echo "local newest: ${ll:-none}; server: $(echo "$list" | head -n 1 | cut -f1)..$(echo "$list" | tail -n 1 | cut -f1)"
	;;
status) stream_status ;;
heads)
	# the local newest file's head against the server's file of that name (the resume check): "name local server"
	hsb_check_volume >/dev/null || exit 1
	ll=$(hsb_last_binlog "$BINLOG_DIR")
	[ -n "$ll" ] || { echo "no local file"; exit 1; }
	l=$(local_gtid_list "$BINLOG_DIR/$ll")
	s=$(server_gtid_list "$ll")
	echo "$ll local=${l:-?} server=${s:-?}"
	[ -n "$l" ] && [ "$l" = "$s" ]
	;;
decide) stream_start ;; # where a stream would start now (moves the old files on a reset): the tests
*)
	sed -n '2,23p' "$0" >&2
	exit 2
	;;
esac
