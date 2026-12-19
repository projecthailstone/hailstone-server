#!/bin/bash
# Slice D5-11's live test on the test server (hot-patch-ops.md 15, D5-11 "Live": a restore to 10 minutes ago passes
# all checks; a deliberately broken dump fails the check), plus the restore from the LAN copy. Run on the Docker host,
# after D5-10's stack is up (d5_10_live.sh setup) with at least one dump taken with the binary log on.
#
# Every restore runs in a throwaway container of the backup image (hs-backup.sh restore-test: docker run --rm, its
# own scratch MariaDB inside, the backup disk mounted read-only). Nothing here writes to hailstorm-db except the
# runs' own hs_backup_runs rows, and nothing stops or reconfigures hailstorm-db or the hailstorm-backup container.
#
#   d5_11_live.sh build      rebuild the image hailstorm-backup:11.8 with restore_test.sh (the running container keeps
#                            its image until it is recreated: `hs-backup.sh up` does that, the integrator's choice)
#   d5_11_live.sh disk       a restore from the backup disk to 10 minutes ago: every step passes, the dump's checksums
#                            are compared (not skipped: this is the first check that CHECKSUM TABLE reads the dump
#                            job's snapshot, hot-patch-ops.md 12.3.1), the audit chain holds, and the copy replayed on
#                            to a live snapshot equals the live server (row checksums, counts, tables)
#   d5_11_live.sh lan        the same from the LAN copy (restic restore of the newest snapshot into the scratch
#                            folder); the live comparison is skipped (the copy is up to 5 minutes old)
#   d5_11_live.sh broken     two broken copies of the newest dump, in BROKEN_DIR (default ~/hs-restore-broken, deleted
#                            afterwards; never on the backup disk): (a) a byte changed in player.sql.zst: fails at
#                            "dump" (SHA256SUMS); (b) a valid dump with one account row deleted and its sums
#                            rewritten: fails at the checksums (or at the replay, which then meets a row it does not
#                            expect). Each must exit 1 with that step failed, print `recorded: false` and add no
#                            hs_backup_runs row (runs with --source/--dump/--to are not recorded, so they raise no
#                            restore_failed alert)
#   d5_11_live.sh request    with HSCTL_TOKEN (an owner or admin token) and the backup container recreated from the
#                            new image (hs-backup.sh up): hsctl backup run restore_test, done and good within
#                            RESTORE_WAIT_S (default 1800 s); hsctl backup status shows it
#   d5_11_live.sh all        build, disk, lan, broken (and request when HSCTL_TOKEN is set)
#
#   TS (default: the test-server folder beside eqemu), BIN (hsctl's folder in the server container, default
#   /server/bin), HSCTL_URL as for d5_10_live.sh.
set -u
set -o pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/../.." && pwd)
TS=${TS:-$(cd "$repo/../test-server" 2>/dev/null && pwd)}
DIR=$TS/backup
BIN=${BIN:-/server/bin}
C=hailstorm-server
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "PASS $*"; }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
bk() { docker exec hailstorm-backup "$@"; }
runs_sql() { bk bash -c '. /opt/hs-backup/lib.sh; hsb_load_config >/dev/null; hsb_sql "$1"' _ "$1"; }
hsctl() { docker exec -e HSCTL_TOKEN="$HSCTL_TOKEN" -e HSCTL_URL="${HSCTL_URL:-}" -w /server "$C" "$BIN/hsctl" "$@"; }
env_get() { sed -n "s/^$1=//p" "$DIR/.env" | tail -n 1; }

[ -f "$DIR/docker-compose.yml" ] || { echo "no backup install in $DIR (d5_10_live.sh setup first)" >&2; exit 1; }

# the steps of a result as "name:ok" words
steps_of() { jq -r '.steps | map("\(.name):\(.ok)") | join(" ")' <<<"$1" 2>/dev/null; }

restore() { # hs-backup.sh restore-test args; the result JSON on stdout (the last line), the log on stderr
	"$here/hs-backup.sh" restore-test "$DIR" "$@" | tail -n 1
}

build() {
	"$here/hs-backup.sh" build >/dev/null && ok "image built with restore_test.sh" || bad "hs-backup.sh build"
}

disk() {
	local r t0=$(date +%s)
	r=$(restore)
	local rc=$?
	echo "  result: $(jq -c 'del(.steps)' <<<"$r" 2>/dev/null || echo "$r")"
	echo "  steps:  $(steps_of "$r")"
	[ "$(jq -r .ok <<<"$r" 2>/dev/null)" = true ] && [ $rc = 0 ] && ok "restore from the disk to $(jq -r .target_time <<<"$r") in $(($(date +%s) - t0)) s" ||
		bad "restore from the disk: $(jq -r '.error // "no result"' <<<"$r" 2>/dev/null)"
	[ "$(jq -r '.steps[] | select(.name == "checksums") | .ok' <<<"$r" 2>/dev/null)" = true ] &&
		ok "the dump's CHECKSUM TABLE values match the copy at the checksum point (CHECKSUM TABLE reads the snapshot)" ||
		bad "checksums not compared or different: $(jq -r '.steps[] | select(.name == "checksums") | .detail' <<<"$r" 2>/dev/null)"
	[ "$(jq -r '.steps[] | select(.name == "audit") | .ok' <<<"$r" 2>/dev/null)" = true ] && ok "audit chain: $(jq -c .audit <<<"$r")" || bad "audit chain"
	[ "$(jq -r '.steps[] | select(.name == "live") | .ok' <<<"$r" 2>/dev/null)" = true ] && ok "equal to the live server at $(jq -r .live.gtid <<<"$r")" ||
		bad "live comparison: $(jq -r '.steps[] | select(.name == "live") | .detail' <<<"$r" 2>/dev/null)"
	[ -n "$(runs_sql "SELECT id FROM hs_backup_runs WHERE kind = 'restore_test' AND state = 'done' AND ok = 1 AND ended_at > NOW() - INTERVAL 1 HOUR LIMIT 1")" ] &&
		ok "recorded in hs_backup_runs (kind restore_test)" || bad "no good restore_test row in the last hour"
}

lan() {
	local r
	r=$(restore --from lan)
	echo "  result: $(jq -c 'del(.steps)' <<<"$r" 2>/dev/null || echo "$r")"
	echo "  steps:  $(steps_of "$r")"
	[ "$(jq -r .ok <<<"$r" 2>/dev/null)" = true ] && ok "restore from the LAN copy (snapshot $(jq -r .lan.snapshot <<<"$r"), $(jq -r .lan.target <<<"$r"))" ||
		bad "restore from the LAN copy: $(jq -r '.error // "no result"' <<<"$r" 2>/dev/null)"
}

broken() {
	local disk_dir d name first b r step
	disk_dir=$(env_get BACKUP_HOST_DIR)
	b=${BROKEN_DIR:-$HOME/hs-restore-broken}
	case "$b/" in "$disk_dir"/*) echo "BROKEN_DIR must not be on the backup disk" >&2; return 1 ;; esac
	d=$(ls -1d "$disk_dir"/dumps/[0-9]* 2>/dev/null | sort | tail -n 1)
	[ -n "$d" ] || { bad "no dump on the disk"; return; }
	name=$(basename "$d")
	first=$(jq -r '[.files[] | .binlog_file] | sort_by(split(".")[-1] | tonumber) | first' "$d/MANIFEST.json")
	rm -rf "$b"
	mkdir -p "$b/a/dumps" "$b/a/binlog"
	cp -r "$d" "$b/a/dumps/"
	for f in $(ls -1 "$disk_dir/binlog" | grep -E '\.[0-9]{6,}$' | sort -t. -k2,2n | awk -v f="$first" '$0 == f { on = 1 } on'); do
		cp "$disk_dir/binlog/$f" "$b/a/binlog/"
	done
	cp -r "$b/a" "$b/b"
	local rows0
	rows0=$(runs_sql "SELECT COUNT(*) FROM hs_backup_runs WHERE kind = 'restore_test'")

	# (a) a byte changed
	printf 'X' | dd of="$b/a/dumps/$name/player.sql.zst" bs=1 seek=4096 conv=notrunc 2>/dev/null
	r=$(restore --source "$b/a" --dump "$name" --no-live)
	step=$(jq -r '.steps[-1] | "\(.name):\(.ok)"' <<<"$r" 2>/dev/null)
	[ "$(jq -r .ok <<<"$r" 2>/dev/null)" = false ] && [ "$step" = dump:false ] && ok "a changed byte fails at the dump: $(jq -r .error <<<"$r")" ||
		bad "a changed byte: [$step] $(jq -r '.error // "no result"' <<<"$r" 2>/dev/null)"

	# (b) a valid dump whose content differs: one account row gone after the data, sums rewritten. Either the checksums
	# differ, or a later change of that row in the binary log finds no row and the replay stops. (account, not
	# character_data: character_data has FLOAT columns, so the restore leaves it out of the CHECKSUM TABLE comparison)
	local p=$b/b/dumps/$name/player.sql.zst
	{ zstd -dc "$p"; printf '\nDELETE FROM `peq`.`account` ORDER BY `id` LIMIT 1;\n'; } | zstd -q -3 -o "$p.new" && mv "$p.new" "$p"
	(cd "$b/b/dumps/$name" && sha256sum -- *.sql.zst >SHA256SUMS)
	jq --arg s "$(sha256sum "$p" | cut -d' ' -f1)" '.files["player.sql.zst"].sha256 = $s' "$b/b/dumps/$name/MANIFEST.json" >"$b/m.json" &&
		mv "$b/m.json" "$b/b/dumps/$name/MANIFEST.json"
	r=$(restore --source "$b/b" --dump "$name" --no-live)
	step=$(jq -r '.steps[-1] | "\(.name):\(.ok)"' <<<"$r" 2>/dev/null)
	case "$(jq -r .ok <<<"$r" 2>/dev/null) $step" in
	"false checksums:false" | "false replay_checksum_point:false") ok "a changed row fails at ${step%%:*}: $(jq -r .error <<<"$r")" ;;
	*) bad "a changed row: [$step] $(jq -r '.error // "no result"' <<<"$r" 2>/dev/null)" ;;
	esac
	[ "$(jq -r .recorded <<<"$r" 2>/dev/null)" = false ] && ok "the broken copies' runs say recorded: false" || bad "recorded: $(jq -r .recorded <<<"$r" 2>/dev/null)"
	[ "$(runs_sql "SELECT COUNT(*) FROM hs_backup_runs WHERE kind = 'restore_test'")" = "$rows0" ] &&
		ok "no hs_backup_runs row for the broken copies (no restore_failed alert)" || bad "the broken copies' runs wrote rows"
	rm -rf "$b"
}

request() {
	[ -n "${HSCTL_TOKEN:-}" ] || { echo "skip request (set HSCTL_TOKEN to an owner or admin token)"; return; }
	local out id state=""
	out=$(hsctl --json backup run restore_test 2>&1)
	id=$(jq -r .id <<<"$out" 2>/dev/null)
	[ -n "$id" ] && [ "$id" != null ] && ok "POST backups/run restore_test: run $id" || { bad "POST backups/run restore_test: $out"; return; }
	out=$(hsctl backup run restore_test 2>&1)
	echo "$out" | grep -qi 'busy\|already' && ok "a second restore test refused while run $id waits" || bad "second request: $out"
	for _ in $(seq $((${RESTORE_WAIT_S:-1800} / 10))); do
		state=$(runs_sql "SELECT CONCAT(state, ' ', IFNULL(ok, '-')) FROM hs_backup_runs WHERE id = $id")
		case "$state" in "done "*) break ;; esac
		sleep 10
	done
	[ "$state" = "done 1" ] && ok "requested restore test $id done and good" ||
		bad "requested restore test $id: [$state] $(runs_sql "SELECT LEFT(JSON_VALUE(detail, '\$.error'), 300) FROM hs_backup_runs WHERE id = $id")"
	out=$(hsctl backup status 2>&1)
	echo "$out" | grep -q "restore_test" && ! echo "$out" | grep -qE 'restore_(old|failed)|no_restore' && ok "hsctl backup status shows the restore test, no restore alert" ||
		bad "hsctl backup status: $out"
}

case "${1:-}" in
build) build ;;
disk) disk ;;
lan) lan ;;
broken) broken ;;
request) request ;;
all) build && disk && lan && broken && request ;;
*) sed -n '2,32p' "$0" >&2; exit 2 ;;
esac
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
