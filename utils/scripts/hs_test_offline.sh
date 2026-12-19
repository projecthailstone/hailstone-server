#!/usr/bin/env bash
# Unit tests need a runtime layout even when the live database suites are disabled.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
run=$(mktemp -d)
trap 'rm -rf -- "$run"' EXIT
unset HS_TEST_DB HS_TEST_DB_SCHEMA
mkdir "$run/logs" "$run/shared"
cp "$root"/utils/patches/*.conf "$run/"
printf '%s\n' '{"server":{"database":{"host":"127.0.0.1","db":"hs_test"}}}' >"$run/eqemu_config.json"
if [[ ${1:-} == --tsan ]]; then
    HS_TSAN_RUN_DIR="$run" "$root/utils/scripts/hs_tsan_tests.sh"
else
    binary=$(realpath "${1:-$root/build/bin/tests}")
    (cd "$run" && "$binary") 2>&1 | tee "$run/output.log"
    # The test harness can report assertion failures with a zero exit code.
    grep -qE '^Total: .*100% correct' "$run/output.log"
fi
