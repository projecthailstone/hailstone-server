#!/bin/bash
# Unit tests of the backup scripts (slice D5-10): no database, no network. Run by the C++ suite
# (tests/hs_control_backups_test.h, BackupScriptsTest) and by hand:
#
#   bash utils/backup/tests/run_tests.sh       prints "ok <name>" / "FAIL <name>: ..." and "N passed, M failed"
#
# Needs bash, jq, GNU date/find/stat, awk (mawk or gawk). The rsync case runs only where rsync is installed (the
# backup image has it).
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap '[ -n "${KEEP_WORK:-}" ] || rm -rf "$work"' EXIT
pass=0
fail=0

ok() { pass=$((pass + 1)); echo "ok $1"; }
bad() { fail=$((fail + 1)); echo "FAIL $1: $2"; }
check() { # name, expected, actual
	if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "expected [$2], got [$3]"; fi
}

# A config of the test's own: the backup disk in $work, no database (hsb_sql fails quietly).
conf=$work/backup.conf
cat >"$conf" <<EOF
BACKUP_DIR=$work/disk
DB_HOST=127.0.0.1
DB_PORT=1
DB_DEFAULTS_FILE=$work/none.cnf
EOF
export HS_BACKUP_CONF=$conf

# --- configuration ---

(. "$here/lib.sh" && HS_BACKUP_CONF=$here/backup.conf.example hsb_load_config >/dev/null) && ok config_example_loads ||
	bad config_example_loads "the example does not load"
out=$(. "$here/lib.sh" && hsb_load_config >/dev/null && echo "$BACKUP_DIR $RUNS_SCHEMA $LAN_METHOD $DUMP_AT $BINLOG_SERVER_ID")
check config_defaults "$work/disk peq none 04:00 900" "$out"
out=$(export DUMP_AT=05:30 && . "$here/lib.sh" && hsb_load_config >/dev/null && echo "$DUMP_AT")
check config_env_wins "05:30" "$out"

try_conf() { # extra line -> exit code of hsb_load_config
	cp "$conf" "$work/c2"
	echo "$1" >>"$work/c2"
	(. "$here/lib.sh" && hsb_load_config "$work/c2" >/dev/null 2>&1)
	echo $?
}
check config_unknown_key 1 "$(try_conf 'DUMP_ATT=04:00')"
check config_bad_time 1 "$(try_conf 'DUMP_AT=25:00')"
check config_bad_number 1 "$(try_conf 'LAN_EVERY_S=5m')"
check config_bad_schema 1 "$(try_conf 'PLAYER_SCHEMA=peq;drop')"
check config_lan_needs_target 1 "$(try_conf 'LAN_METHOD=rsync')"
check config_no_cloud_s3 1 "$(printf 'LAN_METHOD=restic\nLAN_TARGET=s3:s3.amazonaws.com/bucket' >"$work/x"; try_conf "$(cat "$work/x")")"
check config_no_cloud_b2 1 "$(printf 'LAN_METHOD=restic\nLAN_TARGET=b2:bucket:/x' >"$work/x"; try_conf "$(cat "$work/x")")"
check config_no_cloud_method 1 "$(try_conf 'LAN_METHOD=s3')"
check config_lan_sftp 0 "$(printf 'LAN_METHOD=restic\nLAN_TARGET=sftp:backup@10.0.0.30:/srv/r' >"$work/x"; try_conf "$(cat "$work/x")")"
check config_lan_rsync_ssh 0 "$(printf 'LAN_METHOD=rsync\nLAN_TARGET="backup@nas:/srv/m"' >"$work/x"; try_conf "$(cat "$work/x")")"
out=$(. "$here/lib.sh" && cp "$conf" "$work/c3" && echo 'LAN_TARGET="/lan/a b"' >>"$work/c3" && hsb_load_config "$work/c3" >/dev/null && echo "$LAN_TARGET")
check config_quotes "/lan/a b" "$out"
# a rest-server on the LAN is a LAN copy; a host outside the LAN is refused unless LAN_TRUST_HOST names it
lan_try() { printf 'LAN_METHOD=%s\nLAN_TARGET=%s%s' "$1" "$2" "${3:+\nLAN_TRUST_HOST=$3}" >"$work/x"; try_conf "$(printf "$(cat "$work/x")")"; }
check config_lan_rest_ip 0 "$(lan_try restic rest:http://10.0.0.30:8000/)"
check config_lan_rest_name 0 "$(lan_try restic rest:https://user:pw@nas.lan:8000/repo)"
check config_lan_rest_public 1 "$(lan_try restic rest:https://repo.example.com/)"
check config_lan_sftp_public 1 "$(lan_try restic sftp:u123@u123.your-storagebox.de:/backup)"
check config_lan_sftp_trusted 0 "$(lan_try restic sftp:hsb@nas.example.org:/r nas.example.org)"
check config_lan_sftp_url 1 "$(lan_try restic sftp://hsb@203.0.113.5:2222//r)"
check config_lan_rsync_public 1 "$(lan_try rsync backup@8.8.8.8:/m)"
check config_lan_rsync_172 0 "$(lan_try rsync backup@172.20.0.5:/m)"
check config_lan_rsync_172_out 1 "$(lan_try rsync backup@172.32.0.5:/m)"
check config_lan_local 0 "$(lan_try restic local:/lan/restic)"
check config_lan_localhost 0 "$(lan_try restic sftp:hsb@localhost:/r)"
check config_lan_ipv6_ula 0 "$(lan_try restic 'sftp:hsb@[fd00::5]:/r')"
out=$(. "$here/lib.sh" && for t in rest:http://192.168.1.2:8000/ 'sftp:a@[fd00::1]:/x' sftp://a@h:22//x 'b@nas:/m' /lan/x; do printf '%s,' "$(hsb_lan_host "$t")"; done)
check lan_host_parse "192.168.1.2,fd00::1,h,nas,," "$out"
check config_bad_checksum_table 1 "$(try_conf 'CHECKSUM_TABLES=account x;y')"

# --- the dump's position and checksums ---

out=$(printf -- "-- MariaDB dump\n-- CHANGE MASTER TO MASTER_LOG_FILE='main-bin.000002', MASTER_LOG_POS=75792;\nINSERT 1;\n-- SET GLOBAL gtid_slave_pos='0-1-3,1-1-1234';\n" |
	(. "$here/lib.sh" && hsb_dump_position))
check dump_position "0-1-3,1-1-1234	main-bin.000002	75792" "$out"
printf -- "-- MariaDB dump\nINSERT 1;\n" | (. "$here/lib.sh" && hsb_dump_position >/dev/null)
check dump_position_missing 1 $?
out=$(printf 'Binlog_snapshot_file\tmain-bin.000003\nBinlog_snapshot_position\t4567\npeq.account\t12345\npeq.character_data\tNULL\nin_transaction\t1\n' |
	(. "$here/lib.sh" && hsb_checksums_json 1-1-77))
check checksums_json '{"gtid":"1-1-77","binlog_file":"main-bin.000003","binlog_pos":4567,"consistent":true,"tables":{"peq.account":12345,"peq.character_data":null}}' "$out"
out=$(printf 'peq.account\t1\nin_transaction\t0\n' | (. "$here/lib.sh" && hsb_checksums_json) | jq -c '[.consistent, .gtid]')
check checksums_not_consistent '[false,""]' "$out"

# --- the schedule ---

out=$(. "$here/lib.sh" && DUMP_AT=04:00 && for t in 03:59 04:00 04:01 23:00 00:00; do hsb_past_dump_at "$t" && printf 1 || printf 0; done)
check past_dump_at 01110 "$out"
mkdir -p "$work/dumps0"
check dump_age_none "" "$(. "$here/lib.sh" && hsb_newest_dump_age "$work/dumps0")"
mkdir -p "$work/dumps0/$(date -u -d '30 hours ago' +%Y-%m-%dT%H%M%SZ)" "$work/dumps0/.tmp-$(date -u +%Y-%m-%dT%H%M%SZ)"
out=$(. "$here/lib.sh" && hsb_newest_dump_age "$work/dumps0")
[ "${out:-0}" -ge 108000 ] && [ "$out" -lt 108100 ] && ok dump_age_old || bad dump_age_old "[$out]"
mkdir -p "$work/dumps0/$(date -u -d '2 hours ago' +%Y-%m-%dT%H%M%SZ)"
out=$(. "$here/lib.sh" && hsb_newest_dump_age "$work/dumps0")
[ "${out:-0}" -ge 7200 ] && [ "$out" -lt 7300 ] && ok dump_age_newest || bad dump_age_newest "[$out]"

# --- runs whose process is gone ---

export HSB_RUN_DIR=$work/runs
(. "$here/lib.sh" && hsb_run_own 41 && [ -f "$HSB_RUN_DIR/41.pid" ] && hsb_run_alive 41) && ok run_own_alive || bad run_own_alive "no live pid file"
check run_own_removed_on_exit "" "$(ls "$HSB_RUN_DIR" 2>/dev/null)"
(. "$here/lib.sh" && ! hsb_run_alive 42) && ok run_alive_no_file || bad run_alive_no_file "alive without a pid file"
sh -c 'exit 0' &
deadpid=$!
wait "$deadpid"
echo "$deadpid" >"$HSB_RUN_DIR/43.pid"
(. "$here/lib.sh" && ! hsb_run_alive 43) && ok run_alive_dead_pid || bad run_alive_dead_pid "a dead pid counts as alive"
unset HSB_RUN_DIR

# --- SQL and JSON helpers ---

out=$(. "$here/lib.sh" && hsb_sql_quote "it's a \\ test")
check sql_quote "'it\\'s a \\\\ test'" "$out"
out=$(. "$here/lib.sh" && hsb_json error "a \"q\"" n json:5 o 'json:{"a":1}')
check json_build '{"error":"a \"q\"","n":5,"o":{"a":1}}' "$out"

# --- the backup disk ---

(. "$here/lib.sh" && hsb_load_config >/dev/null && hsb_check_volume >/dev/null 2>&1)
check volume_needs_marker 1 $?
mkdir -p "$work/disk" && touch "$work/disk/.hs-backup-volume"
(. "$here/lib.sh" && hsb_load_config >/dev/null && hsb_check_volume) && [ -d "$work/disk/binlog" ] && ok volume_ready ||
	bad volume_ready "no binlog folder"

# --- dump retention ---

# a dump every day for 400 days up to 2026-12-14, two on the last day
names=$work/names
: >"$names"
for i in $(seq 0 399); do
	echo "$(date -u -d "2026-12-14 -$i days" +%Y-%m-%d)T040000Z" >>"$names"
done
echo "2026-12-14T130000Z" >>"$names"
kept=$(DUMP_KEEP_DAILY=7 DUMP_KEEP_WEEKLY=5 DUMP_KEEP_MONTHLY=12 "$here/retention.sh" keep-dumps <"$names")
check keep_newest "2026-12-14T130000Z" "$(echo "$kept" | head -n 1)"
check keep_not_older_same_day "" "$(echo "$kept" | grep -x '2026-12-14T040000Z')"
check keep_daily_7 7 "$(echo "$kept" | awk '$0 >= "2026-12-08"' | wc -l | tr -d ' ')"
# monthly: the newest of each of the 12 newest months (2026-01 .. 2026-12), so the oldest kept is 2026-01-31
check keep_oldest_monthly "2026-01-31T040000Z" "$(echo "$kept" | tail -n 1)"
# weekly: Sundays (the newest day of each ISO week) of the 5 newest weeks; 2026-12-14 is a Monday
for d in 2026-12-13 2026-12-06 2026-11-29 2026-11-22; do
	echo "$kept" | grep -qx "${d}T040000Z" || bad keep_weekly "week ending $d not kept"
done
check keep_total 21 "$(echo "$kept" | wc -l | tr -d ' ')"
check keep_ignores_junk "" "$(printf 'x\n.tmp-2026-12-14T040000Z\n' | "$here/retention.sh" keep-dumps)"

# --- retention on the disk ---

d=$work/disk
mkdir -p "$d/dumps/2026-12-14T040000Z" "$d/dumps/2025-01-01T040000Z" "$d/dumps/.tmp-2026-12-01T040000Z" "$d/binlog/old-x"
touch "$d/dumps/2026-12-14T040000Z/runtime.sql.zst" "$d/dumps/2025-01-01T040000Z/runtime.sql.zst"
touch -d '3 days ago' "$d/dumps/.tmp-2026-12-01T040000Z"
for n in 1 2 3 4; do touch -d '40 days ago' "$d/binlog/main-bin.00000$n"; done
touch -d '40 days ago' "$d/binlog/old-x/main-bin.000009"
touch "$d/binlog/main-bin.000005"
# one of each: only the newest dump stays (with the defaults both would: 2 days < 7 daily)
plan=$(DUMP_KEEP_DAILY=1 DUMP_KEEP_WEEKLY=1 DUMP_KEEP_MONTHLY=1 "$here/retention.sh" plan)
echo "$plan" | grep -qx "drop $d/dumps/2025-01-01T040000Z" && ok retention_old_dump || bad retention_old_dump "$plan"
echo "$plan" | grep -qx "drop $d/dumps/2026-12-14T040000Z" && bad retention_keeps_new "$plan" || ok retention_keeps_new
echo "$plan" | grep -qx "drop $d/dumps/.tmp-2026-12-01T040000Z" && ok retention_tmp || bad retention_tmp "$plan"
# 40 days old: all but the two newest (000004, old too, and 000005), and the old-x file
check retention_binlogs "drop $d/binlog/main-bin.000001 drop $d/binlog/main-bin.000002 drop $d/binlog/main-bin.000003 drop $d/binlog/old-x/main-bin.000009" \
	"$(echo "$plan" | grep binlog | tr '\n' ' ' | sed 's/ $//')"
mkdir -p "$d/dumps/2026-11-30T040000Z" && touch "$d/dumps/2026-11-30T040000Z/runtime.sql.zst"
plan=$("$here/retention.sh" plan)
echo "$plan" | grep -qx "drop $d/dumps/2026-11-30T040000Z/runtime.sql.zst" && ok retention_runtime_7_days || bad retention_runtime_7_days "$plan"
"$here/retention.sh" apply >/dev/null 2>&1
[ ! -e "$d/binlog/main-bin.000001" ] && [ -e "$d/binlog/main-bin.000004" ] && [ -e "$d/dumps/2026-11-30T040000Z" ] &&
	[ ! -e "$d/dumps/2026-11-30T040000Z/runtime.sql.zst" ] && ok retention_apply || bad retention_apply "$(find "$d" | sort)"

# --- the stream's start and position ---

rm -rf "$d/binlog" && mkdir -p "$d/binlog"
srv=$work/server_binlogs
export HSB_TEST_SERVER_BINLOGS=$srv
# the heads' Gtid lists (SHOW BINLOG EVENTS on the server, mariadb-binlog here)
sgl=$work/server_gtid_lists
lgl=$work/local_gtid_lists
export HSB_TEST_SERVER_GTID_LISTS=$sgl HSB_TEST_LOCAL_GTID_LISTS=$lgl
printf 'main-bin.000003\t[1-1-5]\nmain-bin.000004\t[1-1-9]\n' >"$sgl"
cp "$sgl" "$lgl"
printf 'main-bin.000003\t1000\nmain-bin.000004\t500\n' >"$srv"
check stream_start_empty "main-bin.000003	start" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
head -c 1000 /dev/zero >"$d/binlog/main-bin.000003"
check stream_resume "main-bin.000003	resume" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
check stream_status_lag 500 "$("$here/binlog_stream.sh" status | jq .lag_bytes)"
head -c 200 /dev/zero >"$d/binlog/main-bin.000004"
check stream_status_lag_partial 300 "$("$here/binlog_stream.sh" status | jq .lag_bytes)"
check stream_status_file "main-bin.000004 200 2" "$("$here/binlog_stream.sh" status | jq -r '"\(.file) \(.bytes) \(.files)"')"
# the client's error is never taken for a list: no decision, nothing moved
printf 'ERROR 2002 (HY000): Can'"'"'t connect to server on '"'"'db'"'"' (115)\n' >"$srv"
"$here/binlog_stream.sh" decide >/dev/null 2>&1
check stream_error_not_a_list 1 $?
[ -f "$d/binlog/main-bin.000004" ] && ok stream_error_moves_nothing || bad stream_error_moves_nothing "$(find "$d/binlog" | sort)"
check stream_status_server_down false "$("$here/binlog_stream.sh" status | jq .server_ok)"
# the same name is a resume only when it is the same file: same head, the server's no shorter
printf 'main-bin.000003\t1000\nmain-bin.000004\t500\n' >"$srv"
check stream_resume_same_head "main-bin.000004	resume" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
check stream_heads "main-bin.000004 local=[1-1-9] server=[1-1-9]" "$("$here/binlog_stream.sh" heads)"
printf 'main-bin.000003\t[1-1-5]\n' >"$sgl"
check stream_head_unreadable "main-bin.000004	resume" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
"$here/binlog_stream.sh" decide 2>&1 >/dev/null | grep -q '^WARNING cannot read the head' && ok stream_head_unreadable_warns ||
	bad stream_head_unreadable_warns "no warning"
"$here/binlog_stream.sh" heads >/dev/null
check stream_heads_unreadable 1 $?
[ -f "$d/binlog/main-bin.000004" ] && ok stream_head_unreadable_moves_nothing || bad stream_head_unreadable_moves_nothing "$(find "$d/binlog" | sort)"
# the server's numbering restarted and reached 000004 again: other transactions under the same name
printf 'main-bin.000001\t[]\nmain-bin.000004\t[1-1-2]\n' >"$sgl"
printf 'main-bin.000001\t900\nmain-bin.000002\t900\nmain-bin.000003\t900\nmain-bin.000004\t900\n' >"$srv"
check stream_same_name_other_head "main-bin.000001	reset" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
[ -z "$(find "$d/binlog" -maxdepth 1 -type f)" ] && [ "$(find "$d/binlog" -path '*/old-*/main-bin.000004' | wc -l)" = 1 ] &&
	ok stream_same_name_moves_old || bad stream_same_name_moves_old "$(find "$d/binlog" | sort)"
# the same head but the server's file is shorter than ours: not the file we copied
rm -rf "$d/binlog"/old-*
head -c 1000 /dev/zero >"$d/binlog/main-bin.000004"
printf 'main-bin.000004\t[1-1-9]\n' >"$sgl"
printf 'main-bin.000004\t300\n' >"$srv"
check stream_same_name_shorter "main-bin.000004	reset" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
rm -rf "$d/binlog"/old-*
head -c 200 /dev/zero >"$d/binlog/main-bin.000004"
printf 'main-bin.000007\t100\n' >"$srv"
check stream_gap "main-bin.000007	gap" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
check stream_status_unknown -1 "$("$here/binlog_stream.sh" status | jq .lag_bytes)"
printf 'main-bin.000001\t100\n' >"$srv"
check stream_reset "main-bin.000001	reset" "$("$here/binlog_stream.sh" decide 2>/dev/null)"
[ -z "$(find "$d/binlog" -maxdepth 1 -type f)" ] && [ "$(find "$d/binlog" -path '*/old-*/main-bin.000004' | wc -l)" = 1 ] &&
	ok stream_reset_moves_old || bad stream_reset_moves_old "$(find "$d/binlog" | sort)"
unset HSB_TEST_SERVER_BINLOGS

# --- the GTID check ---

gt=$work/gtids
cat >"$gt" <<'EOF'
==FILE main-bin.000001
#261214  1:00:00 server id 1  end_log_pos 256 CRC32 0x1 	Gtid list []
#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 	GTID 1-1-1 trans
#261214  1:00:00 server id 1  end_log_pos 400 CRC32 0x3 	GTID 1-1-2 ddl thread_id=5
==FILE main-bin.000002
#261214  1:00:00 server id 1  end_log_pos 256 CRC32 0x4 	Gtid list [1-1-2]
#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x5 	GTID 1-1-3 trans
#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x5 	GTID 0-1-7 trans
ERROR: Error in Log_event::read_log_event(): 'read error', data_len: 100, event_type: 2
EOF
out=$("$here/check_gtids.sh" --text "$gt")
check gtids_pass 0 $?
echo "$out" | grep -q '^domain 1: 1-1-1 .. 1-1-3, 3 transaction' && ok gtids_summary || bad gtids_summary "$out"
sed 's/GTID 1-1-2 ddl/GTID 1-1-4 ddl/' "$gt" >"$work/g2"
"$here/check_gtids.sh" --text "$work/g2" >/dev/null
check gtids_missing 1 $?
sed 's/Gtid list \[1-1-2\]/Gtid list [1-1-5]/' "$gt" >"$work/g3"
out=$("$here/check_gtids.sh" --text "$work/g3")
check gtids_between_files 1 $?
echo "$out" | grep -q 'transaction(s) missing' && ok gtids_between_files_msg || bad gtids_between_files_msg "$out"
sed 's/main-bin.000002/main-bin.000004/' "$gt" >"$work/g4"
"$here/check_gtids.sh" --text "$work/g4" >/dev/null
check gtids_file_jump 1 $?
{ sed -n '1,4p' "$gt"; echo "ERROR: Error in Log_event::read_log_event(): 'read error'"; sed -n '5,$p' "$gt"; } >"$work/g5"
"$here/check_gtids.sh" --text "$work/g5" >/dev/null
check gtids_error_not_newest 1 $?
sed 's/GTID 1-1-3 trans/GTID 1-1-2 trans/' "$gt" >"$work/g6"
"$here/check_gtids.sh" --text "$work/g6" >/dev/null
check gtids_out_of_order 1 $?
# a player's text in a row event's annotate line or a DDL statement is not a GTID, a Gtid list or a read error
{ sed -n '1,3p' "$gt"
  printf "#Q> INSERT INTO mail (body) VALUES ('see\tGTID 1-1-5 and GTID 1-1-999999 trans')\n"
  printf "ALTER TABLE t COMMENT ' GTID 1-1-77777 ddl'\n"
  printf "#Q> INSERT INTO petitions VALUES ('Gtid list [1-1-900]', 'ERROR: x')\n"
  printf "#261214 x server id 1 \tGTID 1-1-123456 trans\n"
  sed -n '4,$p' "$gt"; } >"$work/g7"
out=$("$here/check_gtids.sh" --text "$work/g7")
check gtids_text_not_headers 0 $?
echo "$out" | grep -q '^domain 1: 1-1-1 .. 1-1-3, 3 transaction' && ok gtids_text_not_headers_summary || bad gtids_text_not_headers_summary "$out"

# --- a dump against a stand-in database (stub mariadb and mariadb-dump; where zstd is installed) ---

if command -v zstd >/dev/null && command -v flock >/dev/null; then
	stub=$work/stub
	mkdir -p "$stub"
	cat >"$stub/mariadb" <<'EOS'
#!/bin/bash
sql=""
while [ $# -gt 0 ]; do [ "$1" = -e ] && sql=$2; shift; done
case "$sql" in
*'information_schema.TABLES'*) echo "${RT_CONTENT_OK:-1}" ;;
*'SELECT @@version'*) printf '11.8.3-MariaDB\t1\n' ;;
*'CONSISTENT SNAPSHOT'*)
	printf 'Binlog_snapshot_file\tmain-bin.000004\nBinlog_snapshot_position\t3000\n'
	printf 'peq.account\t111\npeq.character_data\t222\nin_transaction\t1\n' ;;
*BINLOG_GTID_POS*) printf '1-1-55\n' ;;
*) echo "ERROR 1146: no runs table here" >&2; exit 1 ;;
esac
EOS
	cat >"$stub/mariadb-dump" <<'EOS'
#!/bin/bash
pos=1000 g=1-1-50
case " $* " in *" peq_runtime "*) pos=2000 g=1-1-60 ;; esac
echo "-- MariaDB dump"
echo "-- CHANGE MASTER TO MASTER_LOG_FILE='main-bin.000004', MASTER_LOG_POS=$pos;"
echo "CREATE DATABASE x; -- $*"
echo "-- SET GLOBAL gtid_slave_pos='$g';"
EOS
	chmod +x "$stub/mariadb" "$stub/mariadb-dump"
	rm -rf "$d/dumps" "$d/state/last_dump_day"
	PATH=$stub:$PATH MIN_FREE_MB=0 DUMP_AT=00:00 LAN_METHOD=none HSB_RUN_DIR=$work/runs2 "$here/dump.sh" manual >/dev/null 2>&1
	check dump_stub_ok 0 $?
	m=$(find "$d/dumps" -name MANIFEST.json | head -n 1)
	check dump_manifest_positions "2 1-1-50 1000 1-1-50 1-1-60 2000 peq,peq_logs" \
		"$(jq -r '"\(.format) \(.gtid) \(.binlog_pos) \(.files."player.sql.zst".gtid) \(.files."runtime.sql.zst".gtid) \(.files."runtime.sql.zst".binlog_pos) \(.files."player.sql.zst".schemas | join(","))"' "$m" 2>&1)"
	check dump_manifest_checksums '{"gtid":"1-1-55","binlog_file":"main-bin.000004","binlog_pos":3000,"consistent":true,"tables":{"peq.account":111,"peq.character_data":222}}' \
		"$(jq -c .checksums "$m" 2>&1)"
	(cd "$(dirname "$m")" && sha256sum -c --quiet SHA256SUMS) && ok dump_stub_sums || bad dump_stub_sums "SHA256SUMS"
	check dump_marks_day_past_dump_at "$(date +%F)" "$(cat "$d/state/last_dump_day" 2>/dev/null)"
	rm -rf "$d/dumps"
	RT_CONTENT_OK=0 PATH=$stub:$PATH MIN_FREE_MB=0 LAN_METHOD=none HSB_RUN_DIR=$work/runs2 "$here/dump.sh" manual >/dev/null 2>&1
	check dump_content_view_without_base 1 $?
	CONTENT_SCHEMA=peq_content PATH=$stub:$PATH MIN_FREE_MB=0 LAN_METHOD=none HSB_RUN_DIR=$work/runs2 "$here/dump.sh" manual >/dev/null 2>&1
	check dump_four_schemas 0 $?
	m=$(find "$d/dumps" -name MANIFEST.json | head -n 1)
	check dump_content_schema peq_content "$(jq -r '.files."content.sql.zst".schemas[]' "$m")"
	check dump_run_pid_removed "" "$(ls "$work/runs2" 2>/dev/null)"
else
	echo "skip the stub dump (no zstd here)"
fi

# a requested LAN copy claims its row before it waits for the lock (hs-backupd then sees it running, not requested)
if command -v flock >/dev/null; then
	stub2=$work/stub2
	mkdir -p "$stub2"
	cat >"$stub2/mariadb" <<'EOS'
#!/bin/bash
sql=""
while [ $# -gt 0 ]; do [ "$1" = -e ] && sql=$2; shift; done
echo "$sql" | tr '\n\t' '  ' >>"$SQL_LOG"; echo >>"$SQL_LOG"
case "$sql" in *ROW_COUNT*) echo 1 ;; esac
EOS
	chmod +x "$stub2/mariadb"
	exec 8>"$d/state/ship.lock"
	flock 8
	SQL_LOG=$work/sql.log PATH=$stub2:$PATH LAN_METHOD=rsync LAN_TARGET=$work/lan HSB_SHIP_WAIT_S=1 HSB_RUN_DIR=$work/runs3 \
		"$here/ship.sh" request 7 >/dev/null 2>&1
	check ship_request_lock_timeout 1 $?
	exec 8>&-
	check ship_request_claim_first "running done" \
		"$(grep -o "SET state = '[a-z]*'" "$work/sql.log" | sed "s/SET state = '\(.*\)'/\1/" | tr '\n' ' ' | sed 's/ $//')"
	grep "state = 'done'" "$work/sql.log" | grep -q 'did not finish' && ok ship_request_timeout_recorded || bad ship_request_timeout_recorded "$(cat "$work/sql.log")"
	check ship_request_pid_removed "" "$(ls "$work/runs3" 2>/dev/null)"
fi

# --- the LAN copy with rsync (where rsync is installed) ---

if command -v rsync >/dev/null && command -v flock >/dev/null; then
	mkdir -p "$d/dumps/2026-12-14T050000Z"
	echo data >"$d/dumps/2026-12-14T050000Z/player.sql.zst"
	echo partial >"$d/binlog/main-bin.000010"
	mkdir -p "$d/dumps/.tmp-x"
	LAN_METHOD=rsync LAN_TARGET=$work/lan "$here/ship.sh" manual >/dev/null 2>&1
	check rsync_ok 0 $?
	[ -f "$work/lan/dumps/2026-12-14T050000Z/player.sql.zst" ] && [ -f "$work/lan/binlog/main-bin.000010" ] &&
		[ ! -e "$work/lan/dumps/.tmp-x" ] && ok rsync_copied || bad rsync_copied "$(find "$work/lan" | sort)"
	# a disk that lost its files: the copy stops at LAN_MAX_DELETE instead of emptying the target
	for i in 1 2 3 4 5; do echo x >"$d/dumps/2026-12-14T050000Z/f$i"; done
	LAN_METHOD=rsync LAN_TARGET=$work/lan "$here/ship.sh" manual >/dev/null 2>&1
	rm -f "$d/dumps/2026-12-14T050000Z"/f*
	LAN_METHOD=rsync LAN_TARGET=$work/lan LAN_MAX_DELETE=2 "$here/ship.sh" manual >/dev/null 2>&1
	check rsync_max_delete 1 $?
	[ "$(find "$work/lan/dumps/2026-12-14T050000Z" -name 'f*' | wc -l)" -ge 3 ] && ok rsync_max_delete_kept ||
		bad rsync_max_delete_kept "$(find "$work/lan" | sort)"
	rm -f "$d/.hs-backup-volume"
	LAN_METHOD=rsync LAN_TARGET=$work/lan "$here/ship.sh" manual >/dev/null 2>&1
	check rsync_needs_marker 1 $?
	touch "$d/.hs-backup-volume"
else
	echo "skip rsync cases (no rsync here)"
fi

# --- the restore test (slice D5-11): GTID lists, choices, and a whole run against stand-ins ---

out=$(. "$here/lib.sh" && hsb_gtid_norm "1-1-5, 0-1-3,1-2-7,x,10-1-2")
check gtid_norm "0-1-3,1-2-7,10-1-2" "$out"
check gtid_merge "0-1-3,1-1-9" "$(. "$here/lib.sh" && hsb_gtid_merge "0-1-3,1-1-5" "1-1-9")"
check gtid_min "0-1-3,1-1-9,2-1-4" "$(. "$here/lib.sh" && hsb_gtid_min "0-1-3,1-1-50" "1-1-9,2-1-4")"
out=$(. "$here/lib.sh" && for p in "1-1-5|0-1-3,1-1-5" "1-1-6|1-1-5" "|1-1-5" "2-1-1|1-1-5" "0-1-3,1-1-4|1-1-5"; do
	hsb_gtid_le "${p%%|*}" "${p#*|}" && printf 1 || printf 0; done)
check gtid_le 10100 "$out"
check gtid_ahead "1-1-9" "$(. "$here/lib.sh" && hsb_gtid_ahead "0-1-3,1-1-5" "0-1-3,1-1-9")"
check gtid_ahead_none "" "$(. "$here/lib.sh" && hsb_gtid_ahead "1-1-9" "1-1-9")"
check gtid_ahead_new_domain "2-1-1" "$(. "$here/lib.sh" && hsb_gtid_ahead "1-1-9" "1-1-9,2-1-1")"
out=$(printf '#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 \tGTID 1-1-1 trans\n#261214 13:00:01 server id 1  end_log_pos 400 CRC32 0x3 \tGTID 1-1-2 ddl thread_id=5\n#261214 13:00:01 server id 1  end_log_pos 500 \tGTID 0-1-7\nGtid list [1-1-99]\n' |
	(. "$here/lib.sh" && hsb_gtids_last))
check gtids_last "0-1-7,1-1-2" "$out"
# only event headers: a row event's annotated SQL (a player's mail), a DDL statement's text and a header-like line
# that is not one are not GTIDs
out=$(printf '#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 \tGTID 1-1-1 trans\n#Q> INSERT INTO mail VALUES (\x27hi GTID 1-1-99999 trans\x27)\nALTER TABLE t COMMENT \x27\tGTID 1-1-88888\x27\n#x \tGTID 1-1-77777 ddl\n# at 400\n#Q> UPDATE x SET a = \x27\n#Q> #261214  1:00:00 server id 1  end_log_pos 1 \tGTID 1-1-66666 trans\x27\n' |
	(. "$here/lib.sh" && hsb_gtids_last))
check gtids_last_headers_only "1-1-1" "$out"
out=$(printf '#Q> x Gtid list [1-1-500]\n#261214  1:00:00 server id 1  end_log_pos 256 CRC32 0x1 \tGtid list [1-1-70, 0-1-3]\n#261214  1:00:00 server id 1  end_log_pos 256 \tGtid list [1-1-80]\n' |
	(. "$here/lib.sh" && hsb_gtid_list_first))
check gtid_list_first "0-1-3,1-1-70" "$out"
# DDL on another schema's table than its session's: found; on its own schema, a row event's SQL, a lookalike name: not
ddl_text=$(cat <<'EOT'
# at 100
#261214  1:00:00 server id 1  end_log_pos 150 CRC32 0x2 	GTID 1-1-10 trans
#Q> INSERT INTO peq_logs.mail VALUES ('x')
#261214  1:00:00 server id 1  end_log_pos 160 CRC32 0x2 	Table_map: `peq_logs`.`mail` mapped to number 5
# at 200
#261214  1:00:00 server id 1  end_log_pos 250 CRC32 0x3 	GTID 1-1-11 ddl thread_id=5
# at 250
#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x4 	Query	thread_id=5	exec_time=0	error_code=0	xid=0
use `peq`/*!*/;
SET TIMESTAMP=1765000000/*!*/;
ALTER TABLE character_data ADD COLUMN x INT
/*!*/;
#261214  1:00:00 server id 1  end_log_pos 350 CRC32 0x5 	GTID 1-1-12 ddl thread_id=5
#261214  1:00:00 server id 1  end_log_pos 400 CRC32 0x6 	Query	thread_id=5	exec_time=0	error_code=0	xid=0
SET TIMESTAMP=1765000001/*!*/;
ALTER TABLE `peq_logs` . `hs_mail`
  DROP COLUMN y
/*!*/;
#261214  1:00:00 server id 1  end_log_pos 450 CRC32 0x7 	GTID 1-1-13 ddl thread_id=5
use `peq_runtime`/*!*/;
DROP TABLE peq_runtimex.t, peq.zone_state
/*!*/;
#261214  1:00:00 server id 1  end_log_pos 500 CRC32 0x8 	GTID 1-1-14 ddl thread_id=5
DROP TABLE peq_runtime.t
/*!*/;
EOT
)
out=$(echo "$ddl_text" | (. "$here/lib.sh" && hsb_cross_schema_ddl "peq peq_logs peq_runtime"))
check cross_schema_ddl "1-1-12	peq	ALTER TABLE \`peq_logs\` . \`hs_mail\` DROP COLUMN y|1-1-13	peq_runtime	DROP TABLE peq_runtimex.t, peq.zone_state" "$(echo "$out" | paste -sd'|' -)"
check restore_need_mb "4111" "$(. "$here/lib.sh" && hsb_load_config >/dev/null && RESTORE_MIN_FREE_MB=4096 RESTORE_FREE_FACTOR=15 && hsb_restore_need_mb 1048576)"
check binlog_lowest "main-bin.000009" "$(. "$here/lib.sh" && hsb_binlog_lowest main-bin.000010 main-bin.000009 main-bin.000100)"
out=$(. "$here/lib.sh" && hsb_load_config >/dev/null && RESTORE_WEEKDAY=7 RESTORE_AT=05:00 && for c in "7 05:00 x d" "7 04:59 x d" "6 23:00 x d" "7 06:00 d d"; do
	set -- $c; hsb_restore_due "$1" "$2" "$3" "$4" && printf 1 || printf 0; done)
check restore_due 1000 "$out"
out=$(. "$here/lib.sh" && hsb_load_config >/dev/null && RESTORE_WEEKDAY=0 && hsb_restore_due 7 12:00 x d && echo due || echo never)
check restore_due_never never "$out"
out=$(. "$here/lib.sh" && hsb_load_config >/dev/null && LAN_METHOD=restic RESTORE_LAN_EVERY_WEEKS=4 && for w in 08 09 52; do printf '%s,' "$(hsb_restore_source "$w")"; done
	LAN_METHOD=none; hsb_restore_source 08)
check restore_source "lan,disk,lan,disk" "$out"
out=$(. "$here/lib.sh" && hsb_load_config >/dev/null && RESTORE_COUNT_SLACK_ROWS=10 RESTORE_COUNT_SLACK_PCT=5 &&
	for p in "100 100" "95 100" "89 100" "10500 10000" "10501 10000" "x 1"; do set -- $p; hsb_count_in_range "$1" "$2" && printf 1 || printf 0; done)
check count_in_range 110100 "$out"
check config_restore_dir_on_disk 1 "$(try_conf "RESTORE_DIR=$work/disk/restore")"
check config_restore_weekday 1 "$(try_conf 'RESTORE_WEEKDAY=8')"
check config_restore_at 1 "$(try_conf 'RESTORE_AT=5:00')"
check config_restore_live 1 "$(try_conf 'RESTORE_LIVE=yes')"
check config_restore_count_table 1 "$(try_conf 'RESTORE_COUNT_TABLES=inventory x;y')"
out=$(. "$here/lib.sh" && hsb_rowsum_sql peq account id 'we`ird')
check rowsum_sql "SELECT COUNT(*) AS n, COALESCE(SUM(CONV(LEFT(MD5(CONCAT_WS(X'1F', IFNULL(CONCAT('v', CAST(\`id\` AS BINARY)), 'n'), IFNULL(CONCAT('v', CAST(\`we\`\`ird\` AS BINARY)), 'n'))), 15), 16, 10)), 0) AS s FROM \`peq\`.\`account\`" "$out"
out=$(. "$here/lib.sh" && hsb_audit_verify_sql peq_logs)
echo "$out" | grep -q 'FROM `peq_logs`.`hs_audit_log`' && echo "$out" | grep -q '^CALL verify_audit();$' &&
	[ "$(echo "$out" | grep -c '^DELIMITER')" = 2 ] && ok audit_sql || bad audit_sql "$out"
(. "$here/lib.sh" && hsb_audit_verify_sql 'x;drop' >/dev/null) && bad audit_sql_name "a bad schema name passed" || ok audit_sql_name
# the canonical JSON's fields, in CanonicalJson's order (tests/hs_control_backups_test.h checks the C++ side)
check audit_sql_fields "action admin_id admin_name after at before changeset_id content_version id message request_id result role seal_seq source target_key target_type" \
	"$(echo "$out" | grep -oE "^[[:space:]]+'\"[a-z_]+\":'" | tr -d "\t '\":" | tr '\n' ' ' | sed 's/ $//')"

# dumps to choose from: the newest that ended at or before the target, taken with the binary log
rd=$work/rdumps
mkdir -p "$rd/2026-12-13T040000Z" "$rd/2026-12-14T040000Z" "$rd/2026-12-14T120000Z" "$rd/2026-12-14T050000Z"
echo '{"log_bin": true, "ended": "2026-12-13T04:03:00Z"}' >"$rd/2026-12-13T040000Z/MANIFEST.json"
echo '{"log_bin": true, "ended": "2026-12-14T04:03:00Z"}' >"$rd/2026-12-14T040000Z/MANIFEST.json"
echo '{"log_bin": false, "ended": "2026-12-14T05:03:00Z"}' >"$rd/2026-12-14T050000Z/MANIFEST.json"
echo '{"log_bin": true, "ended": "2026-12-14T12:03:00Z"}' >"$rd/2026-12-14T120000Z/MANIFEST.json"
check dump_pick "2026-12-14T040000Z" "$(. "$here/lib.sh" && hsb_dump_pick "$rd" 2026-12-14T12:00:00Z)"
check dump_pick_newest "2026-12-14T120000Z" "$(. "$here/lib.sh" && hsb_dump_pick "$rd" 2026-12-14T12:03:00Z)"
check dump_pick_none 1 "$(. "$here/lib.sh" && hsb_dump_pick "$rd" 2026-12-12T00:00:00Z >/dev/null; echo $?)"

# A whole restore test against stand-ins: mariadbd, mariadb-install-db, mariadb (the scratch server through its
# socket, the live server otherwise) and mariadb-binlog. The checks' logic and the replay's positions are tested;
# the SQL itself runs on the test server (utils/backup/smoke/d5_11_live.sh).
if command -v zstd >/dev/null && command -v flock >/dev/null; then
	rs=$work/rstub
	mkdir -p "$rs"
	cat >"$rs/mariadbd" <<'EOS'
#!/bin/bash
for a in "$@"; do case "$a" in --socket=*) : >"${a#--socket=}" ;; esac; done
exec sleep 300
EOS
	printf '#!/bin/bash\nexit 0\n' >"$rs/mariadb-install-db"
	cat >"$rs/mariadb" <<'EOS'
#!/bin/bash
sql="" scratch=0
while [ $# -gt 0 ]; do
	case "$1" in -e) sql=$2; shift ;; --socket=*) scratch=1 ;; esac
	shift
done
[ -n "$sql" ] || sql=$(cat)
if [ "$scratch" = 1 ]; then
	echo "scratch: $(echo "$sql" | head -c 120 | tr '\n\t' '  ')" >>"$RT_LOG"
	case "$sql" in
	'SELECT 1') echo 1 ;;
	*'CHECKSUM TABLE'*) printf "$RT_SCRATCH_CHECKSUMS" ;;
	*information_schema.COLUMNS*"'float', 'double'"*) printf "${RT_FLOAT_TABLES:-}" ;;
	*verify_audit*) printf "$RT_AUDIT" ;;
	*information_schema.TABLES*) printf "${RT_EXTRA_TABLES:-}"; printf 'peq.account\npeq.character_currency\npeq.character_data\npeq.inventory\npeq_logs.hs_audit_log\n' ;;
	*' AS n, '*) printf '2\t12345\n' ;;
	*'SELECT COUNT(*) FROM'*) echo "$RT_SCRATCH_COUNT" ;;
	*BROKEN*) echo "ERROR 1064 (42000): broken" >&2; exit 1 ;;
	*'CREATE DATABASE'*) [ -n "${RT_SLOW:-}" ] && sleep "$RT_SLOW" ;;
	esac
	exit 0
fi
echo "live: $(echo "$sql" | head -c 160 | tr '\n\t' '  ')" >>"$RT_LOG"
case "$sql" in
*'CONSISTENT SNAPSHOT'*)
	printf 'Binlog_snapshot_file\tmain-bin.000004\nBinlog_snapshot_position\t3000\n'
	printf 'sum\tpeq.account\t2\t12345\nsum\tpeq.character_data\t2\t12345\n'
	for t in peq.character_data peq.inventory peq.character_currency peq_logs.hs_audit_log; do printf 'count\t%s\t%s\n' "$t" "$RT_LIVE_COUNT"; done
	printf 'in_transaction\t1\n' ;;
*BINLOG_GTID_POS*) echo 1-1-70 ;;
*gtid_binlog_pos*) echo 1-1-70 ;;
*information_schema.COLUMNS*) printf 'id\nname\n' ;;
*information_schema.TABLES*) printf 'peq.account\npeq.character_currency\npeq.character_data\npeq.inventory\npeq_logs.hs_audit_log\n' ;;
*LAST_INSERT_ID*) echo 7 ;;
*ROW_COUNT*) echo 1 ;;
*'SELECT COUNT(*) FROM'*) echo "$RT_LIVE_COUNT" ;;
esac
exit 0
EOS
	cat >"$rs/mariadb-binlog" <<'EOS'
#!/bin/bash
# headers ("decode-rows"): the archive holds 1-1-41 .. 1-1-70 in main-bin.000004; replays print a header per GTID
dec=0 start="" stop="" sdt="" stdt="" db="" skipann=0 files=""
for a in "$@"; do
	case "$a" in
	--base64-output=decode-rows) dec=1 ;;
	--skip-annotate-row-events) skipann=1 ;;
	--start-position=*) start=${a#*=} ;;
	--stop-position=*) stop=${a#*=} ;;
	--start-datetime=*) sdt=${a#*=} ;;
	--stop-datetime=*) stdt=${a#*=} ;;
	--database=*) db=${a#*=} ;;
	-*) ;;
	*) files="$files ${a##*/}" ;;
	esac
done
echo "binlog dec=$dec db=$db start=$start stop=$stop sdt=$sdt stdt=$stdt skipann=$skipann" >>"$RT_BINLOG_LOG"
# main-bin.000005 alone: a file after a rotation with nothing since (a Gtid list, no GTID event)
if [ "$files" = " main-bin.000005" ]; then
	[ "$dec" = 1 ] && printf '#261214  2:00:00 server id 1  end_log_pos 256 CRC32 0x1 \tGtid list [1-1-70]\n'
	exit 0
fi
seq_of() { echo "${1##*-}"; }
lo=40 hi=70
[ -n "$start" ] && lo=$(seq_of "$start")
[ -n "$stop" ] && hi=$(seq_of "$stop")
[ -n "$stdt" ] && hi=$RT_TARGET_SEQ
if [ -n "$sdt" ]; then
	[ -n "${RT_UNCOVERED:-}" ] && exit 0
	lo=$RT_TARGET_SEQ
fi
[ "$dec" = 1 ] && [ -z "$start$stop$sdt$stdt" ] && printf '#261214  1:00:00 server id 1  end_log_pos 256 CRC32 0x1 \tGtid list [1-1-40]\n'
for q in $(seq $((lo + 1)) "$hi"); do
	if [ "$dec" = 1 ] && [ -n "${RT_DDL:-}" ] && [ "$q" = 53 ]; then
		# DDL from a player-schema session on a logs table
		printf '#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 \tGTID 1-1-53 ddl thread_id=5\n'
		printf '#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 \tQuery\tthread_id=5\nuse `peq`/*!*/;\nALTER TABLE peq_logs.hs_mail DROP COLUMN y\n/*!*/;\n'
		continue
	fi
	printf '#261214  1:00:00 server id 1  end_log_pos 300 CRC32 0x2 \tGTID 1-1-%s trans\n' "$q"
	# a player's mail in the row event's annotated SQL (printed whatever the options: only headers may count)
	[ "$dec" = 1 ] && [ -n "${RT_FAKE:-}" ] && printf "#Q> INSERT INTO mail VALUES ('hi GTID 1-1-99999 trans')\n"
done
[ "$dec" = 0 ] && echo "INSERT INTO t VALUES (1); -- ${RT_REPLAY_SQL:-}"
exit 0
EOS
	chmod +x "$rs"/*
	# a dump with its own positions (player 1-1-50, runtime 1-1-52), checksums at 1-1-55; the archive to 1-1-70
	src=$work/rsrc
	dn=2026-12-14T040000Z
	mkdir -p "$src/dumps/$dn" "$src/binlog"
	touch "$src/.hs-backup-volume"
	head -c 5000 /dev/zero >"$src/binlog/main-bin.000004"
	echo "CREATE DATABASE peq;" | zstd -q -o "$src/dumps/$dn/player.sql.zst"
	echo "CREATE DATABASE peq_runtime;" | zstd -q -o "$src/dumps/$dn/runtime.sql.zst"
	(cd "$src/dumps/$dn" && sha256sum -- *.sql.zst >SHA256SUMS)
	mk_manifest() {
		jq -n --arg ps "$(sha256sum "$src/dumps/$dn/player.sql.zst" | cut -d' ' -f1)" \
			--arg rs "$(sha256sum "$src/dumps/$dn/runtime.sql.zst" | cut -d' ' -f1)" '{format: 2, name: "2026-12-14T040000Z",
			ended: "2026-12-14T04:03:00Z", gtid: "1-1-50", log_bin: true, schemas: ["peq", "peq_logs", "peq_runtime"],
			files: {"player.sql.zst": {schemas: ["peq", "peq_logs"], gtid: "1-1-50", binlog_file: "main-bin.000004", binlog_pos: 100, sha256: $ps, bytes: 10},
			        "runtime.sql.zst": {schemas: ["peq_runtime"], gtid: "1-1-52", binlog_file: "main-bin.000004", binlog_pos: 200, sha256: $rs, bytes: 10}},
			checksums: {gtid: "1-1-55", binlog_file: "main-bin.000004", binlog_pos: 250, consistent: true,
			            tables: {"peq.account": 111, "peq.character_data": 222}}}' >"$src/dumps/$dn/MANIFEST.json"
	}
	mk_manifest
	export RT_LOG=$work/rt.log RT_BINLOG_LOG=$work/rtb.log RT_TARGET_SEQ=58 RT_SCRATCH_COUNT=100 RT_LIVE_COUNT=100
	export RT_SCRATCH_CHECKSUMS='peq.account\t111\npeq.character_data\t222\n' RT_AUDIT='5\t5\t\n'
	# the clock: 10 minutes after the target time the tests use (2026-12-14 12:00:00)
	rt() { # restore_test.sh args -> exit code; the result in $work/rt.json
		: >"$RT_LOG"
		: >"$RT_BINLOG_LOG"
		rm -f "$work/rt.json"
		PATH=$rs:$PATH RESTORE_DIR=$work/rscratch RESTORE_MIN_FREE_MB=0 RESTORE_LIVE_WAIT_S=2 HSB_RUN_DIR=$work/rruns \
			HSB_TEST_NOW=$(date -u -d '2026-12-14 12:10:00' +%s) "$here/restore_test.sh" manual --result "$work/rt.json" "$@" >/dev/null 2>&1
	}
	rt --source "$src"
	check restore_pass 0 $?
	check restore_pass_result "true dir 2026-12-14T12:00:00Z 1-1-58" "$(jq -r '"\(.ok) \(.from) \(.target_time) \(.target_gtid)"' "$work/rt.json" 2>&1)"
	check restore_pass_steps "source:true dump:true archive:true load:true target:true replay_checksum_point:true checksums:true replay_target:true tables:true counts:true audit:true live:null" \
		"$(jq -r '.steps | map("\(.name):\(.ok)") | join(" ")' "$work/rt.json" 2>&1)"
	# each file from its own GTID, each schema alone, to the checksum point; then every schema on to the target
	check restore_replay_positions "peq 1-1-50 1-1-55,peq_logs 1-1-50 1-1-55,peq_runtime 1-1-52 1-1-55,peq 1-1-55 1-1-58,peq_logs 1-1-55 1-1-58,peq_runtime 1-1-55 1-1-58" \
		"$(awk '/dec=0/ { split($3, a, "="); split($4, b, "="); split($5, c, "="); printf "%s%s %s %s", (n++ ? "," : ""), a[2], b[2], c[2] }' "$RT_BINLOG_LOG")"
	grep -q 'stdt=2026-12-14 12:00:00' "$RT_BINLOG_LOG" && ok restore_target_by_time || bad restore_target_by_time "$(cat "$RT_BINLOG_LOG")"
	check restore_scratch_deleted "" "$(ls "$work/rscratch" 2>/dev/null)"
	# a run of a copy (--source), a chosen dump or time is not the backups as they stand: no hs_backup_runs row
	! grep -q 'hs_backup_runs' "$RT_LOG" && [ "$(jq -r .recorded "$work/rt.json")" = false ] &&
		ok restore_custom_not_recorded || bad restore_custom_not_recorded "$(grep 'hs_backup_runs' "$RT_LOG") $(jq -c .recorded "$work/rt.json")"
	# header reads never print the row events' SQL
	! grep 'dec=1' "$RT_BINLOG_LOG" | grep -q 'skipann=0' && ok restore_skip_annotate || bad restore_skip_annotate "$(grep 'dec=1' "$RT_BINLOG_LOG")"
	# A compatibility view in the player dump needs its base table when MariaDB creates it.
	echo "CREATE DATABASE peq_content;" | zstd -q -o "$src/dumps/$dn/content.sql.zst"
	(cd "$src/dumps/$dn" && sha256sum -- *.sql.zst >SHA256SUMS)
	jq --arg cs "$(sha256sum "$src/dumps/$dn/content.sql.zst" | cut -d' ' -f1)" '
		.schemas += ["peq_content"] | .files."content.sql.zst" = {schemas:["peq_content"],
			gtid:"1-1-51",binlog_file:"main-bin.000004",binlog_pos:150,sha256:$cs,bytes:10}' \
		"$src/dumps/$dn/MANIFEST.json" >"$work/split.json"
	cp "$work/split.json" "$src/dumps/$dn/MANIFEST.json"
	CONTENT_SCHEMA=peq_content RT_EXTRA_TABLES='peq_content.items\n' rt --source "$src"
	check restore_split_ok 0 $?
	check restore_split_load_order "peq_content; peq; peq_runtime;" "$(awk '/^scratch: CREATE DATABASE peq/ {print $4}' "$RT_LOG" | paste -sd' ')"
	grep -q 'db=peq_content start=1-1-51 stop=1-1-55' "$RT_BINLOG_LOG" && ok restore_content_position || bad restore_content_position "wrong GTID"
	CONTENT_SCHEMA=peq_content rt --source "$src"
	check restore_split_missing_items 1 $?
	rm "$src/dumps/$dn/content.sql.zst"
	(cd "$src/dumps/$dn" && sha256sum -- *.sql.zst >SHA256SUMS)
	mk_manifest
	# a player's " GTID 1-1-99999" in the annotated SQL moves neither the target nor the reach
	RT_FAKE=1 rt --source "$src"
	check restore_fake_gtid_text "0 1-1-58" "$? $(jq -r .target_gtid "$work/rt.json")"
	grep -q '^live: .*\(DROP\|DELETE\|TRUNCATE\|ALTER\|CREATE\|INSERT INTO [^h]\)' "$RT_LOG" && bad restore_live_read_only "$(grep '^live' "$RT_LOG")" ||
		ok restore_live_read_only
	# the checksums differ: the run fails at the checksums
	RT_SCRATCH_CHECKSUMS='peq.account\t111\npeq.character_data\t999\n' rt --source "$src"
	check restore_checksum_mismatch 1 $?
	check restore_checksum_mismatch_step "checksums false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	jq -r .error "$work/rt.json" | grep -q 'peq.character_data: restored 999, dump 222' && ok restore_checksum_mismatch_says || bad restore_checksum_mismatch_says "$(jq -r .error "$work/rt.json")"
	# a table with FLOAT columns is not compared (the dump's text does not give its values back exactly)
	RT_FLOAT_TABLES='peq.character_data\n' RT_SCRATCH_CHECKSUMS='peq.account\t111\npeq.character_data\t999\n' rt --source "$src"
	check restore_checksum_float_skipped 0 $?
	jq -r '.steps[] | select(.name == "checksums") | "\(.ok) \(.detail // .message // "")"' "$work/rt.json" | grep -q '^true peq.account equal at .*not compared.*peq.character_data' &&
		ok restore_checksum_float_says || bad restore_checksum_float_says "$(jq -c '.steps[] | select(.name == "checksums")' "$work/rt.json")"
	# every checksummed table inexact: the step is skipped, not failed
	RT_FLOAT_TABLES='peq.account\npeq.character_data\n' RT_SCRATCH_CHECKSUMS='peq.account\t9\npeq.character_data\t999\n' rt --source "$src"
	check restore_checksum_all_float 0 $?
	check restore_checksum_all_float_step null "$(jq -r '.steps[] | select(.name == "checksums") | .ok' "$work/rt.json")"
	# a damaged dump file: SHA256SUMS fails before anything is loaded
	cp "$src/dumps/$dn/player.sql.zst" "$work/player.keep"
	printf 'x' | dd of="$src/dumps/$dn/player.sql.zst" bs=1 seek=5 conv=notrunc 2>/dev/null
	rt --source "$src"
	check restore_damaged_dump 1 $?
	check restore_damaged_dump_step "dump false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	grep -q '^scratch' "$RT_LOG" && bad restore_damaged_nothing_loaded "$(cat "$RT_LOG")" || ok restore_damaged_nothing_loaded
	# the sums rewritten to match: MANIFEST.json's sha256 still catches it
	(cd "$src/dumps/$dn" && sha256sum -- *.sql.zst >SHA256SUMS)
	rt --source "$src"
	jq -r .error "$work/rt.json" | grep -q "sha256 is not MANIFEST.json's" && ok restore_manifest_sha || bad restore_manifest_sha "$(jq -c . "$work/rt.json")"
	cp "$work/player.keep" "$src/dumps/$dn/player.sql.zst"
	(cd "$src/dumps/$dn" && sha256sum -- *.sql.zst >SHA256SUMS)
	# a dump the scratch server refuses
	RT_REPLAY_SQL=BROKEN rt --source "$src"
	check restore_replay_refused "replay_checksum_point false null" "$(jq -r '"\(.steps[-1].name) \(.steps[-1].ok) \(.inconclusive)"' "$work/rt.json")"
	# refused across DDL on another schema's table (replayed one schema at a time): inconclusive, the DDL named
	RT_DDL=1 RT_REPLAY_SQL=BROKEN rt --source "$src"
	check restore_replay_cross_ddl "1 replay_checksum_point false true" "$? $(jq -r '"\(.steps[-1].name) \(.steps[-1].ok) \(.inconclusive)"' "$work/rt.json")"
	jq -r .error "$work/rt.json" | grep -q 'inconclusive: .*1-1-53 (use peq): ALTER TABLE peq_logs.hs_mail DROP COLUMN y' &&
		ok restore_replay_cross_ddl_says || bad restore_replay_cross_ddl_says "$(jq -r .error "$work/rt.json")"
	# the space: RESTORE_FREE_FACTOR times the dump more than there is: nothing is loaded
	RESTORE_FREE_FACTOR=999999999999999 rt --source "$src"
	check restore_space "space false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	jq -r .error "$work/rt.json" | grep -q '^space: only .* MB free' && ! grep -q '^scratch' "$RT_LOG" && ok restore_space_says || bad restore_space_says "$(jq -r .error "$work/rt.json")"
	# the space falls below RESTORE_FLOOR_MB while it runs: the scratch server is stopped and the run fails
	RESTORE_FLOOR_MB=999999999999 HSB_SPACE_WATCH_S=0.2 RT_SLOW=2 rt --source "$src"
	check restore_space_floor 1 $?
	jq -r .error "$work/rt.json" | grep -q 'RESTORE_FLOOR_MB 999999999999.*the scratch server was stopped' && ok restore_space_floor_says || bad restore_space_floor_says "$(jq -r .error "$work/rt.json")"
	# the audit chain is broken in the copy
	RT_AUDIT='3\t3\trow 9 (seal_seq 4) does not match its hash: changed after sealing\n' rt --source "$src"
	check restore_audit_broken 1 $?
	check restore_audit_broken_step "audit false 3" "$(jq -r '"\(.steps[-1].name) \(.steps[-1].ok) \(.audit.checked)"' "$work/rt.json")"
	# the archive ends before the target
	RT_UNCOVERED=1 rt --source "$src"
	check restore_uncovered "archive false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	# far fewer rows at the target than live now
	RT_LIVE_COUNT=5000 rt --source "$src"
	check restore_count_range "counts false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	# no dump ended before the target
	rt --source "$src" --to '2026-12-14 03:00:00'
	check restore_no_dump "dump false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	rt --source "$src" --dump "$dn" --to '2026-12-14 03:00:00'
	check restore_named_dump_too_new "dump false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	rt --source "$src" --dump "$dn" --to '2026-12-14 12:00:00'
	check restore_named_dump_past_end 0 $?
	# from the disk with the live comparison: replayed on to the live snapshot (1-1-70) and equal
	BACKUP_DIR=$src rt --from disk
	check restore_live_pass 0 $?
	check restore_live_steps "live true 1-1-70" "$(jq -r '"\(.steps[-1].name) \(.steps[-1].ok) \(.live.gtid)"' "$work/rt.json")"
	# a standard run (no --source, --dump or --to): recorded
	grep -q '^live: .*INSERT INTO hs_backup_runs .*restore_test' "$RT_LOG" && grep -q "^live: UPDATE hs_backup_runs SET state = 'done', pending = NULL, ok = 1" "$RT_LOG" &&
		[ "$(jq -r .recorded "$work/rt.json")" = true ] && ok restore_run_row || bad restore_run_row "$(grep 'hs_backup_runs' "$RT_LOG")"
	grep -q '^live: .*\(DROP\|DELETE\|TRUNCATE\|ALTER\|CREATE\|INSERT INTO [^h]\)' "$RT_LOG" && bad restore_live_read_only_disk "$(grep '^live' "$RT_LOG")" ||
		ok restore_live_read_only_disk
	# an idle server after a rotation: no transaction since the target, the newest file only a Gtid list
	head -c 300 /dev/zero >"$src/binlog/main-bin.000005"
	BACKUP_DIR=$src RT_UNCOVERED=1 rt --from disk
	check restore_idle_rotated "0 archive:true" "$? $(jq -r '.steps[] | select(.name == "archive") | "\(.name):\(.ok)"' "$work/rt.json")"
	rm -f "$src/binlog/main-bin.000005"
	grep -q 'dec=0 db=peq start=1-1-58 stop=1-1-70' "$RT_BINLOG_LOG" && ok restore_live_replay || bad restore_live_replay "$(cat "$RT_BINLOG_LOG")"
	# the live counts differ from the copy's at the snapshot (inside the range at the target)
	BACKUP_DIR=$src RT_LIVE_COUNT=150 rt --from disk
	check restore_live_mismatch "live false" "$(jq -r '.steps[-1] | "\(.name) \(.ok)"' "$work/rt.json")"
	jq -r .error "$work/rt.json" | grep -q 'peq.inventory: restored 100, live 150' && ok restore_live_mismatch_says || bad restore_live_mismatch_says "$(jq -r .error "$work/rt.json")"
	# the archive does not reach the live snapshot (its file is shorter than the position)
	head -c 1000 /dev/zero >"$src/binlog/main-bin.000004"
	BACKUP_DIR=$src rt --from disk
	jq -r .error "$work/rt.json" | grep -q 'did not reach main-bin.000004:3000' && ok restore_live_wait || bad restore_live_wait "$(jq -r .error "$work/rt.json")"
	check restore_args 2 "$(PATH=$rs:$PATH "$here/restore_test.sh" manual --from cloud >/dev/null 2>&1; echo $?)"
	# the drill's --keep: the restored data folder kept (only by hand, never on the backup disk, never over a folder)
	rt --source "$src" --keep "$work/kept"
	check restore_keep 0 $?
	[ -d "$work/kept" ] && [ "$(jq -r .kept "$work/rt.json")" = "$work/kept" ] && ok restore_keep_moved || bad restore_keep_moved "$(jq -c . "$work/rt.json")"
	grep -q '^scratch: DROP DATABASE IF EXISTS hs_restore_check' "$RT_LOG" && ok restore_keep_drops_check || bad restore_keep_drops_check "$(cat "$RT_LOG")"
	check restore_keep_exists 2 "$(rt --source "$src" --keep "$work/kept"; echo $?)"
	check restore_keep_on_disk 2 "$(rt --source "$src" --keep "$work/disk/kept"; echo $?)"
	check restore_keep_request 2 "$(PATH=$rs:$PATH "$here/restore_test.sh" request 5 --keep "$work/k2" >/dev/null 2>&1; echo $?)"
	# from the LAN copy (a restic stand-in holding the disk's paths): only the dump and the binary logs from its
	# position on are fetched, and the live comparison is skipped (the copy is older than the live server)
	head -c 5000 /dev/zero >"$src/binlog/main-bin.000004"
	head -c 10 /dev/zero >"$src/binlog/main-bin.000003"
	cat >"$rs/restic" <<'EOS'
#!/bin/bash
while [ "${1:-}" = -o ]; do shift 2; done
cmd=$1
shift
echo "restic $cmd $*" >>"$RT_RESTIC_LOG"
case "$cmd" in
snapshots) echo '[{"id":"abc123","time":"2026-12-14T11:58:00Z"}]' ;;
ls) echo "snapshot abc123 filtered:"; find "$2" -maxdepth 1 ;;
restore)
	dest="" inc=()
	shift
	while [ $# -gt 0 ]; do
		case "$1" in --target) dest=$2; shift ;; --include) inc+=("$2"); shift ;; esac
		shift
	done
	for p in "${inc[@]}"; do
		for f in $p; do
			if [ -d "$f" ]; then mkdir -p "$dest$f" && cp -r "$f/." "$dest$f"
			elif [ -e "$f" ]; then mkdir -p "$dest$(dirname "$f")" && cp "$f" "$dest$f"; fi
		done
	done
	;;
esac
EOS
	chmod +x "$rs/restic"
	export RT_RESTIC_LOG=$work/restic.log
	: >"$RT_RESTIC_LOG"
	BACKUP_DIR=$src LAN_METHOD=restic LAN_TARGET=/lan/restic rt --from lan
	check restore_lan_pass 0 $?
	check restore_lan_result "lan abc123 live:null" "$(jq -r '"\(.from) \(.lan.snapshot) \(.steps[-1].name):\(.steps[-1].ok)"' "$work/rt.json" 2>&1)"
	grep -q -- "--include $src/dumps/$dn --include $src/binlog/main-bin.000004" "$RT_RESTIC_LOG" &&
		! grep -q 'main-bin.000003' "$RT_RESTIC_LOG" && ok restore_lan_only_needed || bad restore_lan_only_needed "$(cat "$RT_RESTIC_LOG")"
	jq -r '.steps[0].detail' "$work/rt.json" | grep -q "rscratch/run-.*/lan$src" && ok restore_lan_in_scratch || bad restore_lan_in_scratch "$(jq -r '.steps[0].detail' "$work/rt.json")"
	rm -f "$src/binlog/main-bin.000003"
else
	echo "skip the restore stand-in run (no zstd here)"
fi

echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
