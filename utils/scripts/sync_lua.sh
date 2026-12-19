#!/usr/bin/env bash
# Keeps libs/lua the same Lua 5.5.1 as Hailstone's (hailstone-client third_party/lua) plus this server's changes
# (libs/lua/hailstone-server.patch: 5.1-style number text and integer truncation for the quests written for LuaJIT).
#
#   utils/scripts/sync_lua.sh <hailstone-client checkout>          copy the client's Lua and apply the patch
#   utils/scripts/sync_lua.sh --check <hailstone-client checkout>  exit 1 if libs/lua differs from that
set -euo pipefail

check=0
if [[ "${1:-}" == "--check" ]]; then
	check=1
	shift
fi
client="${1:?usage: sync_lua.sh [--check] <hailstone-client checkout>}"
src="$client/third_party/lua"
here="$(cd "$(dirname "$0")/../.." && pwd)"
dst="$here/libs/lua"
[[ -f "$src/lua.h" ]] || { echo "no Lua at $src" >&2; exit 2; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp "$src"/*.c "$src"/*.h "$src"/lua.hpp "$src"/LICENSE.txt "$work"/
rm -f "$work/lua.c" "$work/luac.c"
(cd "$work" && patch -s -p1 < "$dst/hailstone-server.patch")

if (( check )); then
	status=0
	for f in "$work"/*; do
		cmp -s "$f" "$dst/$(basename "$f")" || { echo "differs: libs/lua/$(basename "$f")"; status=1; }
	done
	for f in "$dst"/*.[ch] "$dst"/lua.hpp; do
		[[ -e "$work/$(basename "$f")" ]] || { echo "extra: libs/lua/$(basename "$f")"; status=1; }
	done
	(( status == 0 )) && echo "libs/lua matches $src plus hailstone-server.patch"
	exit $status
fi

cp "$work"/* "$dst"/
echo "libs/lua updated from $src"
