#!/usr/bin/env bash
# The converter on a whole quests tree, without touching it (docs/server/quest-data.md section 7, slice Q4):
#
#   utils/quests/convert/tests/tree.sh QUESTS [KEEP_DIR]
#
# copies QUESTS (a quests folder: the test server's runtime/quests, or a quests:export) to a temporary folder, prints
# lua2data.py --report, runs lua2data.py --write on the copy (which puts back every script whose traces differ), then
# runs qtest.py diff of QUESTS against the copy, which must show 0 differences with every case run (a case list cut
# at DATA_CASE_LIMIT fails the run). With KEEP_DIR the converted copy is
# left there for review (git diff --no-index QUESTS KEEP_DIR); otherwise it is removed.
#
# QUEST_RUNNER_LUA points at the quest runner's Lua host (default: build/bin/quest_runner_lua of this checkout).
set -eu

src=$(cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
convert="$here/../lua2data.py"
qtest="$here/../../runner/qtest.py"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo "== lua2data.py --report $src"
python3 "$convert" "$src" --report

cp -r "$src" "$work/after"
rm -rf "$work/after/.git"
echo
echo "== lua2data.py --write (on a copy)"
python3 "$convert" "$work/after" --write 2>"$work/write.err" | grep -v '^warning' | tail -20

echo
echo "== qtest.py diff (original against the converted copy)"
python3 "$qtest" diff "$src" "$work/after" >"$work/diff.txt" 2>"$work/diff.err" || true
tail -5 "$work/diff.txt"
result=$(tail -1 "$work/diff.txt")
# diff runs every case of a script (no DATA_CASE_LIMIT): a cut list on either run would leave a script half proven
cut=$(cat "$work/write.err" "$work/diff.err" | grep -c 'only the first' || true)
if [ "$cut" -ne 0 ]; then
	grep -h 'only the first' "$work/write.err" "$work/diff.err" | head -5
	result="$cut quest data case list(s) cut: not proven"
fi

if [ $# -ge 2 ]; then
	rm -rf "$2"
	cp -r "$work/after" "$2"
	echo "converted copy: $2"
fi
case "$result" in
	*" 0 differences in 0 scripts") echo "ok: 0 differences" ;;
	*) echo "FAIL: $result"; exit 1 ;;
esac
