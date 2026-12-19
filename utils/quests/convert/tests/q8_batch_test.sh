#!/usr/bin/env bash
# q8_batch.sh end to end against a stand-in world (docs/server/quest-data.md 11.7), no database:
#
#   utils/quests/convert/tests/q8_batch_test.sh
#
# The stand-in's quests:export / quests:import copy a folder that plays quest_scripts and the drafts ("the
# database"), as world's do (export removes files the table does not have, keeps hidden ones, commits with
# --commit); quest-data:check answers clean. The fixtures (tests/root) are the database and a marked repository is
# hs-control's. Checked: plan; prepare (gates, nothing written to the database or the repository); a database
# that changed since prepare is refused; import (the database is the converted copy, one commit "Q8 batch 1: ..."
# holding exactly the batch's files); a second batch; revert of the first (only its files come back, the second
# stays); --expect refusing a publish that lands after the check; an import whose commit fails, resumed; revert-all
# keeping an edit made outside Q8; a repository that is not marked is refused. Needs the quest runner (QUEST_RUNNER_LUA, as run.sh).
set -u
here=$(cd "$(dirname "$0")" && pwd)
convert=$(cd "$here/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
failed=0
out=$tmp/out
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; sed 's/^/     | /' "$out" | tail -30; failed=$((failed + 1)); }

export QUEST_RUNNER_LUA=${QUEST_RUNNER_LUA:-$(cd "$here/../../../.." && pwd)/build/bin/quest_runner_lua}
server=$tmp/server
mkdir -p "$server/bin" "$server/quests"
db=$tmp/db
cp -r "$here/root" "$db"
# recorded traces: the Lua's own (as run.sh step 4), standing in for the Perl-recorded ones
cp -r "$here/root" "$tmp/traced"
python3 "$here/../../runner/qtest.py" record-lua "$tmp/traced" >/dev/null 2>&1
mv "$tmp/traced/.tests" "$server/quests/.tests"

cat >"$server/bin/world" <<EOF
#!/usr/bin/env bash
db=$db
EOF
cat >>"$server/bin/world" <<'EOF'
# a stand-in for world's quests:export/import and quest-data:check (q8_batch_test.sh)
sync_to() { # copy $1 into $2 like an export: every non-hidden file of $1, others removed, hidden ones kept
	mkdir -p "$2"
	(cd "$2" && find . -path '*/.*' -prune -o -type f -print) | while read -r f; do
		[ -e "$1/$f" ] || rm -f "$2/$f"
	done
	(cd "$1" && find . -path '*/.*' -prune -o -type f -print) | while read -r f; do
		mkdir -p "$(dirname "$2/$f")"
		cmp -s "$1/$f" "$2/$f" || cp "$1/$f" "$2/$f"
	done
	find "$2" -path '*/.*' -prune -o -type d -empty -print | xargs -r rmdir 2>/dev/null
	return 0
}
case "$1" in
quests:export)
	sync_to "$db" "$2"
	if [ "${3:-}" = --commit ]; then
		# FAIL_COMMIT: a file whose presence makes one commit fail (and is removed): hs-control holding the lock
		if [ -n "${FAIL_COMMIT:-}" ] && [ -e "$FAIL_COMMIT" ]; then
			rm -f "$FAIL_COMMIT"
			echo "Another export of the quests folder is running (lock hs_quests_git): try again"
			exit 1
		fi
		msg=${4#--message=}
		git -C "$2" add -A && (git -C "$2" diff --cached --quiet || git -C "$2" commit -q -m "$msg")
	fi
	echo "exported" ;;
quests:import)
	# RACE_EDIT: a file in the database a publish edits just before the import takes the lock
	[ -n "${RACE_EDIT:-}" ] && echo "-- published meanwhile" >>"$db/$RACE_EDIT"
	case "${3:-}" in
	--expect=*)
		if ! diff -r -q --exclude='.*' "$db" "${3#--expect=}" >/dev/null; then
			echo "the database is not the expected folder: nothing written"
			exit 1
		fi ;;
	esac
	rm -rf "$db.new" && mkdir -p "$db.new" && sync_to "$2" "$db.new" && rm -rf "$db" && mv "$db.new" "$db"
	echo "imported" ;;
quest-data:check)
	shift
	echo "$# quests checked, 0 with errors, 0 errors, 0 warnings" ;;
*) echo "unknown $1"; exit 1 ;;
esac
EOF
chmod +x "$server/bin/world"

repo=$server/quests-git
mkdir -p "$repo"
git -C "$repo" init -q -b main
git -C "$repo" config user.email test@localhost && git -C "$repo" config user.name test
git -C "$repo" config hailstorm.quests true
"$server/bin/world" quests:export "$repo" --commit "--message=Initial export" >/dev/null
q8() { SERVER_DIR=$server QUEST_RUNNER_LUA=$QUEST_RUNNER_LUA FIRST=qeynos,qeynos2 SIZE=6 sh "$convert/q8_batch.sh" "$@"; }
dbsum() { (cd "$db" && find . -type f | sort | xargs sha256sum) | sha256sum; }

# plan
q8 plan >"$out" 2>&1
if grep -q '^ok   plan' "$out" && [ -f "$server/q8/plan.json" ] && \
	python3 -c 'import json,sys; b=json.load(open(sys.argv[1]))["batches"]; sys.exit(0 if b[0]["zones"]==["qeynos","qeynos2"] and len(b)>=2 else 1)' "$server/q8/plan.json"; then
	pass "plan: qeynos and qeynos2 first"
else
	fail "plan"
fi
second=$(python3 -c 'import json,sys; print(" ".join(json.load(open(sys.argv[1]))["batches"][1]["zones"]))' "$server/q8/plan.json")

# prepare writes neither the database nor the repository
before_db=$(dbsum) before_head=$(git -C "$repo" rev-parse HEAD)
q8 prepare 1 >"$out" 2>&1
if grep -q '^ok   batch 1 prepared' "$out" && [ "$(dbsum)" = "$before_db" ] && \
	[ "$(git -C "$repo" rev-parse HEAD)" = "$before_head" ] && [ -z "$(git -C "$repo" status --porcelain)" ] && \
	grep -qx 'qeynos/Captain_Tillin' "$server/q8/batch-1/names.txt"; then
	pass "prepare 1: gates pass, nothing written"
else
	fail "prepare 1"
fi

# a database changed since prepare is refused
echo "-- edited" >>"$db/conv/Keywords.lua"
q8 import 1 >"$out" 2>&1
if grep -q 'quest_scripts changed since prepare' "$out" && [ ! -e "$server/q8/batch-1/commit_sha" ]; then
	pass "import refuses a database changed since prepare"
else
	fail "import refuses a database changed since prepare"
fi
sed -i '$ d' "$db/conv/Keywords.lua"

# a publish landing between the check and the import (the stand-in edits the database inside quests:import) is
# refused by --expect, and kept
RACE_EDIT=conv/Keywords.lua q8 import 1 >"$out" 2>&1
if grep -q 'the database is not the expected folder' "$out" && grep -q 'published meanwhile' "$db/conv/Keywords.lua" && \
	[ ! -e "$server/q8/batch-1/imported" ] && [ ! -e "$server/q8/batch-1/commit_sha" ] && \
	! grep -q 'quest.data("qeynos/Captain_Tillin")' "$db/qeynos/Captain_Tillin.lua"; then
	pass "import refuses (--expect) a publish that lands after the check, and keeps it"
else
	fail "import --expect"
fi
sed -i '$ d' "$db/conv/Keywords.lua"

# import, its commit failing once (hs-control exporting): the rerun resumes at the export and commit
touch "$tmp/fail_commit"
FAIL_COMMIT=$tmp/fail_commit q8 import 1 >"$out" 2>&1
if grep -q '^FAIL quests:export' "$out" && [ -e "$server/q8/batch-1/imported" ] && [ ! -e "$server/q8/batch-1/commit_sha" ] && \
	grep -q 'quest.data("qeynos/Captain_Tillin")' "$db/qeynos/Captain_Tillin.lua"; then
	pass "import whose commit fails leaves the batch marked imported"
else
	fail "import with a failing commit"
fi
q8 import 1 >"$out" 2>&1
sha1=$(cat "$server/q8/batch-1/commit_sha" 2>/dev/null)
if grep -q '^ok   batch 1 imported' "$out" && [ -n "$sha1" ] && \
	git -C "$repo" log -1 --format=%s "$sha1" | grep -q '^Q8 batch 1: quest data for qeynos, qeynos2$' && \
	grep -q 'quest.data("qeynos/Captain_Tillin")' "$db/qeynos/Captain_Tillin.lua" && \
	[ -f "$db/quest_data/qeynos/Captain_Tillin.json" ] && \
	[ "$(git -C "$repo" diff --name-only "$before_head" "$sha1" | sort)" = "$(sort "$server/q8/batch-1/files.txt")" ]; then
	grep -q 'resuming at the export and commit' "$out" || { fail "import 1 did not resume"; }
	pass "import 1 (resumed): the database is the converted copy, one commit with exactly the batch's files"
else
	fail "import 1"
fi
q8 import 1 >"$out" 2>&1
if grep -q 'imported already' "$out"; then pass "import 1 again is refused"; else fail "import 1 again"; fi

# a second batch on top
q8 prepare 2 >"$out" 2>&1 && q8 import 2 >>"$out" 2>&1
if grep -q '^ok   batch 2 imported' "$out" && \
	git -C "$repo" log -1 --format=%s | grep -q "^Q8 batch 2: quest data for ${second// /, }\$"; then
	pass "batch 2 ($second) imported on top"
else
	fail "batch 2"
fi
z2=${second%% *}
data2=$(cd "$db" && ls quest_data/"$z2"/*.json 2>/dev/null | head -1)

# revert 1: its files back as they were, batch 2 kept
q8 revert 1 >"$out" 2>&1
if grep -q '^ok   batch 1 reverted' "$out" && cmp -s "$db/qeynos/Captain_Tillin.lua" "$here/root/qeynos/Captain_Tillin.lua" && \
	[ ! -e "$db/quest_data/qeynos" ] && [ -n "$data2" ] && [ -f "$db/$data2" ] && \
	git -C "$repo" log -1 --format=%s | grep -q "^Revert Q8 batch 1 ($sha1)\$" && \
	[ -z "$(git -C "$repo" status --porcelain)" ]; then
	pass "revert 1: its files are back, batch 2 stays"
else
	fail "revert 1"
fi

# a quest edit outside Q8 (published and committed after batch 2), then revert-all: batch 2 is reverted (batch 1
# was already), the edit stays
echo "-- a content developer's edit" >>"$db/lua_modules/items.lua"
"$server/bin/world" quests:export "$repo" --commit "--message=Publish: lua_modules/items.lua" >/dev/null
q8 revert-all >"$out" 2>&1
if grep -q '^ok   every batch reverted' "$out" && grep -q "reverting, in this order: 2\$" "$out" && \
	grep -q "a content developer's edit" "$db/lua_modules/items.lua" && [ ! -e "$db/quest_data/$z2" ] && \
	[ -e "$server/q8/batch-2/reverted_sha" ] && [ -z "$(git -C "$repo" status --porcelain)" ]; then
	pass "revert-all: batch 2 reverted, the edit made outside Q8 stays"
else
	fail "revert-all"
fi
q8 revert-all >"$out" 2>&1
if grep -q 'no imported batch left to revert' "$out"; then pass "revert-all with nothing left"; else fail "revert-all again"; fi

# only the server's own repository
git -C "$repo" config --unset hailstorm.quests
q8 prepare 3 >"$out" 2>&1
if grep -q 'hailstorm.quests is not set' "$out"; then pass "an unmarked repository is refused"; else fail "unmarked repository"; fi

echo
if [ "$failed" -ne 0 ]; then
	echo "$failed check(s) failed"
	exit 1
fi
echo "all checks passed"
