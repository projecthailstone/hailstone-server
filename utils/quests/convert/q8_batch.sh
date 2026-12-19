#!/bin/sh
# Quest data slice Q8 (docs/server/quest-data.md 11.7): the bulk conversion of a server's quests, one batch of
# zones at a time. Runs where world runs (the test server's container), from any folder:
#
#   q8_batch.sh plan                      # once: the batch plan of the quests repository, PLAN
#   q8_batch.sh prepare N                 # batch N of PLAN (or: prepare LABEL ZONE ...): offline, writes no database
#   q8_batch.sh import N                  # the batch into quest_scripts and the drafts, committed in REPO
#   q8_batch.sh revert N                  # undo an imported batch (only its files), committed in REPO
#   q8_batch.sh revert-all                # revert every imported batch, the last imported first
#
# Then, in game (q8_live.sh does it with playprobe, comparing hails before and after): #content apply,
# #reload quest global. A revert needs the same two.
#
# prepare: exports quest_scripts into REPO (world quests:export --commit, so REPO is what the database holds), runs
#   batches.py run on a copy (lua2data.py --write on the batch's zones, gates scope, documents, qtest.py diff 0
#   differences, qtest.py check the same as before), then world quest-data:check of the written documents with the
#   reference checks (no errors; only warnings the Lua had too). Everything goes to Q8_DIR/batch-N. When that check
#   refuses some quests' data against this database (a task, item or faction it does not have, which their Lua names
#   too and so never matches), the batch is prepared once more with those quests kept in Lua (batches.py refused,
#   run --keep-lua; listed in the report and batch-N/keep_lua.txt; the first attempt stays in batch-N.refused).
# import: refuses unless prepare passed and quest_scripts and REPO are still what prepare read; then world
#   quests:import of the converted copy with --expect=WORK/before (scripts and drafts in one transaction, under the
#   publish lock every publish takes, refused if the database is no longer what prepare converted: a publish
#   between the check and the import is never overwritten), world quests:export REPO --commit with the batch report
#   as the message, checks the commit changed exactly the batch's files and that the export is byte for byte the
#   converted copy (so every document was canonical), and world quest-data:check of the drafts (clean, and every
#   quest named by a script).
#   Once quests:import succeeded, WORK/imported is written: if the export or the commit fails after it (hs-control
#   exporting, lock hs_quests_git busy, git), run import N again: it checks the database still holds the converted
#   copy and resumes at the export and commit.
# revert: applies the reverse of the batch's commit to an export of quest_scripts, imports it (--expect=REPO, so a
#   publish since the check is not overwritten) and commits it; only the batch's files change, so every other edit
#   made since stays. A revert whose import succeeded but whose commit failed resumes the same way (revert N again).
# revert-all: revert N for every imported batch not reverted yet, the most recently imported first.
#   Do not revert everything by importing the tree of batch-1/base_commit: quests:import makes the database match a
#   folder exactly, so it would also throw away every quest edit published since batch 1 was prepared.
#
# No publish (hs-control or quest edits) should run between prepare and the in-game apply: import refuses a
# database that changed since prepare (prepare the batch again then). hs-control's own export takes the same lock
# (hs_quests_git) as world's.
#
# Environment (defaults for the test server's container):
#   SERVER_DIR  the server folder world runs in (/server)
#   WORLD       the world binary ($SERVER_DIR/bin/world)
#   REPO        the quests repository, hs-control's quests_git ($SERVER_DIR/quests-git). Never the stock clone.
#   TESTS       the recorded traces, read only ($SERVER_DIR/quests/.tests)
#   Q8_DIR      the batches' folders ($SERVER_DIR/q8)
#   PLAN        the plan ($Q8_DIR/plan.json); FIRST the zones of batch 1 (qeynos,qeynos2); SIZE scripts a batch (250)
#   QUEST_RUNNER_LUA  the quest runner's Lua host ($SERVER_DIR/bin/quest_runner_lua)
set -u
here=$(cd "$(dirname "$0")" && pwd)
SERVER_DIR=${SERVER_DIR:-/server}
WORLD=${WORLD:-$SERVER_DIR/bin/world}
REPO=${REPO:-$SERVER_DIR/quests-git}
TESTS=${TESTS:-$SERVER_DIR/quests/.tests}
Q8_DIR=${Q8_DIR:-$SERVER_DIR/q8}
PLAN=${PLAN:-$Q8_DIR/plan.json}
FIRST=${FIRST:-qeynos,qeynos2}
SIZE=${SIZE:-250}
QUEST_RUNNER_LUA=${QUEST_RUNNER_LUA:-$SERVER_DIR/bin/quest_runner_lua}
export QUEST_RUNNER_LUA
batches="python3 $here/batches.py"

die() { echo "FAIL $*"; exit 1; }
ok() { echo "ok   $*"; }
world() { (cd "$SERVER_DIR" && "$WORLD" "$@"); }
head_of() { git -C "$REPO" rev-parse HEAD; }

# repo_ready [dirty]: REPO is the server's quests repository; without `dirty`, with nothing uncommitted (a resumed
# import or revert may find the files of its failed commit there: its export commits them)
repo_ready() {
	[ -d "$REPO/.git" ] || die "$REPO is not a git repository (hs-control quests:git-init makes it)"
	[ "$(git -C "$REPO" config --get hailstorm.quests)" = true ] || \
		die "$REPO is not the server's quests repository (hailstorm.quests is not set; see docs/server/quests.md)"
	[ "${1:-}" = dirty ] || [ -z "$(git -C "$REPO" status --porcelain)" ] || die "$REPO has uncommitted changes"
	case "$(cd "$REPO" && pwd -P)" in
		"$(cd "$SERVER_DIR/quests" 2>/dev/null && pwd -P)") die "REPO is the stock quests folder: it stays untouched" ;;
	esac
}

# export_repo MESSAGE: quest_scripts into REPO, committed
export_repo() {
	world quests:export "$REPO" --commit "--message=$1" > "$2" 2>&1 || { cat "$2"; die "quests:export $REPO"; }
}

[ $# -ge 1 ] || { sed -n '2,46p' "$0"; exit 2; }
cmd=$1
shift

case "$cmd" in
plan)
	repo_ready
	[ -e "$PLAN" ] && die "$PLAN exists (a plan is made once; remove it to make another)"
	mkdir -p "$Q8_DIR"
	export_repo "Q8: export before the plan" "$Q8_DIR/plan-export.log"
	$batches plan "$REPO" "--first=$FIRST" "--size=$SIZE" "--out=$PLAN" || die "batches.py plan"
	ok "plan: $PLAN (at $REPO $(head_of))"
	;;

prepare)
	[ $# -ge 1 ] || die "prepare N | prepare LABEL ZONE ..."
	label=$1
	shift
	W=$Q8_DIR/batch-$label
	[ -e "$W" ] && die "$W exists (remove it to prepare batch $label again)"
	repo_ready
	if [ $# -eq 0 ]; then
		[ -f "$PLAN" ] || die "no plan $PLAN (q8_batch.sh plan)"
		sel="--plan=$PLAN --batch=$label"
	else
		sel="$*"
	fi
	mkdir -p "$Q8_DIR"
	export_repo "Q8 batch $label: export before the conversion" "$Q8_DIR/batch-$label.export.log"
	base=$(head_of)
	keep_flag=
	[ -n "${KEEP_LUA:-}" ] && keep_flag="--keep-lua=$KEEP_LUA"
	# shellcheck disable=SC2086
	$batches run "$REPO" "$W" $sel "--tests=$TESTS" $keep_flag 2>&1 | tee "$Q8_DIR/batch-$label.run.log"
	mv "$Q8_DIR/batch-$label.export.log" "$Q8_DIR/batch-$label.run.log" "$W/" 2>/dev/null
	[ -n "${KEEP_LUA:-}" ] && cp "$KEEP_LUA" "$W/keep_lua.txt"
	echo "$base" > "$W/base_commit"
	python3 -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1]))["ok"] else 1)' "$W/status.json" || \
		die "batch $label: a gate failed (see $W/report.txt)"
	ok "batch $label: gates scope, documents, diff, check"
	if [ -s "$W/names.txt" ]; then
		# shellcheck disable=SC2046
		world quest-data:check "--dir=$W/after" $(cat "$W/names.txt") > "$W/qdcheck_pre.txt" 2>&1
		if ! $batches qdcheck "$W/qdcheck_pre.txt" pre; then
			# quests whose data the database refuses (a task, item or faction it does not have, named by the Lua
			# too, which then never matches) stay Lua: the batch is prepared once more without them. Any other
			# problem, or a second refusal, stops.
			if [ -z "${KEEP_LUA:-}" ] && $batches refused "$W/qdcheck_pre.txt" > "$Q8_DIR/batch-$label.keep_lua"; then
				echo "batch $label: $(wc -l < "$Q8_DIR/batch-$label.keep_lua") quest(s) refused by quest-data:check stay Lua; prepared again without them (the first attempt: $W.refused)"
				rm -rf "$W.refused"
				mv "$W" "$W.refused"
				KEEP_LUA=$Q8_DIR/batch-$label.keep_lua exec sh "$0" prepare "$label" "$@"
			fi
			die "batch $label: quest-data:check (see $W/qdcheck_pre.txt)"
		fi
	fi
	ok "batch $label prepared in $W: $(wc -l < "$W/names.txt") quests; review $W/report.txt, then: $0 import $label"
	;;

import)
	[ $# -eq 1 ] || die "import N"
	label=$1
	W=$Q8_DIR/batch-$label
	[ -f "$W/status.json" ] || die "batch $label is not prepared ($W)"
	[ -e "$W/commit_sha" ] && die "batch $label was imported already (commit $(cat "$W/commit_sha"))"
	python3 -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1]))["ok"] else 1)' "$W/status.json" || \
		die "batch $label did not pass its gates"
	[ -s "$W/names.txt" ] || die "batch $label converted nothing: nothing to import"
	base=$(cat "$W/base_commit")
	rm -rf "$W/now"
	if [ -e "$W/imported" ]; then
		# resume: quests:import succeeded, the export or its commit did not
		repo_ready dirty
		world quests:export "$W/now" > "$W/now.log" 2>&1 || die "quests:export $W/now"
		$batches same "$W/after" "$W/now" > "$W/same.txt" || { head -20 "$W/same.txt"; die "batch $label was imported, but quest_scripts is no longer the converted copy: compare $W/after with the database by hand"; }
		rm -rf "$W/now"
		ok "batch $label was imported ($(cat "$W/imported")): resuming at the export and commit"
	else
		repo_ready
		[ "$(head_of)" = "$base" ] || die "$REPO moved since prepare ($base -> $(head_of)): prepare the batch again"
		world quests:export "$W/now" > "$W/now.log" 2>&1 || die "quests:export $W/now"
		$batches same "$W/before" "$W/now" > "$W/same.txt" || { head -20 "$W/same.txt"; die "quest_scripts changed since prepare: prepare the batch again"; }
		rm -rf "$W/now"
		ok "quest_scripts unchanged since prepare"
		# --expect: the same check again inside the import's transaction, under the publish lock
		world quests:import "$W/after" "--expect=$W/before" > "$W/import.log" 2>&1 || {
			tail -20 "$W/import.log"
			die "quests:import $W/after (nothing written; if the database changed since prepare, prepare the batch again)"
		}
		date -u '+%Y-%m-%dT%H:%M:%SZ' > "$W/imported"
		ok "quests:import $W/after"
	fi
	export_repo "$(cat "$W/commit.txt")" "$W/commit.log"
	sha=$(head_of)
	[ "$sha" != "$base" ] || die "nothing was committed in $REPO"
	echo "$sha" > "$W/commit_sha"
	git -C "$REPO" diff --name-only "$base" "$sha" | sort > "$W/committed.txt"
	sort "$W/files.txt" | cmp -s - "$W/committed.txt" || die "the commit $sha does not hold exactly the batch's files (see $W/committed.txt)"
	case "$(git -C "$REPO" log -1 --format=%s "$sha")" in
		"Q8 batch $label:"*) ;;
		*) echo "note: $sha is not the batch's own commit (hs-control exported first); its files are the batch's" ;;
	esac
	ok "committed $sha in $REPO"
	# what world exported is byte for byte what the converter wrote (so its JSON was canonical) and nothing else moved
	$batches same "$W/after" "$REPO" > "$W/same_after.txt" || { head -20 "$W/same_after.txt"; die "$REPO is not the converted copy after the import"; }
	ok "$REPO holds exactly the converted copy"
	# shellcheck disable=SC2046
	world quest-data:check $(cat "$W/names.txt") > "$W/qdcheck_post.txt" 2>&1
	$batches qdcheck "$W/qdcheck_post.txt" post || die "batch $label: quest-data:check of the drafts (see $W/qdcheck_post.txt)"
	ok "batch $label imported; now in game: #content apply, then #reload quest global (q8_live.sh)"
	;;

revert)
	[ $# -eq 1 ] || die "revert N"
	label=$1
	W=$Q8_DIR/batch-$label
	[ -f "$W/commit_sha" ] || die "batch $label was not imported ($W/commit_sha)"
	[ -e "$W/reverted_sha" ] && die "batch $label was reverted already ($(cat "$W/reverted_sha"))"
	base=$(cat "$W/base_commit") sha=$(cat "$W/commit_sha")
	T=$W/revert
	if [ -e "$T/imported" ]; then
		# resume: the revert's import succeeded, its export or commit did not
		repo_ready dirty
		rm -rf "$T/now"
		world quests:export "$T/now" > "$T/now.log" 2>&1 || die "quests:export $T/now"
		$batches same "$T/tree" "$T/now" > "$T/same.txt" || { head -20 "$T/same.txt"; die "batch $label's revert was imported, but quest_scripts is no longer what it imported: compare $T/tree with the database by hand"; }
		rm -rf "$T/now"
		ok "batch $label's revert was imported ($(cat "$T/imported")): resuming at the export and commit"
	else
		repo_ready
		rm -rf "$T"
		mkdir -p "$T"
		world quests:export "$T/tree" > "$T/export.log" 2>&1 || die "quests:export $T/tree"
		$batches same "$REPO" "$T/tree" > "$T/same.txt" || { head -20 "$T/same.txt"; die "quest_scripts is not what $REPO holds: export and commit it first"; }
		git -C "$REPO" diff --binary "$sha" "$base" -- $(cat "$W/files.txt") > "$T/revert.patch" || die "git diff"
		# a repository of its own, so git apply never looks at an enclosing one (hidden: quests:import skips it)
		git -C "$T/tree" init -q && git -C "$T/tree" apply "$T/revert.patch" || \
			die "the batch's files changed since it was imported (see $T/revert.patch)"
		# --expect: the database must still be what REPO holds, checked under the publish lock in the import
		world quests:import "$T/tree" "--expect=$REPO" > "$T/import.log" 2>&1 || {
			tail -20 "$T/import.log"
			die "quests:import $T/tree (nothing written; if something was published meanwhile, run revert $label again)"
		}
		date -u '+%Y-%m-%dT%H:%M:%SZ' > "$T/imported"
	fi
	export_repo "Revert Q8 batch $label ($sha)" "$T/commit.log"
	head_of > "$W/reverted_sha"
	rm -rf "$T/tree"
	ok "batch $label reverted ($(cat "$W/reverted_sha")); now in game: #content apply, then #reload quest global"
	;;

revert-all)
	[ $# -eq 0 ] || die "revert-all"
	repo_ready dirty
	# imported and not reverted, the most recent commit first (labels need not be numbers)
	todo=$(for c in "$Q8_DIR"/batch-*/commit_sha; do
		[ -f "$c" ] || continue
		W=${c%/commit_sha}
		[ -e "$W/reverted_sha" ] && continue
		echo "$(git -C "$REPO" log -1 --format=%ct "$(cat "$c")" 2>/dev/null || echo 0) $(git -C "$REPO" rev-list --count "$(cat "$c")" 2>/dev/null || echo 0) ${W##*/batch-}"
	done | sort -k1,1nr -k2,2nr | cut -d' ' -f3)
	[ -n "$todo" ] || { ok "no imported batch left to revert"; exit 0; }
	echo "reverting, in this order: $(echo $todo)"
	for label in $todo; do
		sh "$0" revert "$label" || die "revert $label (the batches before it in the order above are reverted; run revert-all again once it is fixed)"
	done
	ok "every batch reverted; now in game: #content apply, then #reload quest global"
	;;

*)
	sed -n '2,46p' "$0"
	exit 2
	;;
esac
