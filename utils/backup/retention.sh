#!/bin/bash
# What the backup disk keeps (docs/server/hot-patch-ops.md 12.3, slice D5-10):
#
#   dumps     DUMP_KEEP_DAILY (7) daily, DUMP_KEEP_WEEKLY (5) weekly, DUMP_KEEP_MONTHLY (12) monthly: the newest dump
#             of each of the newest N days, ISO weeks and months (restic's --keep-daily/weekly/monthly rule); the
#             newest dump always. A dump folder is <YYYY-MM-DDTHHMMSSZ>
#   runtime   runtime.sql.zst only in dumps of the last RUNTIME_KEEP_DAYS (7) days
#   binlogs   files older than BINLOG_KEEP_DAYS (35) days by time written, never the two newest (the stream's)
#   leftovers dumps/.tmp-* older than a day (a dump that died)
#   runs      hs_backup_runs rows older than RUNS_KEEP_DAYS (400)
#
#   retention.sh plan                 prints what would go ("drop <path>")
#   retention.sh apply                deletes it, prints the same lines
#   retention.sh keep-dumps           reads dump names on stdin, prints those kept (the rule alone, for the tests)
#
# The LAN copy follows: rsync mirrors the disk (bounded by LAN_MAX_DELETE); restic keeps its own snapshots
# (ship.sh).
set -u
. "$(dirname "$0")/lib.sh"

# stdin: dump names; $1 daily $2 weekly $3 monthly. Prints the names kept, newest first.
keep_dumps() {
	local daily=$1 weekly=$2 monthly=$3
	grep -E '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{6}Z$' | sort -r | while read -r n; do
		d=${n:0:10}
		printf '%s %s %s %s\n' "$n" "$d" "$(date -u -d "$d" +%G-%V)" "${d:0:7}"
	done | awk -v daily="$daily" -v weekly="$weekly" -v monthly="$monthly" '
		{
			keep = (NR == 1)
			if (!($2 in days) && nd < daily) { days[$2] = 1; nd++; keep = 1 }
			if (!($3 in weeks) && nw < weekly) { weeks[$3] = 1; nw++; keep = 1 }
			if (!($4 in months) && nm < monthly) { months[$4] = 1; nm++; keep = 1 }
			if (keep) print $1
		}'
}

plan() {
	local dumps="$BACKUP_DIR/dumps" n kept
	if [ -d "$dumps" ]; then
		kept=$(find "$dumps" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | keep_dumps "$DUMP_KEEP_DAILY" "$DUMP_KEEP_WEEKLY" "$DUMP_KEEP_MONTHLY")
		find "$dumps" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | grep -E '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{6}Z$' | sort |
			while read -r n; do
				echo "$kept" | grep -qxF "$n" || echo "drop $dumps/$n"
			done
		local cutoff
		cutoff=$(date -u -d "-$RUNTIME_KEEP_DAYS days" +%Y-%m-%dT%H%M%SZ)
		find "$dumps" -mindepth 2 -maxdepth 2 -type f -name runtime.sql.zst -printf '%P\n' | sort | while read -r p; do
			n=${p%%/*}
			[[ "$n" < "$cutoff" ]] && echo "drop $dumps/$p"
		done
		find "$dumps" -mindepth 1 -maxdepth 1 -type d -name '.tmp-*' -mmin +1440 -printf "drop $dumps/%f\n"
	fi
	local bl="$BACKUP_DIR/binlog"
	if [ -d "$bl" ]; then
		local newest
		newest=$(find "$bl" -maxdepth 1 -type f -regextype posix-extended -regex '.*/[^/]+\.[0-9]{6,}$' -printf '%f\n' | sort -t. -k2,2n | tail -n 2)
		find "$bl" -type f -mtime "+$((BINLOG_KEEP_DAYS - 1))" -printf '%P\n' | sort | while read -r p; do
			case "$p" in */*) ;; *) echo "$newest" | grep -qxF "$p" && continue ;; esac
			echo "drop $bl/$p"
		done
		# an old-* folder left empty
		find "$bl" -mindepth 1 -maxdepth 1 -type d -name 'old-*' -empty -printf "drop $bl/%f\n"
	fi
}

apply() {
	local line p
	plan | while read -r line; do
		p=${line#drop }
		case "$p" in "$BACKUP_DIR"/*) ;; *) continue ;; esac
		# a dropped runtime file in a dump: SHA256SUMS and the manifest stay (they name what was dumped)
		rm -rf -- "$p" && echo "$line"
	done
	hsb_runs_prune || true
}

case "${1:-}" in
keep-dumps)
	hsb_defaults
	keep_dumps "$DUMP_KEEP_DAILY" "$DUMP_KEEP_WEEKLY" "$DUMP_KEEP_MONTHLY"
	;;
plan | apply)
	hsb_load_config || exit 2
	hsb_check_volume || exit 1
	"$1"
	;;
*)
	sed -n '2,20p' "$0" >&2
	exit 2
	;;
esac
