#!/usr/bin/env bash
# D5-1's live test on the test server (hot-patch-ops.md 15, D5-1 "Live"), run by the integrator on the host, from the
# eqemu checkout's parent folder layout (hailstorm-server/{eqemu,test-server}). Each step says what it changes.
#
#   live-d5-1.sh key                      a throwaway release key in $KEYDIR (until the owner makes the real one,
#                                         runbook-release-key.md); writes nothing under the server folder
#   live-d5-1.sh release <worktree>       builds <worktree> with its build id, then releases/<sha> from that build
#                                         (hs-release --from-worktree), signed with $KEYDIR's key
#   live-d5-1.sh full <ref>               the real path: hs-release <ref> (git archive, submodules, vcpkg, own build;
#                                         the first one also installs vcpkg packages, which takes a long time)
#   live-d5-1.sh switch <release-name>    points runtime/bin at releases/<name>/bin (the old target saved in
#                                         runtime/.bin-before-d5-1); restart the server's processes after it
#   live-d5-1.sh check                    the lines each process logs about its build and release
#   live-d5-1.sh dev-renamed <worktree>   a dev release of the same build whose patch_RoF2.conf renames one opcode
#                                         (OP_ExploreUnknown -> OP_ExploreUnknownD51; the worktree's file is put back)
#   live-d5-1.sh zone-from <release-name> starts one dynamic zone from that release (logs/d5-1-zone-<name>.log)
#   live-d5-1.sh restore                  points runtime/bin back where it was
#
# The test: key; release step5; switch <sha>; restart world, login, UCS, zones and hs-control; check (every process
# says `release [/server/releases/<sha>]` and RoF2's patch file is the release's); run the live smoke set unchanged.
# Then dev-renamed step5; zone-from <dev name>: that zone logs the dev release's patch file while the others log
# <sha>'s, side by side. Finally restore (and restart) if the test server should go back to the worktree build.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
top=$(cd "$eqemu/.." && pwd -P)
case "$eqemu" in */.worktrees/*) top=$(cd "${eqemu%%/.worktrees/*}/.." && pwd -P) ;; esac
runtime=$top/test-server/runtime
C=${C:-hailstorm-server}
KEYDIR=${KEYDIR:-${XDG_RUNTIME_DIR:-/tmp}/hs-d5-1-key}
die() { echo "live-d5-1: $*" >&2; exit 1; }

cmd=${1:-}; shift || true
case "$cmd" in
	key)
		mkdir -p "$KEYDIR"; chmod 700 "$KEYDIR"
		[ -f "$KEYDIR/release.key" ] && die "$KEYDIR/release.key is there already"
		docker exec "$C" sh -c 'k=$(mktemp -u) && /src/.worktrees/'"${WT:-step5}"'/build/bin/hs-release-tool keygen "$k" >/dev/null 2>&1 && cat "$k" && rm -f "$k"' \
			> "$KEYDIR/release.key"
		chmod 600 "$KEYDIR/release.key"
		docker exec -i "$C" "/src/.worktrees/${WT:-step5}/build/bin/hs-release-tool" public - < "$KEYDIR/release.key" > "$KEYDIR/release.pub"
		echo "throwaway key in $KEYDIR (public: $(cat "$KEYDIR/release.pub"))"
		;;
	release)
		wt=${1:?worktree}
		sha12=$(git -C "$eqemu/.worktrees/$wt" rev-parse --short=12 HEAD 2>/dev/null || git -C "$eqemu" rev-parse --short=12 HEAD)
		docker exec -e BUILD_JOBS="${BUILD_JOBS:-4}" -e HAILSTORM_BUILD_ID="$sha12" "$C" hst-build-wt "$wt" all
		docker exec -i -e HS_RELEASE_PUB=none "$C" "/src/.worktrees/$wt/utils/release/hs-release" --from-worktree "$wt" --key - \
			< "$KEYDIR/release.key"
		;;
	full)
		ref=${1:?ref}
		docker exec -i -e BUILD_JOBS="${BUILD_JOBS:-4}" "$C" "/src/.worktrees/${WT:-step5}/utils/release/hs-release" --key - "$ref" \
			< "$KEYDIR/release.key"
		;;
	switch)
		name=${1:?release name}
		[ -d "$runtime/releases/$name/bin" ] || die "no $runtime/releases/$name/bin"
		[ -e "$runtime/.bin-before-d5-1" ] || readlink "$runtime/bin" > "$runtime/.bin-before-d5-1"
		ln -sfn "/server/releases/$name/bin" "$runtime/bin"
		echo "runtime/bin -> /server/releases/$name/bin (was $(cat "$runtime/.bin-before-d5-1")); restart the processes now"
		;;
	check)
		docker exec "$C" sh -c 'grep -rhoE "Build \[[^]]*\](, release \[[^]]*\])?|Release \[[^]]*\]: [^;]*|Patch \[RoF2\] opcodes from \[[^]]*\]" /server/logs 2>/dev/null | sort | uniq -c | sort -rn | head -40'
		;;
	dev-renamed)
		wt=${1:?worktree}
		f=$eqemu/.worktrees/$wt/utils/patches/patch_RoF2.conf
		[ -f "$f" ] || f=$eqemu/utils/patches/patch_RoF2.conf
		# the copy goes outside the worktree: hs-release packages (or refuses) every file in utils/patches
		bak=$(mktemp "${TMPDIR:-/tmp}/d5-1-patch_RoF2.XXXXXX")
		cp "$f" "$bak"
		trap 'cat "$bak" > "$f" && rm -f "$bak"' EXIT
		sed -i 's/^OP_ExploreUnknown=/OP_ExploreUnknownD51=/' "$f"
		grep -q '^OP_ExploreUnknownD51=' "$f" || die "no OP_ExploreUnknown line in $f"
		docker exec -i -e HS_RELEASE_PUB=none "$C" "/src/.worktrees/$wt/utils/release/hs-release" --dev "$wt" --key - \
			< "$KEYDIR/release.key"
		;;
	zone-from)
		name=${1:?release name}
		docker exec -d "$C" sh -c "cd /server && exec /server/releases/$name/bin/zone > /server/logs/d5-1-zone-$name.log 2>&1"
		sleep 5
		docker exec "$C" grep -E 'Build \[|Release \[|Patch \[RoF2\]' "/server/logs/d5-1-zone-$name.log" || true
		echo "stop it with: docker exec $C pkill -f '/server/releases/$name/bin/zone'"
		;;
	restore)
		[ -f "$runtime/.bin-before-d5-1" ] || die "nothing saved"
		ln -sfn "$(cat "$runtime/.bin-before-d5-1")" "$runtime/bin"
		rm -f "$runtime/.bin-before-d5-1"
		echo "runtime/bin -> $(readlink "$runtime/bin"); restart the processes now"
		;;
	*) sed -n '2,24p' "$0"; exit 2 ;;
esac
