#!/usr/bin/env bash
# hs-control slice M4c live checks, the quests git export and history (docs/server/management.md slice 4c): every
# publish holding scripts is exported to the quests folder and committed (author the change set's creator, committer
# the server); `hsctl quests log|show|restore` read it back; a failed export is retried at the next publish.
#
#   utils/control/smoke/quest_git.sh [--after-live]
#
# Settings: m3_env.sh and m4b_env.sh (M4B_PATH), plus QUESTS_DIR, the quests folder in the container (default
# /server/quests; hailstorm.json control.quests_git when set). No game client: the scripts are only published.
# --after-live: run right after quest_live.sh; first checks that `hsctl quests log M4B_PATH` lists its v1, v2 and
# the revert (the slice's live check), newest first.
# Checks:
#   1. the quests folder is a git repository of its own that hs-control commits into (git config hailstorm.quests
#      true); when it is no repository, `hs-control quests:git-init` makes one (then restart hs-control). A repository
#      hs-control did not make (a clone of a quests repository) is never adopted here: the script stops and says so
#      (adopt it by hand with `hs-control quests:git-init --adopt`, or set control.quests_git); the content export
#      folder (R8) is not inside it;
#   2. (--after-live) quest_live.sh's "probe v1", "probe v2" and "revert of #B" are in the history;
#   3. v1 (A), v2 (B) and the revert of B (C) published: each gets git_commit; `quests log` lists C, B, A with their
#      change set ids; A's commit has the owner as author and "Hailstone Server" as committer;
#   4. `quests show A --body` is v1; `quests show B` is a diff adding "Control test two";
#   5. `quests restore PATH B` makes a draft (D) holding v2; published, the script is v2 and D is the newest commit;
#      the content developer cannot restore a script (403);
#   6. a failed export: with the repository's index locked, E's publish commits nothing (git_commit stays NULL);
#      unlocked, F's publish commits E and F in one commit whose message names E;
#   7. clean-up: `quests rm` published (G), committed; the script is gone and the working tree is clean.
set -u
after_live=0
[ "${1:-}" = --after-live ] && after_live=1 && shift
[ $# -eq 0 ] || { sed -n '5,9p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
qdir=${QUESTS_DIR:-/server/quests}

in_repo() { docker exec "$container" git -C "$qdir" "$@"; }

# wait_git ID...: waits up to 30 s for every named change set to have git_commit
wait_git() {
	local end=$(($(date +%s) + 30)) id
	while [ "$(date +%s)" -lt "$end" ]; do
		local all=1
		for id in "$@"; do
			case "$(cs_field "$id" git_commit)" in ''|null) all=0 ;; esac
		done
		[ $all = 1 ] && return 0
		sleep 1
	done
	return 1
}

# 1. the repository
status=$(hsctl --json status 2>&1)
[ "$(echo "$status" | jq -r '.world.connected' 2>/dev/null)" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
top=$(in_repo rev-parse --show-toplevel 2>/dev/null)
if [ "$top" != "$qdir" ]; then
	out=$(docker exec "$container" /server/bin/hs-control quests:git-init 2>&1)
	top=$(in_repo rev-parse --show-toplevel 2>/dev/null)
	[ "$top" = "$qdir" ] && [ -n "$(in_repo log -1 --format=%H 2>/dev/null)" ] &&
		[ "$(in_repo config --local --get hailstorm.quests 2>/dev/null)" = true ] &&
		pass "hs-control quests:git-init made $qdir a repository: $(echo "$out" | tail -1)" ||
		{ fail "quests:git-init: $out"; exit 1; }
	# hs-control checks the repository at its start: its history works at once, its export after a restart
	fail "restart hs-control (docker exec $container pkill -x hs-control) so it exports to $qdir, then run this again"
	exit 1
elif [ "$(in_repo config --local --get hailstorm.quests 2>/dev/null)" != true ]; then
	fail "$qdir is a git repository hs-control did not make ($(in_repo remote get-url origin 2>/dev/null || echo 'no origin')):" \
		"it is not written. Adopt it with 'hs-control quests:git-init --adopt' (commits go onto its branch" \
		"$(in_repo rev-parse --abbrev-ref HEAD 2>/dev/null)), or set control.quests_git to a folder of its own"
	exit 1
else
	pass "$qdir is hs-control's git repository ($(in_repo rev-list --count HEAD 2>/dev/null) commits)"
fi
if docker exec "$container" sh -c "find '$qdir' -mindepth 1 -maxdepth 1 -name content -type d" | grep -q .; then
	fail "$qdir/content exists: the content export (R8) must be beside the quests folder, not in it"
fi
if hsctl quests cat "$probe_path" >/dev/null 2>&1; then
	fail "$probe_path is already stored (an earlier run?): remove it with hsctl quests rm $probe_path"
	exit 1
fi

# 2. after quest_live.sh
if [ $after_live = 1 ]; then
	log=$(hsctl --json quests log "$probe_path" 2>&1)
	subjects=$(echo "$log" | jq -r '.items[].subject' 2>/dev/null)
	v1=$(echo "$subjects" | grep -n ': probe v1$' | tail -1 | cut -d: -f1)
	v2=$(echo "$subjects" | grep -n ': probe v2$' | tail -1 | cut -d: -f1)
	rv=$(echo "$subjects" | grep -n ': revert of #[0-9]*: probe v2$' | tail -1 | cut -d: -f1)
	[ -n "$v1" ] && [ -n "$v2" ] && [ -n "$rv" ] && [ "$rv" -lt "$v2" ] && [ "$v2" -lt "$v1" ] &&
		pass "quests log $probe_path lists quest_live.sh's v1, v2 and the revert, newest first" ||
		fail "quests log after quest_live.sh: $(echo "$subjects" | head -12 | tr '\n' '|')"
fi

put_file v1.lua "$(script_body "Control test one")"
put_file v2.lua "$(script_body "Control test two")"
put_file v3.lua "$(script_body "Control test three")"

# 3. three publishes, three commits
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v1.lua -m "git v1" 2>&1); A=$(echo "$out" | cs_id)
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v2.lua -m "git v2" 2>&1); B=$(echo "$out" | cs_id)
[ -n "$A" ] && [ -n "$B" ] || { fail "publishing v1 and v2: $out"; exit 1; }
out=$(hsctl --json cs revert "$B" 2>&1); C=$(echo "$out" | cs_id)
hsctl cs publish "$C" >/dev/null 2>&1
if wait_git "$A" "$B" "$C"; then
	pass "change sets $A, $B and $C committed"
else
	fail "git_commit: $A=$(cs_field "$A" git_commit) $B=$(cs_field "$B" git_commit) $C=$(cs_field "$C" git_commit)"
fi
log=$(hsctl --json quests log "$probe_path" 2>&1)
ids=$(echo "$log" | jq -r '[.items[0:3][].changeset] | map(tostring) | join(" ")' 2>/dev/null)
[ "$ids" = "$C $B $A" ] && pass "quests log: $C $B $A, newest first" || fail "quests log: $ids ($log)"
sha_a=$(echo "$log" | jq -r --argjson id "$A" '.items[] | select(.changeset == $id) | .sha' | head -1)
sha_b=$(echo "$log" | jq -r --argjson id "$B" '.items[] | select(.changeset == $id) | .sha' | head -1)
[ "$sha_a" = "$(cs_field "$A" git_commit)" ] && pass "change set $A's git_commit is its commit" ||
	fail "change set $A: git_commit $(cs_field "$A" git_commit), log $sha_a"
who=$(in_repo log -1 --format='%an|%ae|%cn|%s' "$sha_a" 2>&1)
[[ $who == "$owner|admin-"*"@hs-control|Hailstone Server|change set #$A: git v1" ]] &&
	pass "commit $A: author $owner, committer Hailstone Server" || fail "commit $A: $who"
in_repo log -1 --format=%b "$sha_a" | grep -q '^Content version [0-9]' && pass "commit $A names its content version" ||
	fail "commit $A's body: $(in_repo log -1 --format=%b "$sha_a" | tr '\n' '|')"

# 4. show
[ "$(hsctl quests show "$sha_a" "$probe_path" --body 2>&1)" = "$(script_body "Control test one")" ] &&
	pass "quests show $A --body is v1" || fail "quests show --body: $(hsctl quests show "$sha_a" "$probe_path" --body 2>&1 | head -3)"
out=$(hsctl quests show "${sha_b:0:12}" "$probe_path" 2>&1)
[[ $out == *"+"*"Control test two"* && $out == *"-"*"Control test one"* ]] && pass "quests show $B: the diff from v1 to v2" ||
	fail "quests show $B: $out"

# 5. restore
out=$(hsctl_dev quests restore "$probe_path" "$sha_b" 2>&1)
[[ $? == 1 && $out == *"403"* ]] && pass "a content developer cannot restore a script (403)" || fail "developer restore: $out"
out=$(hsctl --json quests restore "$probe_path" "$sha_b" 2>&1); D=$(echo "$out" | cs_id)
if [ -n "$D" ] && [ "$(echo "$out" | jq -r '.state')" = draft ] && [ "$(echo "$out" | jq -r '.rows | length')" = 1 ]; then
	pass "quests restore: draft $D with one row"
	hsctl cs publish "$D" >/dev/null 2>&1
	[ "$(hsctl quests cat "$probe_path" 2>/dev/null)" = "$(script_body "Control test two")" ] &&
		pass "restored v2 published ($D)" || fail "after the restore: $(hsctl quests cat "$probe_path" 2>&1 | head -3)"
	wait_git "$D" && [ "$(hsctl --json quests log "$probe_path" | jq -r '.items[0].changeset')" = "$D" ] &&
		pass "change set $D is the newest commit" || fail "restore commit: $(cs_field "$D" git_commit)"
else
	fail "quests restore: $out"
fi

# 6. a failed export, retried at the next publish
docker exec "$container" touch "$qdir/.git/index.lock"
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v1.lua -m "git while locked" 2>&1); E=$(echo "$out" | cs_id)
sleep 8
[ -n "$E" ] && [ "$(cs_field "$E" git_commit)" = null ] && pass "with git's index locked, $E is published but not committed" ||
	fail "locked export: $E git_commit $(cs_field "$E" git_commit) ($out)"
docker exec "$container" rm -f "$qdir/.git/index.lock"
# F puts v3, not v2: step 5 left v2 committed, so E (v1) then v2 would leave the tree as HEAD has it and nothing
# would be committed (both sets are then recorded against HEAD, correctly, but the retry is not shown)
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v3.lua -m "git after the lock" 2>&1); F=$(echo "$out" | cs_id)
if wait_git "$E" "$F" && [ "$(cs_field "$E" git_commit)" = "$(cs_field "$F" git_commit)" ]; then
	msg=$(in_repo log -1 --format=%B "$(cs_field "$F" git_commit)")
	[[ $msg == "change set #$F: git after the lock"* && $msg == *"change set #$E: git while locked"* ]] &&
		pass "the retry committed $E and $F in one commit, naming both" || fail "retry message: $msg"
else
	fail "retry: $E=$(cs_field "$E" git_commit) $F=$(cs_field "$F" git_commit)"
fi

# 7. clean-up
out=$(hsctl --json quests rm "$probe_path" -m "quest_git clean-up" 2>&1); G=$(echo "$out" | cs_id)
if [ -n "$G" ] && ! hsctl quests cat "$probe_path" >/dev/null 2>&1 && wait_git "$G"; then
	pass "clean-up: $probe_path removed and committed ($G)"
else
	fail "clean-up ($out): remove it with hsctl quests rm $probe_path"
fi
[ -z "$(in_repo status --porcelain 2>&1)" ] && pass "the quests working tree is clean" ||
	fail "uncommitted in $qdir: $(in_repo status --porcelain | head -5 | tr '\n' '|')"
wait_live ${A:-} ${B:-} ${C:-} ${D:-} ${E:-} ${F:-} ${G:-} && pass "every published change set is live" ||
	fail "not live: $(for id in ${A:-} ${B:-} ${C:-} ${D:-} ${E:-} ${F:-} ${G:-}; do echo -n "$id=$(cs_field "$id" live_state) "; done)"

exit $failed
