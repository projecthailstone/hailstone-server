#!/usr/bin/env bash
set -euo pipefail; umask 077; ulimit -c 0
tmp=$(mktemp -d /tmp/native_frames.XXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
fail() { printf 'FAIL: %s\n' "$1" >&2; exit 1; }
cat >"$tmp/fixture.cpp" <<'CPP'
#include <cstdlib>
int main(int argc, char**) {
  if (argc == 1)
    std::abort();
  std::abort();
}
CPP
g++ -g -O0 "$tmp/fixture.cpp" -o "$tmp/fixture"
keys=()
for arg in '' '' x; do
  line=4; args=()
  if [[ -n $arg ]]; then line=5; args=("$arg"); fi
  report=$(LC_ALL=C DEBUGINFOD_URLS='' timeout 20 gdb -nx --batch -iex 'set auto-load off' \
    -ex run -ex 'thread apply all bt' --args "$tmp/fixture" "${args[@]}" 2>&1) || fail 'gdb failed or timed out'
  [[ $report == *'received signal SIGABRT'* ]] || fail 'no SIGABRT'
  frame="#[0-9]+ [^"$'\n'"]*main \\([^"$'\n'"]*fixture\\.cpp:$line($|"$'\n'")"
  [[ $report =~ $frame ]] || fail 'missing expected source frame'
  hex=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')
  path="$tmp/stack-$hex.key"
  [[ ! -e $path ]] || fail 'handoff path not fresh'
  out=$(printf '%s\n' "$report" | HS_NODE_STACK_PATH="$path" timeout 20 build/bin/stack_key_test --fixture-stdin 2>/dev/null) || fail 'key helper failed'
  [[ -f $path && $(stat -c %s -- "$path") == 64 ]] || fail 'handoff is not a 64-byte file'
  key=$(<"$path")
  [[ $key =~ ^[0-9a-f]{64}$ && $out == "$key" ]] || fail 'bad key format or stdout mismatch'
  keys+=("$key")
done
[[ ${keys[0]} == "${keys[1]}" ]] || fail 'same stack produced different keys'
[[ ${keys[0]} != "${keys[2]}" ]] || fail 'different stacks produced same key'
