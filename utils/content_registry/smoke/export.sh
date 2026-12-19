#!/bin/sh
# Content registry slice R8, live (docs/server/content-registry.md slice 8): git export and import.
#   1. content:export into an empty folder, content:import of it back: every key unchanged, one content.import audit
#      row; export_unchanged.quest's #content apply reports "Content unchanged".
#   2. content:import of a malformed folder fails and changes nothing.
#   3. Auto-export: items_edit.sql, export_apply.quest (#content apply) -> the export folder's files and a git commit
#      named "content vN: export smoke edit (...)"; items_restore.sql, export_restore.quest -> a second commit that
#      removes the retired item's and spell's files. The restore runs even when an earlier step failed.
#
# Usage: export.sh HOST[:PORT] USER PASS CHAR EXPORT_DIR
#   EXPORT_DIR  world's content export folder (hailstorm.json content.export_dir, or "content" beside the quests
#               folder) as RUN sees it. Made, filled by content:export and turned into a git repository here when it
#               has none; it must not lie in the quests repository. Content:AutoExport must be true (the default).
#   RUN         prefix for commands on the server machine, run in the server folder (default: none, the current
#               folder is the server folder). For example RUN='docker exec -w /server hailstorm-server'.
#   WORLD       the world binary as RUN sees it (default ./bin/world).
#   MARIADB, PLAYPROBE, EQ_GAME_DIR as for server.sh; MARIADB reaches the content database (hs_content_meta) and
#   MARIADB_LOGS the logs database (hs_audit_log; default MARIADB). CHAR is a GM (status 255). The tables must hold no
#   unapplied edits (`#content check`), item 1040000 and spell 44994 must not be in their tables (retired is fine), and
#   content history must have started (one apply by an R6 server or later; server.sh does it).
set -eu
[ $# -eq 5 ] || { sed -n '11,23p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
mariadb_logs=${MARIADB_LOGS:-$mariadb}
run=${RUN:-}
world=${WORLD:-./bin/world}
host=$1 user=$2 pass=$3 char=$4 dir=$5
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
tmp="/tmp/hs_content_export_live_$$"

pass() { echo "PASS $*"; }
bad() { fail=1; echo "FAIL $*"; }
on_server() { $run "$@"; }
sql() { printf '%s\n' "$1" | $mariadb 2>&1 | tail -1; }

quest() {
  rc=0
  timeout 120 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 60 --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1)
  if [ "$rc" = 0 ]; then
    pass "$1: ${summary#QUEST SUMMARY: }"
  else
    bad "$1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /'
  fi
  cp "$work/$1.log" "${REGISTRY_LOGS:-/tmp}/registry_$1.log" 2>/dev/null || true
}

# --- 1. export -> import -> unchanged ---
on_server rm -rf "$tmp"
if on_server $world content:export "$tmp" > "$work/export.out" 2>&1; then
  pass "content:export into an empty folder: $(grep -o 'Exported content version.*' "$work/export.out" | head -1)"
else
  bad "content:export:"; sed 's/^/  /' "$work/export.out"
fi
for f in CONTENT_VERSION items/0001/1001.txt spells/0/3.txt; do
  if on_server test -f "$tmp/$f"; then pass "export holds $f"; else bad "export lacks $f"; fi
done
version=$(sql "SELECT version FROM hs_content_meta WHERE id = 1")
if on_server grep -qx "version $version" "$tmp/CONTENT_VERSION"; then pass "CONTENT_VERSION names version $version"
else bad "CONTENT_VERSION does not name version $version"; fi

audits_before=$(printf '%s\n' "SELECT COUNT(*) FROM hs_audit_log WHERE action = 'content.import'" | $mariadb_logs 2>&1 | tail -1)
if on_server $world content:import "$tmp" > "$work/import.out" 2>&1 \
  && grep -q '\[0\] added, \[0\] changed, \[0\] removed' "$work/import.out"; then
  pass "content:import of the export: $(grep -o 'Imported.*' "$work/import.out" | head -1)"
else
  bad "content:import of the export did not find every key unchanged:"; sed 's/^/  /' "$work/import.out"
fi
audits_after=$(printf '%s\n' "SELECT COUNT(*) FROM hs_audit_log WHERE action = 'content.import'" | $mariadb_logs 2>&1 | tail -1)
if [ "$audits_after" = "$((audits_before + 1))" ] 2>/dev/null; then pass "one content.import audit row"
else bad "content.import audit rows: $audits_before before, $audits_after after"; fi
quest export_unchanged

# --- 2. a malformed folder changes nothing ---
on_server sh -c "printf 'id = 1001\nName = \\\\q\n' > '$tmp/items/0001/1001.txt'"
name_before=$(sql "SELECT Name FROM items WHERE id = 1001")
if on_server $world content:import "$tmp" > "$work/bad.out" 2>&1; then
  bad "content:import of a malformed file succeeded"
else
  name_after=$(sql "SELECT Name FROM items WHERE id = 1001")
  if [ "$name_before" = "$name_after" ]; then pass "content:import of a malformed file refused, nothing written"
  else bad "content:import of a malformed file changed item 1001 ($name_before -> $name_after)"; fi
fi
on_server rm -rf "$tmp"

# --- 3. auto-export after an apply, and its commit ---
if ! on_server test -d "$dir/.git"; then
  on_server $world content:export "$dir" > "$work/first.out" 2>&1 || { bad "content:export into $dir:"; sed 's/^/  /' "$work/first.out"; }
  on_server git -C "$dir" init -q
  on_server $world content:export "$dir" --commit --message="content export smoke: first export" > "$work/first.out" 2>&1 \
    || { bad "first commit in $dir:"; sed 's/^/  /' "$work/first.out"; }
  # the second export wrote nothing new, yet the commit must hold every table's files
  [ -z "$(on_server git -C "$dir" status --porcelain)" ] && pass "first commit holds the whole export" \
    || bad "files left uncommitted after the first commit in $dir"
  on_server git -C "$dir" ls-files | grep -q '^items/0001/1001.txt$' && pass "first commit tracks items/0001/1001.txt" \
    || bad "first commit does not track items/0001/1001.txt"
fi
head_before=$(on_server git -C "$dir" rev-parse HEAD 2>/dev/null || echo none)
edited=0
if $mariadb < "$here/items_edit.sql" > "$work/edit.out" 2>&1; then
  edited=1
  quest export_apply
  sleep 5 # the export runs on world's apply worker after the GM's answer
  subject=$(on_server git -C "$dir" log -1 --format=%s 2>/dev/null || true)
  case "$subject" in
    "content v"*": export smoke edit ("*) pass "auto-export commit: $subject" ;;
    *) bad "auto-export commit: the newest is '$subject'" ;;
  esac
  [ "$(on_server git -C "$dir" rev-parse HEAD)" != "$head_before" ] || bad "no new commit in $dir"
  on_server grep -q '^Name = Registry Test Cap$' "$dir/items/0001/1001.txt" && pass "items/0001/1001.txt renamed" || bad "items/0001/1001.txt not renamed"
  on_server test -f "$dir/items/1040/1040000.txt" && pass "items/1040/1040000.txt added" || bad "items/1040/1040000.txt missing"
  on_server test -f "$dir/spells/44/44994.txt" && pass "spells/44/44994.txt added" || bad "spells/44/44994.txt missing"
  version=$(sql "SELECT version FROM hs_content_meta WHERE id = 1")
  on_server grep -qx "version $version" "$dir/CONTENT_VERSION" && pass "CONTENT_VERSION at $version" || bad "CONTENT_VERSION not at $version"
  on_server grep -qx "source tables" "$dir/CONTENT_VERSION" && bad "CONTENT_VERSION still says source tables (no rebuild from history)" \
    || pass "CONTENT_VERSION written from history"
  [ -z "$(on_server git -C "$dir" status --porcelain)" ] && pass "nothing left uncommitted" || bad "uncommitted files in $dir"
else
  bad "items_edit.sql:"; sed 's/^/  /' "$work/edit.out"
fi

# --- the restore, always ---
if [ "$edited" = 1 ]; then
  $mariadb < "$here/items_restore.sql" > "$work/restore.out" 2>&1 || { bad "items_restore.sql:"; sed 's/^/  /' "$work/restore.out"; }
  quest export_restore
  sleep 5
  subject=$(on_server git -C "$dir" log -1 --format=%s 2>/dev/null || true)
  case "$subject" in
    "content v"*": export smoke restore ("*) pass "restore commit: $subject" ;;
    *) bad "restore commit: the newest is '$subject'" ;;
  esac
  on_server test -f "$dir/items/1040/1040000.txt" && bad "items/1040/1040000.txt still there" || pass "items/1040/1040000.txt removed"
  on_server grep -q '^Name = Cloth Cap$' "$dir/items/0001/1001.txt" && pass "items/0001/1001.txt is a Cloth Cap again" || bad "items/0001/1001.txt not restored"
fi
exit $fail
