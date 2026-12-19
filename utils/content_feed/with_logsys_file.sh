#!/bin/sh
# Runs a live test with Warning, Error and Info written to world's and the zones' log files, then gives the levels
# back (logsys_file.sh), also when the test fails or is interrupted. For a test whose checks (or whose reader) look
# for warning lines in a log file, such as the zone-links and quest-NPC warnings of hailstone-native.md's N5 and N6.
#
# Usage: with_logsys_file.sh COMMAND [ARGS...]     exits with COMMAND's status
#   LOGSYS_SQL     required, as for logsys_file.sh (the PLAYER database).
#   LOGSYS_STATE   as for boot_under_lock.sh (default ${TMPDIR:-/tmp}/hs_logsys_file.state).
#   RELOAD_LOGIN   "HOST[:PORT] USER PASS CHAR" of a GM (status 255): before COMMAND, playprobe logs in and says
#                  "#logs reload" (logs_reload.quest), so world and the running zones take the levels now. Unset, they
#                  take them at their next start (a COMMAND that restarts world, as boot_under_lock.sh does).
#   PLAYPROBE      the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR as for live_smoke.sh.
#
# Example (N6, warnings seen in the zone log):
#   LOGSYS_SQL='...' RELOAD_LOGIN="$HOST $USER $PASS $CHAR" CONTENT_SQL='...' PLAYER_SQL='...' \
#     utils/content_feed/with_logsys_file.sh utils/hailstone_native/smoke/zone_links.sh $HOST $USER $PASS $CHAR
set -u
[ $# -ge 1 ] || { sed -n '6,17p' "$0"; exit 2; }
[ -n "${LOGSYS_SQL:-}" ] || { echo "with_logsys_file: LOGSYS_SQL is not set" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
state=${LOGSYS_STATE:-${TMPDIR:-/tmp}/hs_logsys_file.state}

"$here/logsys_file.sh" on "$state" || exit 1
trap '"$here/logsys_file.sh" restore "$state"' EXIT
trap 'exit 130' INT TERM

if [ -n "${RELOAD_LOGIN:-}" ]; then
  # shellcheck disable=SC2086 # four words on purpose
  set -- ${RELOAD_LOGIN} "$@"
  login_host=$1 login_user=$2 login_pass=$3 login_char=$4
  shift 4
  out=$(mktemp)
  if timeout 120 "${PLAYPROBE:-playprobe}" "$login_host" "$login_user" "$login_pass" --char "$login_char" \
      --seconds 30 --quest "$here/logs_reload.quest" > "$out" 2>&1; then
    echo "with_logsys_file: world and the zones reloaded their log settings"
  else
    echo "with_logsys_file: the #logs reload login failed:"; grep 'QUEST' "$out" | tail -5 | sed 's/^/  /'
    rm -f "$out"; exit 1
  fi
  rm -f "$out"
fi

"$@"
rc=$?
exit "$rc"
