#!/bin/bash
# The LAN copy (docs/server/hot-patch-ops.md 12.3 and 12.3.1, slice D5-10; owner answer 4.28/4.29: a second SSD
# plus a LAN copy only, no cloud). Copies the whole backup disk ($BACKUP_DIR: binlog/, dumps/, state/) to LAN_TARGET.
#
#   ship.sh scheduled      every LAN_EVERY_S (300) seconds, from hs-backupd
#   ship.sh after-dump     after each dump (waits for a running copy)
#   ship.sh request <id>   a copy POST backups/run {kind: "archive"} asked for
#   ship.sh manual         by hand (hs-backup.sh run archive)
#   ship.sh list           what the target holds: restic snapshots, or the rsync target's dumps and newest binlog
#
# LAN_METHOD:
#   restic  `restic backup $BACKUP_DIR` into the repository LAN_TARGET: a local path (a NAS mount, a test folder) or
#           sftp:user@host:/path. Encrypted (RESTIC_PASSWORD_FILE), deduplicated, with history: snapshots are kept
#           RESTIC_KEEP_WITHIN (2d) all, then 35 daily, 5 weekly, 12 monthly (`forget --prune` every
#           RESTIC_PRUNE_DAYS). A repository that does not exist yet is made (restic init).
#   rsync   a mirror: `rsync -a --delete-after --max-delete=LAN_MAX_DELETE` to LAN_TARGET, a local path or
#           user@host:/path over ssh. The mirror follows the disk's retention; a disk that suddenly lost many files
#           stops the copy at LAN_MAX_DELETE deletions (exit 25, recorded) instead of emptying the copy.
#   none    no LAN copy (the SSD only).
#
# ssh (both methods): the key LAN_SSH_KEY and LAN_KNOWN_HOSTS (strict host key checking, batch mode), in the ssh
# config hs-backupd writes (HSB_SSH_CONFIG, given to ssh with -F).
#
# Runs are recorded in hs_backup_runs, kind "archive". The scheduled copies are coalesced: while the newest archive row
# is a good scheduled one younger than ARCHIVE_COALESCE_S (an hour), it is updated (ended_at, detail.count) instead
# of a new row every five minutes. A failure always gets its own row.
set -u
. "$(dirname "$0")/lib.sh"
hsb_load_config || exit 2

mode=${1:-}
id=0
case "$mode" in
scheduled | after-dump | manual | list) ;;
request)
	id=${2:-}
	hsb_is_uint "$id" || { echo "ship.sh request <id>" >&2; exit 2; }
	;;
*)
	sed -n '2,26p' "$0" >&2
	exit 2
	;;
esac

if [ "$LAN_METHOD" = none ]; then
	[ "$mode" = request ] && hsb_run_claim "$id" && hsb_run_end "$id" 0 "$(hsb_json error "no LAN copy configured (LAN_METHOD none)")"
	echo "no LAN copy configured (LAN_METHOD none)" >&2
	exit 0
fi

export RESTIC_REPOSITORY=$LAN_TARGET RESTIC_PASSWORD_FILE
export RESTIC_CACHE_DIR=${RESTIC_CACHE_DIR:-$BACKUP_DIR/state/restic-cache}
# ssh with hs-backupd's settings (key, known hosts, batch mode)
ssh_cmd=(ssh)
[ -f "$HSB_SSH_CONFIG" ] && ssh_cmd=(ssh -F "$HSB_SSH_CONFIG")
restic_opts=()
[ -f "$HSB_SSH_CONFIG" ] && restic_opts=(-o "sftp.args=-F $HSB_SSH_CONFIG")
restic() { command restic "${restic_opts[@]}" "$@"; }

rsync_ssh() {
	case "$LAN_TARGET" in
	/*) return 1 ;;
	*:*) return 0 ;;
	*) return 1 ;;
	esac
}

if [ "$mode" = list ]; then
	case "$LAN_METHOD" in
	restic) restic snapshots --host "$RESTIC_HOST" ;;
	rsync)
		if rsync_ssh; then
			rsync -e "${ssh_cmd[*]}" --list-only "$LAN_TARGET/dumps/" && rsync -e "${ssh_cmd[*]}" --list-only "$LAN_TARGET/binlog/" | tail -n 3
		else
			ls -l "$LAN_TARGET/dumps" && ls -l "$LAN_TARGET/binlog" | tail -n 3
		fi
		;;
	esac
	exit $?
fi

hsb_check_volume || { [ "$mode" = request ] && hsb_run_claim "$id" && hsb_run_end "$id" 0 "$(hsb_json error "backup disk not mounted")"; exit 1; }

# a request claims its row before it waits for the lock: hs-backupd sees it running (not requested) at its next poll
# and starts no second ship.sh for it; the row is this process's (closed by hs-backupd if the process dies)
if [ "$mode" = request ]; then
	hsb_run_claim "$id" || exit 0
	hsb_run_own "$id"
fi

exec 9>"$BACKUP_DIR/state/ship.lock"
if [ "$mode" = after-dump ] || [ "$mode" = manual ] || [ "$mode" = request ]; then
	if ! flock -w "${HSB_SHIP_WAIT_S:-1800}" 9; then
		hsb_log ship "the running copy did not finish in ${HSB_SHIP_WAIT_S:-1800} s"
		[ "$mode" = request ] && hsb_run_end "$id" 0 "$(hsb_json error "the running copy did not finish in ${HSB_SHIP_WAIT_S:-1800} s")"
		exit 1
	fi
elif ! flock -n 9; then
	exit 0 # the previous copy still runs
fi
date -u +%s >"$BACKUP_DIR/state/last_ship_start"

started=$(hsb_now)
detail=""
ok=0
err_file=$BACKUP_DIR/state/ship.err
case "$LAN_METHOD" in
restic)
	mkdir -p "$RESTIC_CACHE_DIR"
	if ! restic cat config >/dev/null 2>"$err_file"; then
		if grep -qiE 'does not exist|no such file|unable to open config file|Is there a repository' "$err_file"; then
			hsb_log ship "making the restic repository $LAN_TARGET"
			restic init >/dev/null 2>>"$err_file" || true
		fi
	fi
	out=$(restic backup --json --quiet --host "$RESTIC_HOST" --tag hailstorm --exclude "$BACKUP_DIR/dumps/.tmp-*" \
		--exclude "$BACKUP_DIR/state/restic-cache" --exclude "$BACKUP_DIR/state/*.lock" "$BACKUP_DIR" 2>"$err_file")
	rc=$?
	if [ $rc -ne 0 ] && grep -qi 'locked' "$err_file"; then
		# a lock left by a copy that was killed: restic unlock removes stale locks only
		restic unlock >/dev/null 2>&1
		out=$(restic backup --json --quiet --host "$RESTIC_HOST" --tag hailstorm --exclude "$BACKUP_DIR/dumps/.tmp-*" \
			--exclude "$BACKUP_DIR/state/restic-cache" --exclude "$BACKUP_DIR/state/*.lock" "$BACKUP_DIR" 2>"$err_file")
		rc=$?
	fi
	summary=$(echo "$out" | jq -c 'select(.message_type == "summary")' 2>/dev/null | tail -n 1)
	has_summary=0
	if [ -n "$summary" ]; then has_summary=1; else summary='{}'; fi
	# exit 3: some files could not be read (the stream's file growing is not that); the snapshot exists
	if [ $rc -eq 0 ] || { [ $rc -eq 3 ] && [ $has_summary = 1 ]; }; then
		ok=1
		detail=$(jq -c --arg m restic --arg t "$LAN_TARGET" '{method: $m, target: $t, snapshot: .snapshot_id,
			files_new: .files_new, files_changed: .files_changed, bytes_added: .data_added, total_bytes: .total_bytes_processed}' <<<"$summary")
		[ $rc -eq 3 ] && detail=$(jq -c --arg w "$(head -c 300 "$err_file")" '. + {warning: $w}' <<<"$detail")
		# forget and prune, every RESTIC_PRUNE_DAYS
		last_prune=$(cat "$BACKUP_DIR/state/last_prune" 2>/dev/null || echo 0)
		if [ $(($(hsb_now) - last_prune)) -ge $((RESTIC_PRUNE_DAYS * 86400)) ]; then
			hsb_log ship "restic forget --prune"
			if restic forget --host "$RESTIC_HOST" --tag hailstorm --keep-within "$RESTIC_KEEP_WITHIN" --keep-daily 35 \
				--keep-weekly 5 --keep-monthly 12 --prune >/dev/null 2>>"$err_file"; then
				hsb_now >"$BACKUP_DIR/state/last_prune"
				detail=$(jq -c '. + {pruned: true}' <<<"$detail")
			else
				detail=$(jq -c --arg e "$(tail -n 2 "$err_file" | tr '\n' ' ')" '. + {prune_error: $e}' <<<"$detail")
			fi
		fi
	else
		detail=$(hsb_json method restic target "$LAN_TARGET" exit "json:$rc" error "$(tail -n 3 "$err_file" | tr '\n' ' ' | head -c 600)")
	fi
	;;
rsync)
	rsync_args=(-a --partial --delete-after --max-delete="$LAN_MAX_DELETE" --stats
		--exclude '/dumps/.tmp-*' --exclude '/state/*.lock' --exclude '/state/restic-cache/')
	if rsync_ssh; then
		rsync_args+=(-e "${ssh_cmd[*]}")
	else
		mkdir -p "$LAN_TARGET" 2>"$err_file"
	fi
	out=$(rsync "${rsync_args[@]}" "$BACKUP_DIR/" "$LAN_TARGET/" 2>"$err_file")
	rc=$?
	# 24: files vanished while copying (retention ran): the copy is good
	if [ $rc -eq 0 ] || [ $rc -eq 24 ]; then
		ok=1
		sent=$(echo "$out" | sed -n 's/^Total transferred file size: \([0-9,]*\).*/\1/p' | tr -d ,)
		nfiles=$(echo "$out" | sed -n 's/^Number of regular files transferred: \([0-9,]*\).*/\1/p' | tr -d ,)
		detail=$(hsb_json method rsync target "$LAN_TARGET" bytes_sent "json:${sent:-0}" files_sent "json:${nfiles:-0}")
	else
		why=$(tail -n 3 "$err_file" | tr '\n' ' ' | head -c 600)
		[ $rc -eq 25 ] && why="stopped at LAN_MAX_DELETE ($LAN_MAX_DELETE) deletions: did the backup disk lose files? $why"
		detail=$(hsb_json method rsync target "$LAN_TARGET" exit "json:$rc" error "$why")
	fi
	;;
esac

secs=$(($(hsb_now) - started))
detail=$(jq -c --argjson s "$secs" --arg m "$mode" --arg bl "$(hsb_last_binlog "$BACKUP_DIR/binlog")" \
	'. + {seconds: $s, mode: $m, binlog: $bl}' <<<"$detail")

if [ $ok = 1 ]; then
	hsb_now >"$BACKUP_DIR/state/last_ship_ok"
	[ "$mode" = scheduled ] || hsb_log ship "copied to $LAN_TARGET in ${secs}s"
else
	hsb_log ship "FAILED: $(jq -r .error <<<"$detail")"
fi

if [ "$mode" = request ]; then
	hsb_run_end "$id" "$ok" "$detail"
elif [ "$mode" = scheduled ] && [ $ok = 1 ]; then
	# coalesce: the newest archive row, when it is a good scheduled one of the last ARCHIVE_COALESCE_S seconds
	n=$(hsb_sql "UPDATE hs_backup_runs SET ended_at = NOW(3), updated_at = NOW(3),
		detail = JSON_SET($(hsb_sql_quote "$detail"), '\$.count', COALESCE(JSON_VALUE(detail, '\$.count'), 1) + 1)
		WHERE id = (SELECT id FROM (SELECT MAX(id) AS id FROM hs_backup_runs WHERE kind = 'archive') m)
		AND state = 'done' AND ok = 1 AND requested_by = 'system' AND JSON_VALUE(detail, '\$.mode') = 'scheduled'
		AND started_at > NOW(3) - INTERVAL $ARCHIVE_COALESCE_S SECOND; SELECT ROW_COUNT();" 2>/dev/null | tail -n 1)
	if [ "$n" != 1 ]; then
		hsb_run_record archive 1 "$(jq -c '. + {count: 1}' <<<"$detail")" || true
	fi
else
	hsb_run_record archive "$ok" "$detail" "${HSB_WHO:-system}" || true
fi
[ $ok = 1 ]
