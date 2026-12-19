#!/bin/bash
# Checks the archived binary log has no gap (slice D5-10's live check: "GTIDs continuous"). Decodes every file of the
# archive with mariadb-binlog (headers only: --base64-output=decode-rows, no row bodies, --skip-annotate-row-events: no
# row event's SQL) and checks:
#
#   - the file numbers are consecutive (main-bin.000007, .000008, ...);
#   - per GTID domain, every transaction's sequence number is the previous one + 1, across files too: each file's
#     "Gtid list" (the position before its first event) must equal the last GTID of the file before it;
#   - only the newest file may end in a read error (the stream is writing it).
#
#   check_gtids.sh [dir] [--from main-bin.000042]     dir: default $BACKUP_DIR/binlog
#   check_gtids.sh --text <file>                      a decoded text instead (lines "==FILE <name>" between files;
#                                                     the unit tests use it)
#
# Prints per domain the first and last GTID and the count, each problem, and PASS or FAIL (exit 0 or 1). Only event
# header lines count (lib.sh HSB_GTID_HEADER_ERE): a statement's text holding " GTID 1-1-5" is not a GTID.
set -u
here=$(dirname "$0")
. "$here/lib.sh"

dir=""
from=""
text=""
while [ $# -gt 0 ]; do
	case "$1" in
	--from) from=$2; shift 2 ;;
	--text) text=$2; shift 2 ;;
	-h | --help) sed -n '2,17p' "$0"; exit 0 ;;
	*) dir=$1; shift ;;
	esac
done

check() {
	# the patterns through the environment: awk -v would read their backslashes as escapes
	HSB_G=$HSB_GTID_HEADER_ERE HSB_L=$HSB_GTID_LIST_HEADER_ERE awk '
	BEGIN { ghdr = ENVIRON["HSB_G"]; lhdr = ENVIRON["HSB_L"] }
	function problem(msg) { problems++; print "PROBLEM " msg }
	/^==FILE / {
		file = $2; nfiles++
		files[nfiles] = file
		num = file; sub(/^.*\./, "", num); num = num + 0
		if (nfiles > 1 && num != prevnum + 1) problem("file numbers jump: " prevfile " -> " file)
		prevnum = num; prevfile = file
		listed = 0
		next
	}
	/^ERROR:/ { readerr[file] = 1; errline[file] = $0; next }
	$0 ~ lhdr {
		if (listed) next
		listed = 1
		s = $0; sub(/.*Gtid list \[/, "", s); sub(/\].*/, "", s)
		n = split(s, parts, /,[ ]*/)
		for (i = 1; i <= n; i++) {
			if (parts[i] !~ /^[0-9]+-[0-9]+-[0-9]+$/) continue
			split(parts[i], g, "-")
			d = g[1]; q = g[3] + 0
			if (d in last) {
				if (q > last[d]) problem(file " starts after " d "-" q " but the file before ended at " d "-" last[d] ": " (q - last[d]) " transaction(s) missing")
				else if (q < last[d]) problem(file " starts at " d "-" q ", before the file before ended (" d "-" last[d] ")")
			} else {
				last[d] = q; base[d] = q
			}
		}
		next
	}
	$0 ~ ghdr {
		s = $0; sub(/.*[ \t]GTID /, "", s); sub(/[^0-9-].*/, "", s)
		split(s, g, "-")
		d = g[1]; q = g[3] + 0
		if (d in last) {
			if (q != last[d] + 1) {
				if (q > last[d]) problem(file ": " d "-" q " follows " d "-" last[d] ": " (q - last[d] - 1) " transaction(s) missing")
				else problem(file ": " d "-" q " follows " d "-" last[d] ": out of order")
			}
		}
		if (!(d in first)) first[d] = g[1] "-" g[2] "-" q
		lastfull[d] = g[1] "-" g[2] "-" q
		last[d] = q; count[d]++
		next
	}
	END {
		for (i = 1; i < nfiles; i++) if (readerr[files[i]]) problem(files[i] " (not the newest) ends in a read error: " errline[files[i]])
		if (nfiles == 0) problem("no binary log file")
		printf "files %d (%s .. %s)\n", nfiles, files[1], files[nfiles]
		for (d in count) printf "domain %s: %s .. %s, %d transaction(s)\n", d, first[d], lastfull[d], count[d]
		if (problems) { print "FAIL " problems " problem(s)"; exit 1 }
		print "PASS"
	}'
}

if [ -n "$text" ]; then
	check <"$text"
	exit $?
fi

if [ -z "$dir" ]; then
	hsb_load_config || exit 2
	dir=$BACKUP_DIR/binlog
fi
files=$(find "$dir" -maxdepth 1 -type f -regextype posix-extended -regex '.*/[^/]+\.[0-9]{6,}$' -printf '%f\n' | sort -t. -k2,2n)
if [ -n "$from" ]; then
	files=$(echo "$files" | awk -v f="$from" '$0 == f { on = 1 } on')
fi
for f in $files; do
	echo "==FILE $f"
	mariadb-binlog --base64-output=decode-rows --skip-annotate-row-events "$dir/$f" 2>&1 |
		grep -E "$HSB_GTID_LIST_HEADER_ERE|$HSB_GTID_HEADER_ERE|^ERROR:"
done | check
