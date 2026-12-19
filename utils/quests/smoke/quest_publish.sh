#!/bin/sh
# Quest data slice Q5, live (docs/server/quest-data.md 11.4): quest drafts published by #content apply.
#   1. a new draft (hs_test/q5_publish) is applied: "1 quest changed"; hs_quest_published holds it live, with the
#      journal's hash, at the new version.
#   2. a bad action (an item that does not exist) refuses the apply: the answer names the quest; the content version
#      and the published row do not move. The bad action is then taken out (back to what is published).
#   3. drift: the published row is deleted (#content status reports the drift), then its body edited by hand
#      (status reads no bodies: only the apply finds it), then its has_trade flag flipped. Each time the next #content apply repairs it with a new
#      version ("repaired, no quest changed").
#   4. (only with RESTART set) the bad action again, world restarted: the client still gets the feed at the same
#      version (boot.quest), and the boot apply refused (world log); #content status shows no quest data drift (the
#      published row is the journal's, though the served state withholds the quest). The bad action is taken out again.
#   5. the draft is deleted and applied: the published row becomes a tombstone. The status answer's timing line
#      ("compiled and checked N quests in X s") is printed.
# The draft is removed on exit whatever happens; a leftover from a killed run is removed first (and applied away at
# step 5).
#
# Usage: quest_publish.sh HOST[:PORT] USER PASS CHAR
#   The servers run this build (world made hs_quest_published at boot). CHAR is a GM (status 255).
#   MARIADB    the client command for the content database, as one string (default: mariadb), for example
#              MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>'. Its password is the
#              caller's business: this script never prints it.
#   PLAYPROBE  the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR must be set as for live_smoke.sh.
#   RESTART    optional: a command that restarts world (and zones) and returns once they accept logins. Without it
#              step 4 is skipped.
#   Q5_LOGS    where the probe logs are copied (default /tmp).
set -eu
[ $# -eq 4 ] || { sed -n '2,26p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)/quest_publish
probe=${PLAYPROBE:-playprobe}
mariadb=${MARIADB:-mariadb}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
name=hs_test/q5_publish

# one statement; prints the first column of the first row (batch output: a header line, then the rows)
q() { printf '%s\n' "$1" | $mariadb | sed -n 2p | cut -f1; }
sql() { printf '%s\n' "$1" | $mariadb > /dev/null; }

remove_draft() { sql "DELETE FROM hs_quest WHERE name = '$name';" || echo "FAIL the draft could not be removed: DELETE FROM hs_quest WHERE name = '$name'"; }
cleanup() { remove_draft; rm -rf "$work"; }
trap cleanup EXIT

# the draft: hail answered with a say (the rule and action ids come from the insert)
add_draft() {
  sql "INSERT INTO hs_quest (name, title, return_items, enabled, notes, updated_by) VALUES ('$name', 'Q5 live test', 'rule', 1, '', 'q5');
INSERT INTO hs_quest_rule (quest_id, \`event\`, seq, \`stop\`) SELECT id, 'say', 1, 1 FROM hs_quest WHERE name = '$name';
INSERT INTO hs_quest_keyword (rule_id, seq, \`match\`, \`text\`) SELECT r.id, 1, 'contains', 'hail' FROM hs_quest_rule r JOIN hs_quest q ON q.id = r.quest_id WHERE q.name = '$name';
INSERT INTO hs_quest_action (rule_id, seq, kind, args) SELECT r.id, 1, 'say', '{\"form\":\"say\",\"text\":\"Q5 published.\"}' FROM hs_quest_rule r JOIN hs_quest q ON q.id = r.quest_id WHERE q.name = '$name';"
}
bad_action() {
  sql "INSERT INTO hs_quest_action (rule_id, seq, kind, args) SELECT r.id, 2, 'item', '{\"form\":\"client\",\"item\":$missing}' FROM hs_quest_rule r JOIN hs_quest q ON q.id = r.quest_id WHERE q.name = '$name';"
}
no_bad_action() {
  sql "DELETE a FROM hs_quest_action a JOIN hs_quest_rule r ON r.id = a.rule_id JOIN hs_quest q ON q.id = r.quest_id WHERE q.name = '$name' AND a.seq = 2;"
}

meta_version() { q "SELECT version FROM hs_content_meta WHERE id = 1;"; }
pub() { q "SELECT $1 FROM hs_quest_published WHERE name = '$name';"; }
journal_hash() { q "SELECT hash FROM hs_content_feed WHERE domain = 22 AND row_key = '$name';"; }

fail=0
pass() { echo "PASS $1"; }
bad() { fail=1; echo "FAIL $1"; }
# run NAME SECONDS: plays NAME.quest, prints its result and the content answers it saw
run() {
  rc=0
  timeout $(($2 + 60)) "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$2" --quest "$here/$1.quest" > "$work/$1.log" 2>&1 || rc=$?
  summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
  if [ "$rc" = 0 ]; then
    pass "$1: ${summary#QUEST SUMMARY: }"
  else
    bad "$1: ${summary:-no summary (exit $rc)}"
    grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
  fi
  grep -iE 'chat: content|quest data' "$work/$1.log" | sed 's/^/  /' || true
  cp "$work/$1.log" "${Q5_LOGS:-/tmp}/q5_$1.log" 2>/dev/null || true
}
# need LOG TEXT: the answers the last run of LOG saw hold TEXT
need() {
  if grep -iE 'chat: content|quest data' "$work/$1.log" | grep -qiF "$2"; then
    pass "$1: the answer holds \"$2\""
  else
    bad "$1: the answer does not hold \"$2\""
  fi
}
# published_live: the row is live, with the journal's hash, at the content version
published_live() {
  v=$(meta_version) jh=$(journal_hash)
  if [ "$(pub deleted)" = 0 ] && [ -n "$jh" ] && [ "$(pub json_hash)" = "$jh" ] && [ "$(pub version)" = "$v" ]; then
    pass "$1: $name published live at version $v with the journal's hash"
  else
    bad "$1: $name published: deleted=$(pub deleted) json_hash=$(pub json_hash) version=$(pub version); journal hash=$jh, content version=$v"
  fi
}

[ "$(q "SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_quest_published';")" = 1 ] \
  || { echo "FAIL hs_quest_published does not exist: world of this build has not booted on this database"; exit 1; }
missing=$(q "SELECT COALESCE(MAX(id), 0) + 1 FROM items;")

# leftovers of a killed run go out with the first apply
remove_draft

# 1. a new draft
add_draft
run apply 40
need apply "1 quest changed"
published_live apply

# 2. refused whole
before_version=$(meta_version) before_hash=$(pub json_hash)
bad_action
run refused 40
need refused "$name"
need refused "$missing"
[ "$(meta_version)" = "$before_version" ] && [ "$(pub json_hash)" = "$before_hash" ] \
  && pass "refused: version $before_version and the published row unchanged" \
  || bad "refused: the version or the published row moved"
no_bad_action

# 3. drift: a missing row, then a body edited by hand
sql "DELETE FROM hs_quest_published WHERE name = '$name';"
run status 30
need status "Quest data drift"
need status "1 missing ($name)"
run apply 40
need apply "repaired, no quest changed"
published_live "apply (repair of a missing row)"

sql "UPDATE hs_quest_published SET body = CONCAT(body, ' ') WHERE name = '$name';"
run apply 40
need apply "repaired, no quest changed"
published_live "apply (repair of an edited body)"

sql "UPDATE hs_quest_published SET has_trade = 1 - has_trade WHERE name = '$name';"
run apply 40
need apply "repaired, no quest changed"
published_live "apply (repair of an edited flag)"
run status 30
if grep -iE 'chat: content|quest data' "$work/status.log" | grep -qi 'drift'; then bad "status: drift left after the repair"; else pass "status: no drift"; fi

# 4. boot with an invalid quest
if [ -n "${RESTART:-}" ]; then
  before_version=$(meta_version)
  bad_action
  sh -c "$RESTART"
  run boot 40
  [ "$(meta_version)" = "$before_version" ] && pass "boot: content version $before_version unchanged" || bad "boot: the content version moved"
  echo "  world's log should hold: Content boot refused: quest $name ... item $missing ..."
  # the refused boot serves the last version without $name; status checks the published row against the journal,
  # which still holds it: no drift (it used to say "1 not deleted ($name)")
  run status 30
  if grep -iE 'chat: content|quest data' "$work/status.log" | grep -qi 'drift'; then bad "boot: status shows drift after the refused boot"; else pass "boot: status shows no drift after the refused boot"; fi
  no_bad_action
else
  echo "SKIP boot: set RESTART to a command that restarts the servers"
fi

# 5. deleted
remove_draft
run apply 40
need apply "1 quest changed"
[ "$(pub deleted)" = 1 ] && [ "$(pub version)" = "$(meta_version)" ] \
  && pass "deleted: $name is a tombstone at version $(meta_version)" || bad "deleted: deleted=$(pub deleted) version=$(pub version)"
run status 30
grep -io 'compiled and checked [0-9]* quests in [0-9.]* s' "$work/status.log" | tail -1 | sed 's/^/timing: /' || true

[ "$fail" = 0 ] && echo "PASS quest_publish.sh" || echo "FAIL quest_publish.sh"
exit "$fail"
