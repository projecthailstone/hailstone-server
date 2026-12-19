#!/usr/bin/env bash
# The unit tests under ThreadSanitizer (docs/server/zone-hosts.md H5-2, "TSan unit runs").
#
# Run inside the build container, from any directory:
#   docker exec -e BUILD_JOBS=4 hailstorm-server /src/.worktrees/<name>/utils/scripts/hs_tsan_tests.sh
#   (or /src/utils/scripts/hs_tsan_tests.sh for the main checkout)
# It configures <repo>/build-tsan once (-DEQEMU_SANITIZE=thread, tests on), builds `tests` there and runs
# them from /server (as the normal unit run does). Exit 0 only when every test passes and TSan reported nothing.
# Extra arguments go to ninja (e.g. -k 0). TSAN_OPTIONS may be set to add options; the suppressions file
# utils/scripts/tsan.supp lists third-party races that are not ours, each with its reason.
#
# Settings (environment), for the zone host run (H5-5b, utils/hosts/smoke/h5_5b.sh) and for CI:
#   HS_TSAN_TARGETS  what to build (default: tests). `zone` builds the TSan zone and its bin/zonehost link.
#   HS_TSAN_RUN      0: build only, run nothing (default 1: run the unit tests; needs `tests` in the targets)
#   HS_TSAN_RUN_DIR  where the unit tests run (default /server, as the container's unit run; CI: the build folder)
#   HS_VCPKG_TOOLCHAIN, HS_VCPKG_INSTALLED, HS_VCPKG_MANIFEST_INSTALL  vcpkg for a new build-tsan (defaults: the
#                    container's /src/submodules/vcpkg toolchain, /src/build/vcpkg_installed, OFF)
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
build="$repo/build-tsan"
targets=${HS_TSAN_TARGETS:-tests}
run=${HS_TSAN_RUN:-1}
run_dir=${HS_TSAN_RUN_DIR:-/server}
# Submodules are not checked out in a worktree: use the main checkout's (as hst-build-wt does). Only for a worktree,
# and only when its submodules folder holds no files (git leaves empty folders there): a checkout with any submodule
# content is never removed, and the main checkout must have its own.
if [ ! -e "$repo/submodules/vcpkg/scripts" ]; then
	case "$repo" in
	*/.worktrees/*) ;;
	*) echo "no submodules/vcpkg in $repo: run 'git submodule update --init' there first" >&2; exit 1 ;;
	esac
	if [ -L "$repo/submodules" ]; then
		echo "$repo/submodules is a link without vcpkg/scripts behind it: fix it by hand" >&2; exit 1
	fi
	if [ -e "$repo/submodules" ] && [ -n "$(find "$repo/submodules" ! -type d -print -quit)" ]; then
		echo "$repo/submodules has files but no vcpkg/scripts: not replacing it; check out vcpkg there or empty it" >&2
		exit 1
	fi
	[ ! -e "$repo/submodules" ] || find "$repo/submodules" -depth -type d -exec rmdir {} +
	ln -s ../../submodules "$repo/submodules"
fi
if [ ! -f "$build/build.ninja" ]; then
	cmake -S "$repo" -B "$build" -G Ninja \
		-DCMAKE_BUILD_TYPE=RelWithDebInfo \
		-DCMAKE_TOOLCHAIN_FILE="${HS_VCPKG_TOOLCHAIN:-/src/submodules/vcpkg/scripts/buildsystems/vcpkg.cmake}" \
		-DVCPKG_INSTALLED_DIR="${HS_VCPKG_INSTALLED:-/src/build/vcpkg_installed}" \
		-DVCPKG_MANIFEST_INSTALL="${HS_VCPKG_MANIFEST_INSTALL:-OFF}" \
		-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
		-DEQEMU_BUILD_SERVER=ON -DEQEMU_BUILD_LOGIN=OFF -DEQEMU_BUILD_LUA=ON -DEQEMU_BUILD_PERL=ON \
		-DEQEMU_BUILD_CLIENT_FILES=OFF -DEQEMU_BUILD_TESTS=ON -DEQEMU_BUILD_PCH=ON \
		-DEQEMU_SANITIZE=thread
fi
# shellcheck disable=SC2086 # the targets are a list
nice -n 10 ninja -C "$build" -j"${BUILD_JOBS:-4}" "$@" $targets
[ "$run" != 0 ] || exit 0

log=$(mktemp /tmp/hs_tsan_tests.XXXXXX.log)
cd "$run_dir"
set +e
TSAN_OPTIONS="halt_on_error=0 second_deadlock_stack=1 history_size=4 suppressions=$repo/utils/scripts/tsan.supp ${TSAN_OPTIONS:-}" \
	"$build/bin/tests" >"$log" 2>&1
status=$?
set -e
reports=$(grep -c '^WARNING: ThreadSanitizer' "$log" || true)
# suites that are not 100%, the TSan summaries by place, and the total line
grep -E '% correct' "$log" | grep -v '100% correct' || true
grep -E '^SUMMARY: ThreadSanitizer' "$log" | sort | uniq -c | sort -rn | head -40 || true
grep -E '^Total: ' "$log" || true
echo "log: $log"
echo "exit status $status, ThreadSanitizer reports $reports"
if [ "$status" -ne 0 ] || [ "$reports" -ne 0 ] || ! grep -qE '^Total: .*100% correct' "$log"; then
	exit 1
fi
