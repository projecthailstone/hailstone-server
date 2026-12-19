#!/usr/bin/env bash
# Tests for hs-release and hs-release-prune (slice D5-1): a throwaway repository with a submodule, a fake build
# (HS_RELEASE_BUILD), a throwaway release key, and folders under a temporary directory. Touches nothing else.
#
#   utils/release/test-hs-release.sh <hs-release-tool>
#
# Run it in the build container, with the tool of the build under test:
#   docker exec hailstorm-server /src/.worktrees/<wt>/utils/release/test-hs-release.sh \
#       /src/.worktrees/<wt>/build/bin/hs-release-tool
set -uo pipefail

tool=${1:?usage: test-hs-release.sh <hs-release-tool>}
tool=$(readlink -f "$tool")
here=$(cd "$(dirname "$0")" && pwd -P)
hs_release=$here/hs-release
hs_prune=$here/hs-release-prune
[ -x "$tool" ] || { echo "no tool at $tool" >&2; exit 2; }

t=$(mktemp -d "${TMPDIR:-/tmp}/hs-release-test.XXXXXX")
cleanup() { chmod -R u+w "$t" 2>/dev/null; rm -rf "$t"; }
trap cleanup EXIT

export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.invalid GIT_COMMITTER_NAME=test
export GIT_COMMITTER_EMAIL=test@example.invalid GIT_CONFIG_NOSYSTEM=1 HOME=$t/home
mkdir -p "$HOME"

pass=0 fail=0
ok() { pass=$((pass + 1)); echo "ok   $*"; }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }

# ---- the throwaway repository ------------------------------------------------------------------------------------
lib=$t/lib
git init -q "$lib"
echo 1 > "$lib/VERSION"; git -C "$lib" add VERSION; git -C "$lib" commit -qm v1
rev1=$(git -C "$lib" rev-parse HEAD)
echo 2 > "$lib/VERSION"; git -C "$lib" commit -qam v2
rev2=$(git -C "$lib" rev-parse HEAD)

# a stand-in for vcpkg's repository: the baseline commit holds versions/baseline.json, the submodule is a later commit
vcr=$t/vcpkg-repo
git init -q "$vcr"
mkdir -p "$vcr/versions"; echo '{"default": {}}' > "$vcr/versions/baseline.json"
git -C "$vcr" add -A; git -C "$vcr" commit -qm baseline
vbase=$(git -C "$vcr" rev-parse HEAD)
echo later > "$vcr/README"; git -C "$vcr" add README; git -C "$vcr" commit -qm later
vrev=$(git -C "$vcr" rev-parse HEAD)

src=$t/src
git init -q "$src"
mkdir -p "$src/utils/patches" "$src/loginserver/login_util"
echo "OP_Test=0x1111" > "$src/utils/patches/patch_RoF2.conf"
echo "OP_A=0x1" > "$src/utils/patches/opcodes.conf"
echo "OP_Mail=0x2" > "$src/utils/patches/mail_opcodes.conf"
echo "OP_Login=0x3" > "$src/loginserver/login_util/login_opcodes_sod.conf"
echo "{\"name\": \"test\", \"builtin-baseline\": \"$vbase\"}" > "$src/vcpkg.json"
printf '[submodule "submodules/lib"]\n\tpath = submodules/lib\n\turl = %s\n' "$lib" > "$src/.gitmodules"
printf '[submodule "submodules/vcpkg"]\n\tpath = submodules/vcpkg\n\turl = %s\n' "$vcr" >> "$src/.gitmodules"
git -C "$src" add -A
git -C "$src" update-index --add --cacheinfo "160000,$rev1,submodules/lib"
git -C "$src" update-index --add --cacheinfo "160000,$vrev,submodules/vcpkg"
git -C "$src" commit -qm "A: lib at v1"
sha_a=$(git -C "$src" rev-parse HEAD)
git -C "$src" update-index --cacheinfo "160000,$rev2,submodules/lib"
echo "OP_Test=0x2222" > "$src/utils/patches/patch_RoF2.conf"
git -C "$src" add utils/patches/patch_RoF2.conf
git -C "$src" commit -qm "B: lib at v2, opcode changed" # not -a: that would drop the gitlink (no checkout)
sha_b=$(git -C "$src" rev-parse HEAD)

# the fake build: the binaries are scripts (plus the real tool), the build id is the commit's and every binary carries
# its marker (HS_BUILD_ID=<id>, as common/hs_build_id.cpp puts in real ones), and the build log says which submodule
# revision it built against
cat > "$t/fake-build" <<EOF
#!/usr/bin/env bash
set -e
src=\$1 build=\$2
mkdir -p "\$build/bin" "\$build/generated/common" "\$build/bin/hs-control-web" "\$build/tools/quest-runner"
for b in world zone loginserver ucs hs-control hsctl shared_memory; do
	printf '#!/bin/sh\necho %s\nexit 0\nHS_BUILD_ID=%s\n' "\$b" "\$FAKE_BUILD_ID" > "\$build/bin/\$b"; chmod +x "\$build/bin/\$b"
done
cp "$tool" "\$build/bin/hs-release-tool"
printf '\\0HS_BUILD_ID=%s\\0' "\$FAKE_BUILD_ID" >> "\$build/bin/hs-release-tool"
echo "fake build vcpkg checkout at \$(git -C "\$src/submodules/vcpkg" rev-parse HEAD 2>/dev/null)"
echo 'GUI' > "\$build/bin/hs-control-web/index.html"
jq -n --arg id "\$FAKE_BUILD_ID" --arg hash "\$(sha256sum < "\$build/bin/hs-control-web/index.html" | cut -c1-64)" '{build: \$id, files: {"index.html": \$hash}}' > "\$build/bin/hs-control-web/manifest.json"
echo 'print(1)' > "\$build/tools/quest-runner/runner.lua"
printf '#pragma once\n#define HS_BUILD_ID "%s"\n' "\$FAKE_BUILD_ID" > "\$build/generated/common/hs_build.h"
echo "fake build against lib VERSION=\$(cat "\$src/submodules/lib/VERSION" 2>/dev/null)"
EOF
chmod +x "$t/fake-build"

# the fake vcpkg: reads the manifest's builtin-baseline from the vcpkg root's git directory, as vcpkg does
cat > "$t/fake-vcpkg" <<'EOF'
#!/usr/bin/env bash
set -e
for a in "$@"; do
	case "$a" in
		--vcpkg-root=*) root=${a#*=} ;;
		--x-manifest-root=*) manifest=${a#*=} ;;
		--x-install-root=*) inst=${a#*=} ;;
	esac
done
base=$(jq -r '."builtin-baseline"' "$manifest/vcpkg.json")
git --git-dir="$root/.git" show "$base:versions/baseline.json" > /dev/null ||
	{ echo "fake vcpkg: while checking out baseline from commit '$base', failed to git show versions/baseline.json" >&2; exit 1; }
mkdir -p "$inst/x64-linux"; echo "$base" > "$inst/x64-linux/baseline"
echo "fake vcpkg: installed with baseline $base"
EOF
chmod +x "$t/fake-vcpkg"

export HS_SRC=$src HS_SERVER=$t/server HS_RELEASE_BUILD=$t/fake-build HS_VCPKG_EXE=$t/fake-vcpkg
export HS_RELEASE_TOOL=$tool HS_PROC=$t/proc
mkdir -p "$HS_SERVER" "$HS_PROC"
R=$HS_SERVER/releases

"$tool" keygen "$t/key" > "$t/key.pub" 2>/dev/null
check "keygen makes a 0600 key" test "$(stat -c %a "$t/key")" = 600
check "keygen refuses to overwrite" bash -c "! '$tool' keygen '$t/key' 2>/dev/null"
check "public matches keygen" test "$("$tool" public "$t/key")" = "$(cat "$t/key.pub")"
"$tool" keygen "$t/other.key" > "$t/other.pub" 2>/dev/null

# ---- a release of a commit ---------------------------------------------------------------------------------------
FAKE_BUILD_ID=$sha_a "$hs_release" --key - "$sha_a" < "$t/key" > "$t/out" 2> "$t/err"
status=$?
check "release of A succeeds" test "$status" = 0
check "release of A is in place" test -f "$R/$sha_a/release.json"
check "no .partial left" test ! -e "$R/$sha_a.partial"
check "A verifies" "$tool" verify "$t/key.pub" "$R/$sha_a"
check "A does not verify with another key" bash -c "! '$tool' verify '$t/other.pub' '$R/$sha_a' 2>/dev/null"
check "A: release.json sha" test "$(jq -r .sha "$R/$sha_a/release.json")" = "$sha_a"
check "A: release.json dev false" test "$(jq -r .dev "$R/$sha_a/release.json")" = false
check "A: submodule at rev1 in release.json" test "$(jq -r '."submodules"."submodules/lib"' "$R/$sha_a/release.json")" = "$rev1"
check "A: built against rev1 (build log)" grep -q "fake build against lib VERSION=1" "$HS_SERVER/build-cache/$sha_a.build.log"
check "A: build log names the submodule revision" grep -q "submodule submodules/lib at $rev1" "$HS_SERVER/build-cache/$sha_a.build.log"
check "A: build folder removed" test ! -e "$HS_SERVER/build-cache/$sha_a"
check "A: vcpkg installed against its baseline from a git checkout" grep -q "fake vcpkg: installed with baseline $vbase" "$HS_SERVER/build-cache/$sha_a.build.log"
check "A: the vcpkg folder is kept" bash -c "grep -qx '$vbase' '$HS_SERVER'/build-cache/vcpkg/*/x64-linux/baseline"
check "A: built against a vcpkg checkout at its revision" grep -q "fake build vcpkg checkout at $vrev" "$HS_SERVER/build-cache/$sha_a.build.log"
check "A: migrations listed (no parent)" test "$(jq '.migrations | length' "$R/$sha_a/release.json")" -gt 0
check "A: the migration linter's verdict is recorded" test "$(jq -r '.migration_lint | has("passed")' "$R/$sha_a/release.json")" = true
check "A: binaries map has zone" test "$(jq -r '.binaries.zone' "$R/$sha_a/release.json")" = "$(sha256sum < "$R/$sha_a/bin/zone" | cut -c1-64)"
check "A: patch file from A" grep -q 0x1111 "$R/$sha_a/assets/patches/patch_RoF2.conf"
check "A: opcode files" test -f "$R/$sha_a/assets/opcodes/opcodes.conf" -a -f "$R/$sha_a/assets/opcodes/mail_opcodes.conf" -a -f "$R/$sha_a/assets/opcodes/login_opcodes_sod.conf"
check "A: GUI in web/" test -f "$R/$sha_a/web/manifest.json"
check "A: quest runner in tools/" test -f "$R/$sha_a/tools/quest-runner/runner.lua"
check "A: debug info split from the tool" test -f "$R/$sha_a/debug/hs-release-tool.debug"
check "A: files 0444" test "$(stat -c %a "$R/$sha_a/release.json")" = 444
check "A: programs 0555" test "$(stat -c %a "$R/$sha_a/bin/zone")" = 555
check "A: bin/zonehost is bin/zone (a hard link, H5-8)" test "$(stat -c %i "$R/$sha_a/bin/zonehost")" = "$(stat -c %i "$R/$sha_a/bin/zone")"
check "A: folders 0555" test "$(stat -c %a "$R/$sha_a")" = 555
check "A: SHA256SUMS reads with sha256sum -c" bash -c "cd '$R/$sha_a' && sha256sum --quiet -c SHA256SUMS"

FAKE_BUILD_ID=$sha_a "$hs_release" --key - "$sha_a" < "$t/key" > "$t/out" 2> "$t/err"
check "a second release of A is refused" test $? != 0
check "  ... saying it is there already" grep -q "is there already" "$t/err"

# ---- another commit, another submodule revision --------------------------------------------------------------------
# A is the committed release: B lists only the migrations after it (none: same binary constants)
ln -s "releases/$sha_a" "$HS_SERVER/current"
FAKE_BUILD_ID=$sha_b "$hs_release" --key - "$sha_b" < "$t/key" > "$t/out" 2> "$t/err"
check "release of B succeeds" test $? = 0
check "B: submodule at rev2 in release.json" test "$(jq -r '."submodules"."submodules/lib"' "$R/$sha_b/release.json")" = "$rev2"
check "B: built against rev2 (build log)" grep -q "fake build against lib VERSION=2" "$HS_SERVER/build-cache/$sha_b.build.log"
check "B: its own patch file" grep -q 0x2222 "$R/$sha_b/assets/patches/patch_RoF2.conf"
check "B: no migrations after A" test "$(jq '.migrations | length' "$R/$sha_b/release.json")" = 0
check "B: same vcpkg.json and revision, the vcpkg folder is reused" grep -q "vcpkg: .*(cached)" "$HS_SERVER/build-cache/$sha_b.build.log"
check "A unchanged beside B" grep -q 0x1111 "$R/$sha_a/assets/patches/patch_RoF2.conf"

# ---- a build whose id is not the commit is refused ---------------------------------------------------------------
git -C "$src" commit -q --allow-empty -m C
sha_c=$(git -C "$src" rev-parse HEAD)
FAKE_BUILD_ID=$sha_a "$hs_release" --key - "$sha_c" < "$t/key" > "$t/out" 2> "$t/err"
check "a build with another build id is refused" test $? != 0
check "  ... and put nothing in place" test ! -e "$R/$sha_c"
chmod -R u+w "$R/$sha_c.partial" 2>/dev/null; rm -rf "$R/$sha_c.partial"

# ---- a binary without its build's marker -------------------------------------------------------------------------
cat > "$t/stale-build" <<EOF
#!/usr/bin/env bash
set -e
"$t/fake-build" "\$@"
printf '#!/bin/sh\\nexit 0\\nHS_BUILD_ID=0000000000old\\n' > "\$2/bin/\$STALE_BIN"
EOF
chmod +x "$t/stale-build"
FAKE_BUILD_ID=$sha_c STALE_BIN=zone HS_RELEASE_BUILD=$t/stale-build "$hs_release" --key - "$sha_c" < "$t/key" > "$t/out" 2> "$t/err"
check "a required binary of another build is refused" test $? != 0
check "  ... naming it" grep -q "bin/zone is not of build" "$t/err"
check "  ... and put nothing in place" test ! -e "$R/$sha_c"
chmod -R u+w "$R/$sha_c.partial" 2>/dev/null; rm -rf "${R:?}/${sha_c:?}.partial"
FAKE_BUILD_ID=$sha_c STALE_BIN=quest_runner_constants HS_RELEASE_BUILD=$t/stale-build "$hs_release" --key - "$sha_c" < "$t/key" > "$t/out" 2> "$t/err"
check "an optional binary of another build ..." test $? = 0 -a -f "$R/$sha_c/release.json"
check "  ... is left out" test ! -e "$R/$sha_c/bin/quest_runner_constants"
check "  ... saying so" grep -q "bin/quest_runner_constants is not of build.*left out" "$t/err"

# ---- the rename into place fails: hs-release fails and keeps the build folder --------------------------------------
git -C "$src" commit -q --allow-empty -m C2
sha_c2=$(git -C "$src" rev-parse HEAD)
cat > "$t/blocking-tool" <<EOF
#!/bin/sh
# the release's name appears while it is being checked (a concurrent hs-release): mv -T cannot replace it
[ "\$1" = verify ] && mkdir -p "$R/$sha_c2" && echo x > "$R/$sha_c2/x"
exec "$tool" "\$@"
EOF
chmod +x "$t/blocking-tool"
FAKE_BUILD_ID=$sha_c2 HS_RELEASE_TOOL=$t/blocking-tool "$hs_release" --key - "$sha_c2" < "$t/key" > "$t/out" 2> "$t/err"
check "a failed rename into place fails the release" test $? != 0
check "  ... saying so" grep -q "cannot put .* in place" "$t/err"
check "  ... not claiming it is in place" bash -c "! grep -q 'is in place' '$t/err'"
check "  ... leaving the .partial" test -d "$R/$sha_c2.partial"
check "  ... and the build folder" test -d "$HS_SERVER/build-cache/$sha_c2"
chmod -R u+w "$R/$sha_c2.partial" "$R/$sha_c2"
rm -rf "${R:?}/${sha_c2:?}.partial" "${R:?}/${sha_c2:?}" "${HS_SERVER:?}/build-cache/${sha_c2:?}"

# ---- an unknown per-build file stops the release ------------------------------------------------------------------
echo x > "$src/utils/patches/notes.txt"; git -C "$src" add utils/patches/notes.txt; git -C "$src" commit -qm D
sha_d=$(git -C "$src" rev-parse HEAD)
FAKE_BUILD_ID=$sha_d "$hs_release" --key - "$sha_d" < "$t/key" > "$t/out" 2> "$t/err"
check "an unpackaged file in utils/patches is refused" test $? != 0
check "  ... naming it" grep -q "notes.txt" "$t/err"
chmod -R u+w "$R/$sha_d.partial" 2>/dev/null; rm -rf "$R/$sha_d.partial"
git -C "$src" rm -q utils/patches/notes.txt; git -C "$src" commit -qm E
sha_e=$(git -C "$src" rev-parse HEAD)

# ---- unsigned, then finished --------------------------------------------------------------------------------------
FAKE_BUILD_ID=$sha_e "$hs_release" "$sha_e" > "$t/out" 2> "$t/err" < /dev/null
check "without a key the release is left unsigned (exit 3)" test $? = 3
check "  ... in .partial" test -d "$R/$sha_e.partial" -a ! -e "$R/$sha_e"
check "  ... with the command to finish it" grep -q -- "--finish $sha_e" "$t/err"
HS_RELEASE_PUB=$t/key.pub "$hs_release" --finish "$sha_e" --key - < "$t/other.key" > "$t/out" 2> "$t/err"
check "finishing with a key that is not release.pub is refused" test $? != 0
check "  ... and left in .partial" test -d "$R/$sha_e.partial" -a ! -e "$R/$sha_e"
HS_RELEASE_PUB=$t/key.pub "$hs_release" --finish "$sha_e" --key "$t/key" > "$t/out" 2> "$t/err"
check "finishing with the right key puts it in place" test $? = 0 -a -f "$R/$sha_e/SHA256SUMS.sig"
check "  ... and it verifies" "$tool" verify "$t/key.pub" "$R/$sha_e"

# ---- worktrees: a dirty tree is refused without --dev ---------------------------------------------------------------
git -C "$src" worktree add -q "$src/.worktrees/wt" "$sha_e" 2>/dev/null
wt=$src/.worktrees/wt
FAKE_BUILD_ID=${sha_e:0:12} "$t/fake-build" "$wt" "$wt/build" > /dev/null
echo "OP_Test=0x3333" > "$wt/utils/patches/patch_RoF2.conf"
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "a dirty worktree is refused without --dev" test $? != 0
check "  ... saying so" grep -q "local changes" "$t/err"
"$hs_release" --dev wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "--dev makes a dev release of it" test $? = 0
dev=$(ls "$R" | grep -- "^$sha_e-dev-" | head -1)
check "  ... named <sha>-dev-<stamp>" test -n "$dev"
check "  ... marked dev" test "$(jq -r .dev "$R/$dev/release.json" 2>/dev/null)" = true
check "  ... with the worktree's edited patch file" grep -q 0x3333 "$R/$dev/assets/patches/patch_RoF2.conf"
check "  ... and it verifies" "$tool" verify "$t/key.pub" "$R/$dev"
git -C "$wt" checkout -q -- utils/patches/patch_RoF2.conf
git -C "$src" commit -q --allow-empty -m F
FAKE_BUILD_ID=${sha_e:0:12} "$t/fake-build" "$wt" "$wt/build" > /dev/null
git -C "$wt" commit -q --allow-empty -m G
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "a worktree build that is not of HEAD is refused" test $? != 0
check "  ... saying to rebuild" grep -q "rebuild" "$t/err"
sha_g=$(git -C "$wt" rev-parse HEAD)
FAKE_BUILD_ID=${sha_g:0:12} "$t/fake-build" "$wt" "$wt/build" > /dev/null
gui="$wt/build/bin/hs-control-web/manifest.json"
mv "$gui" "$t/gui.good"
for problem in missing stale; do
	if [ "$problem" = stale ]; then jq '.build = "old"' "$t/gui.good" > "$gui"; fi
	"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
	check "a $problem GUI manifest is refused" test $? != 0
	check "  ... naming the GUI manifest" grep -q "missing or stale GUI manifest" "$t/err"
	chmod -R u+w "$R/$sha_g.partial" 2>/dev/null
	rm -rf "${R:?}/${sha_g:?}.partial"
done
mv "$t/gui.good" "$gui"
# a binary left over from the build before (the header is HEAD's, but zone was not rebuilt)
cp "$wt/build/bin/zone" "$t/zone.good"
printf '#!/bin/sh\nexit 0\nHS_BUILD_ID=%s\n' "${sha_e:0:12}" > "$wt/build/bin/zone"
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "a worktree build with a stale binary is refused" test $? != 0
check "  ... naming it" grep -q "bin/zone is not of build" "$t/err"
chmod -R u+w "$R/$sha_g.partial" 2>/dev/null; rm -rf "${R:?}/${sha_g:?}.partial"; cp "$t/zone.good" "$wt/build/bin/zone"
# an untracked (or ignored) per-build file would be packaged: it is a local change
echo "OP_X=0x9" > "$wt/utils/patches/patch_X.conf"
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "an untracked file in utils/patches makes the worktree dirty" test $? != 0
check "  ... saying so" grep -q "local changes" "$t/err"
rm -f "$wt/utils/patches/patch_X.conf"
echo "OP_L=0x9" > "$wt/loginserver/login_util/login_opcodes_x.conf"
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "an untracked login_util .conf makes the worktree dirty" test $? != 0
rm -f "$wt/loginserver/login_util/login_opcodes_x.conf"
"$hs_release" --from-worktree wt --key - < "$t/key" > "$t/out" 2> "$t/err"
check "a clean worktree build of HEAD is released" test $? = 0 -a -f "$R/$sha_g/release.json"
check "  ... not dev" test "$(jq -r .dev "$R/$sha_g/release.json" 2>/dev/null)" = false

# ---- the key to check against: hailstorm.json deploy.release_key ----------------------------------------------------
echo "OP_Test=0x4444" > "$wt/utils/patches/patch_RoF2.conf"
"$hs_release" --dev wt > "$t/out" 2> "$t/err" < /dev/null
check "an unsigned dev release (exit 3)" test $? = 3
dev2=$(ls "$R" | grep -- "^$sha_g-dev-.*\\.partial$" | head -1); dev2=${dev2%.partial}
check "  ... in .partial" test -n "$dev2" -a -d "$R/$dev2.partial"
git -C "$wt" checkout -q -- utils/patches/patch_RoF2.conf
mkdir -p "$HS_SERVER/keys"; cp "$t/key.pub" "$HS_SERVER/keys/rel.pub"
echo '{"deploy": {"release_key": "keys/rel.pub"}}' > "$HS_SERVER/hailstorm.json"
"$hs_release" --finish "$dev2" --key - < "$t/other.key" > "$t/out" 2> "$t/err"
check "deploy.release_key: another key is refused" test $? != 0
check "  ... naming the configured key" grep -q "keys/rel.pub" "$t/err"
check "  ... and left in .partial" test -d "$R/$dev2.partial" -a ! -e "$R/$dev2"
echo '{"deploy": {"release_key": "keys/missing.pub"}}' > "$HS_SERVER/hailstorm.json"
"$hs_release" --finish "$dev2" --key - < "$t/key" > "$t/out" 2> "$t/err"
check "deploy.release_key naming a missing file is refused" test $? != 0 -a -d "$R/$dev2.partial"
echo '{"deploy": {"release_key": "keys/rel.pub"}}' > "$HS_SERVER/hailstorm.json"
"$hs_release" --finish "$dev2" --key - < "$t/key" > "$t/out" 2> "$t/err"
check "deploy.release_key: its key puts it in place" test $? = 0 -a -f "$R/$dev2/SHA256SUMS.sig"
rm -f "$HS_SERVER/hailstorm.json"

# ---- retention -----------------------------------------------------------------------------------------------------
# releases now: A, B, C, E, dev, G, dev2. Make three more old ones by copying G under other names with older built_at.
for i in 1 2 3; do
	n=$(printf '%039d%d' 0 "$i")
	mkdir -p "$R/$n/debug"
	echo "{\"built_at\": \"2020-01-0${i}T00:00:00Z\"}" > "$R/$n/release.json"
	echo dbg > "$R/$n/debug/zone.debug"
	chmod -R a-w "$R/$n"
done
old1=$(printf '%039d1' 0) old2=$(printf '%039d2' 0) old3=$(printf '%039d3' 0)
# a process runs old2 (a fake /proc entry)
mkdir -p "$HS_PROC/4242"; ln -s "$R/$old2/bin/zone" "$HS_PROC/4242/exe"
# A is current (above); B is the previous release
mkdir -p "$HS_SERVER/state"; echo "$sha_b" > "$HS_SERVER/state/previous-release"
"$hs_prune" --keep 2 --dry-run > /dev/null 2> "$t/err"
check "prune --dry-run removes nothing" test -d "$R/$old1" -a -d "$R/$old3"
"$hs_prune" --keep 2 > /dev/null 2> "$t/err"
check "prune keeps current (A)" test -d "$R/$sha_a"
check "prune keeps previous (B)" test -d "$R/$sha_b"
check "prune keeps a running release" test -d "$R/$old2"
check "prune keeps the newest 2" bash -c "test \$(ls '$R' | grep -vE '\\.partial\$' | wc -l) -ge 5"
check "prune removes an old one" test ! -e "$R/$old1" -a ! -e "$R/$old3"
check "  ... keeping its debug info" test -f "$HS_SERVER/releases-debug/$old1/zone.debug"
touch -d '100 days ago' "$HS_SERVER/releases-debug/$old1"
"$hs_prune" --keep 2 > /dev/null 2> "$t/err"
check "debug info older than 90 days goes" test ! -e "$HS_SERVER/releases-debug/$old1"
check "  ... newer stays" test -d "$HS_SERVER/releases-debug/$old3"

echo "hs-release tests: $pass passed, $fail failed"
[ "$fail" = 0 ]
