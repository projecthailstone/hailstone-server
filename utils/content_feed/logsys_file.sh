#!/bin/sh
# Puts the Warning, Error and Info log categories into world's and the zones' log files for a live test, and puts
# them back after (docs/server/content-registry.md slice 3a, "Wave 2 loose ends"). EQEmu writes a category to the
# log file only when its row in logsys_categories has log_to_file > 0; the defaults (and the test server) send
# Warning lines to the console only, which Spire's launcher does not keep, so a script looking for a warning line
# in a log file (boot_under_lock.sh's "adopting the journal instead", a zone's zone-links or quest-NPC warnings)
# never finds it.
#
# Usage: logsys_file.sh on STATE_FILE        saves each category's log_to_file into STATE_FILE, then sets it to 1
#                                            where it is 0. If STATE_FILE exists (an earlier run that was not
#                                            restored) it is kept, so restore still gives back the first levels.
#        logsys_file.sh restore STATE_FILE   puts the saved levels back and deletes STATE_FILE.
#   LOGSYS_SQL (required)  a command that runs SQL from its stdin on the PLAYER database (logsys_categories is there,
#                          also on a split server), printing rows tab-separated without a header, for example
#                          LOGSYS_SQL='docker exec -i <db container> mariadb -N -B <player db>' with the credentials
#                          in an option file. Its password is the caller's business: this script never prints it.
#   LOGSYS_CATEGORIES      category ids (default "11 53 54": Error, Info, Warning; common/eqemu_logsys.h).
#
# The database change takes effect when a process loads its log settings: at its start (world, and every zone that
# boots after), or at once in world and every running zone after a GM says "#logs reload" (logs_reload.quest). A
# process opens its log file only at its start, and only if some category then had a file level: on the test server
# Info already has one, so the file is there and a reload is enough. After restore the running processes keep
# writing these categories until their next start or reload; that is harmless.
set -eu
[ $# -eq 2 ] && { [ "$1" = on ] || [ "$1" = restore ]; } || { sed -n '9,23p' "$0"; exit 2; }
[ -n "${LOGSYS_SQL:-}" ] || { echo "logsys_file: LOGSYS_SQL is not set" >&2; exit 2; }
action=$1 state=$2
cats=${LOGSYS_CATEGORIES:-11 53 54}
sql() { sh -c "$LOGSYS_SQL"; }

case "$action" in
on)
  if [ ! -s "$state" ]; then
    in=$(echo "$cats" | tr ' ' ',')
    echo "SELECT log_category_id, log_to_file FROM logsys_categories WHERE log_category_id IN ($in);" |
      sql | grep -E '^[0-9]+	[0-9]+$' > "$state.tmp" || true
    n=$(wc -l < "$state.tmp")
    if [ "$n" -ne "$(echo "$cats" | wc -w)" ]; then
      echo "logsys_file: logsys_categories lacks one of the rows $cats (found $n): start world once to add them" >&2
      rm -f "$state.tmp"; exit 1
    fi
    mv "$state.tmp" "$state"
  fi
  for c in $cats; do
    echo "UPDATE logsys_categories SET log_to_file = 1 WHERE log_category_id = $c AND log_to_file = 0;"
  done | sql
  echo "logsys_file: categories $cats write to the log files (saved levels in $state)"
  ;;
restore)
  [ -s "$state" ] || { echo "logsys_file: nothing to restore ($state is missing)"; exit 0; }
  while IFS='	' read -r c level; do
    echo "UPDATE logsys_categories SET log_to_file = $level WHERE log_category_id = $c;"
  done < "$state" | sql
  rm -f "$state"
  echo "logsys_file: log file levels restored"
  ;;
esac
