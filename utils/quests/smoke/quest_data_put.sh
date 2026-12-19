#!/bin/sh
# world quest-data:put / quest-data:delete, live (docs/server/quest-data.md section 9, slice Q9): the editor
# contract's CLI on the content database.
#
# Run from the server folder (where ./bin/world finds its config), with world built from this branch:
#
#     sh utils/quests/smoke/quest_data_put.sh                 # WORLD=./bin/world by default
#     WORLD=/path/to/world SQL='mariadb ... <content db>' AUDIT_SQL='mariadb ... <logs db>' sh .../quest_data_put.sh
#     Q9_IMPORT=1 ... sh .../quest_data_put.sh                # also step 10: ONLY on a quiet test server (see there)
#
# SQL runs SQL on its stdin against the content database, AUDIT_SQL against the database holding hs_audit_log (the
# logs database; the content one on a server that is not split). Steps that need them are skipped without. Step 7
# adds triggers (hs_smoke_q9_action on hs_quest_action, hs_smoke_q9_audit on hs_audit_log), which needs the TRIGGER
# privilege (and SUPER, or log_bin_trust_function_creators, with binary logging on); they are dropped again.
#
# It writes the draft hs_probe/Q9_Put and removes it again (nothing is applied: drafts are not live). Checks:
#   1. put of a new quest (--base=new, a document not in canonical layout) is written and prints its base_hash;
#   2. round trip: get prints the same base_hash and the canonical JSON, check passes, and putting the JSON get
#      printed back on that hash is "unchanged" (FILE - reads the standard input);
#   3. a stale base_hash is refused (exit 3) and changes nothing; so is --base=new for a quest that exists, and a
#      document that is no quest (exit 1); a usage error is exit 2;
#   4. an update on the current hash is written; get prints the new hash;
#   5. (AUDIT_SQL) one quest_data.put row per written put (none for refused or unchanged ones), source cli-local,
#      target hs_quest, with the canonical JSON before and after (their SHA-256 are the two base_hashes);
#   6. (SQL) while another session holds GET_LOCK('hs_content_publish'), put waits 10 s and is refused, nothing
#      written;
#   7. (SQL and AUDIT_SQL) the same transaction: a draft write the database refuses writes no audit row, and an
#      audit row the database refuses leaves the draft as it was;
#   8. delete: a stale hash is refused (exit 3); on the current hash the draft is removed (get fails) and a
#      quest_data.delete row holds the JSON before and NULL after;
#   9. (SQL) a broken draft (its rows make no document: an action's args set to a JSON array): get fails and
#      prints the broken draft's base_hash; put on that hash repairs it (its audit row's before is the
#      {"broken": ...} document); broken again, delete on that hash removes it;
#  10. (AUDIT_SQL and Q9_IMPORT=1) quests:import writes one quest_data.import row per quest it adds or removes: a
#      folder with a new quest file, then the first export again. quests:import makes the WHOLE content database's
#      scripts and drafts match the folder, so a script or draft someone else changes while this step runs would
#      be reverted: run it only on a quiet test server. It re-exports before each import and stops (keeping its
#      folders) when the database changed since its own last write, which narrows that window to a moment.
set -u
WORLD=${WORLD:-./bin/world}
SQL=${SQL:-}
AUDIT_SQL=${AUDIT_SQL:-}
NAME=hs_probe/Q9_Put
Q9_IMPORT=${Q9_IMPORT:-}
TMP=$(mktemp -d)
KEEP_TMP=
LOCKER=
drop_triggers() {
	[ -n "$SQL" ] && echo 'DROP TRIGGER IF EXISTS hs_smoke_q9_action;' | sh -c "$SQL" >/dev/null 2>&1
	[ -n "$AUDIT_SQL" ] && echo 'DROP TRIGGER IF EXISTS hs_smoke_q9_audit;' | sh -c "$AUDIT_SQL" >/dev/null 2>&1
}
cleanup() {
	[ -n "$LOCKER" ] && kill "$LOCKER" 2>/dev/null
	drop_triggers
	# the probe draft, if a failure left it
	if "$WORLD" quest-data:get "$NAME" >"$TMP/left" 2>"$TMP/left.err"; then
		"$WORLD" quest-data:delete "$NAME" --base="$(sed -n '1s/^base_hash //p' "$TMP/left")" >/dev/null 2>&1 &&
			echo "clean-up: draft $NAME removed"
	else
		# a broken probe (step 9) is removed on the hash get printed for it
		hb=$(sed -n 's/.*make no document.*base_hash \([0-9a-f]\{64\}\):.*/\1/p' "$TMP/left.err" | head -n 1)
		[ -n "$hb" ] && "$WORLD" quest-data:delete "$NAME" --base="$hb" >/dev/null 2>&1 &&
			echo "clean-up: broken draft $NAME removed"
	fi
	if [ -n "$KEEP_TMP" ]; then echo "kept $TMP for the operator"; else rm -rf "$TMP"; fi
}
trap cleanup EXIT
FAILS=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; FAILS=$((FAILS + 1)); }
run() { "$WORLD" "$@" >"$TMP/log" 2>&1; }
hash_of_get() { "$WORLD" quest-data:get "$NAME" 2>/dev/null | sed -n '1s/^base_hash //p'; }
printed_hash() { sed -n 's/^base_hash //p' "$TMP/log" | head -n 1; }
audit_count() {
	[ -n "$AUDIT_SQL" ] || { echo 0; return; }
	echo "SELECT COUNT(*) FROM hs_audit_log WHERE target_type = 'hs_quest' AND target_key = '$1' AND action = '$2'" |
		sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null || echo 0
}

if "$WORLD" quest-data:get "$NAME" >/dev/null 2>&1; then
	echo "FAIL draft $NAME exists (an earlier run?): remove it with quest-data:delete first"
	trap - EXIT
	rm -rf "$TMP"
	exit 1
fi
PUTS0=$(audit_count "$NAME" quest_data.put)
DELS0=$(audit_count "$NAME" quest_data.delete)

# not canonical: one line per rule, keys out of order, an unsorted hand-in
cat >"$TMP/v1.json" <<'EOF'
{"name": "hs_probe/Q9_Put", "format": 1, "title": "Q9 put probe",
 "say": [{"keywords": [{"text": "hail"}], "actions": [{"text": "Hail, {name}. Q9 version one.", "kind": "say", "form": "say"}]}],
 "trade": [{"items": [{"item": 13915, "count": 2}, {"item": 1001}], "actions": [{"amount": 100, "kind": "exp"}]}]}
EOF
sed 's/Q9 version one/Q9 version two/' "$TMP/v1.json" >"$TMP/v2.json"

# 1. a new quest
if run quest-data:put "$TMP/v1.json" --base=new && grep -q '^written quest hs_probe/Q9_Put added' "$TMP/log"; then
	H1=$(printed_hash); pass "put of a new quest: base_hash $H1"
else
	cat "$TMP/log"; fail "put of a new quest"; exit 1
fi

# 2. round trip: get, check, put back unchanged
"$WORLD" quest-data:get "$NAME" >"$TMP/get1" 2>"$TMP/err" || { cat "$TMP/err"; fail "get"; }
if [ "$(sed -n '1s/^base_hash //p' "$TMP/get1")" = "$H1" ]; then pass "get prints the hash put printed"; else head -n 1 "$TMP/get1"; fail "get prints the hash put printed"; fi
tail -n +2 "$TMP/get1" >"$TMP/canonical1.json"
if [ "$(sha256sum <"$TMP/canonical1.json" | cut -d' ' -f1)" = "$H1" ]; then pass "base_hash is the SHA-256 of the JSON get prints"; else fail "base_hash is the SHA-256 of the JSON get prints"; fi
if grep -q '^		{$' "$TMP/canonical1.json" && grep -q '"items": \[{"item": 1001, "count": 1}, {"item": 13915, "count": 2}\]' "$TMP/canonical1.json"; then
	pass "stored in canonical form"
else cat "$TMP/canonical1.json"; fail "stored in canonical form"; fi
if run quest-data:check "$NAME"; then pass "check passes: $(tail -n 1 "$TMP/log")"; else cat "$TMP/log"; fail "check"; fi
if "$WORLD" quest-data:put - --base="$H1" <"$TMP/canonical1.json" >"$TMP/log" 2>&1 && grep -q '^unchanged ' "$TMP/log"; then
	pass "the JSON get printed puts back unchanged (FILE -)"
else cat "$TMP/log"; fail "the JSON get printed puts back unchanged (FILE -)"; fi

# 3. refusals
STALE=$(printf 'not the quest' | sha256sum | cut -d' ' -f1)
run quest-data:put "$TMP/v2.json" --base="$STALE"; rc=$?
if [ $rc = 3 ] && grep -q 'changed since it was read' "$TMP/log" && [ "$(hash_of_get)" = "$H1" ]; then
	pass "a stale base_hash is refused (exit 3), nothing written"
else cat "$TMP/log"; fail "a stale base_hash is refused (exit $rc)"; fi
run quest-data:put "$TMP/v2.json" --base=new; rc=$?
if [ $rc = 3 ] && grep -q 'already exists' "$TMP/log" && [ "$(hash_of_get)" = "$H1" ]; then
	pass "--base=new for a quest that exists is refused (exit 3)"
else cat "$TMP/log"; fail "--base=new for a quest that exists (exit $rc)"; fi
printf '{"format": 1, "name": "hs_probe/Q9_Put", "say": [{"bogus": 1}]}' >"$TMP/bad.json"
run quest-data:put "$TMP/bad.json" --base="$H1"; rc=$?
if [ $rc = 1 ] && grep -q '^invalid' "$TMP/log" && [ "$(hash_of_get)" = "$H1" ]; then
	pass "a document that is no quest is refused (exit 1)"
else cat "$TMP/log"; fail "a bad document (exit $rc)"; fi
run quest-data:put "$TMP/v2.json"; rc=$?
if [ $rc = 2 ]; then pass "put without --base is a usage error (exit 2)"; else cat "$TMP/log"; fail "put without --base (exit $rc)"; fi

# 4. an update on the current hash
if run quest-data:put "$TMP/v2.json" --base="$H1" && grep -q '^written quest hs_probe/Q9_Put updated' "$TMP/log"; then
	H2=$(printed_hash)
	if [ "$(hash_of_get)" = "$H2" ] && [ "$H2" != "$H1" ]; then pass "update on the current hash: $H2"; else fail "update: get after"; fi
else cat "$TMP/log"; fail "update on the current hash"; H2=$(hash_of_get); fi

# 5. the audit rows
if [ -z "$AUDIT_SQL" ]; then
	echo "SKIP the quest_data.put rows (set AUDIT_SQL)"
else
	puts=$(audit_count "$NAME" quest_data.put)
	if [ $((puts - PUTS0)) = 2 ]; then pass "two quest_data.put rows (refused and unchanged puts wrote none)"; else fail "quest_data.put rows: $((puts - PUTS0)), not 2"; fi
	row=$(echo "SELECT CONCAT_WS(' ', source, result, IFNULL(SHA2(\`before\`, 256), 'NULL'), SHA2(\`after\`, 256)) FROM hs_audit_log
		WHERE target_type = 'hs_quest' AND target_key = '$NAME' AND action = 'quest_data.put' ORDER BY id DESC LIMIT 2" |
		sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null | tr '\n' '|')
	if [ "$row" = "cli-local ok $H1 $H2|cli-local ok NULL $H1|" ]; then
		pass "audit rows hold the canonical JSON before and after"
	else echo "$row"; fail "audit rows hold the canonical JSON before and after"; fi
fi

# 6. the publish lock
if [ -z "$SQL" ]; then
	echo "SKIP put refused while hs_content_publish is held (set SQL)"
else
	echo "SELECT GET_LOCK('hs_content_publish', 0), SLEEP(14);" | sh -c "$SQL" >/dev/null 2>&1 &
	LOCKER=$!
	sleep 2
	start=$(date +%s)
	run quest-data:put "$TMP/v1.json" --base="$H2"; rc=$?
	took=$(($(date +%s) - start))
	kill "$LOCKER" 2>/dev/null; wait "$LOCKER" 2>/dev/null; LOCKER=
	if [ $rc = 1 ] && grep -q 'being published' "$TMP/log" && [ $took -ge 9 ] && [ "$(hash_of_get)" = "$H2" ]; then
		pass "lock held: refused after ${took} s, nothing written"
	else cat "$TMP/log"; fail "lock held (exit $rc after ${took} s)"; fi
	sleep 4 # the holder's SLEEP ends and its session lets the lock go
fi

# 7. one transaction for the draft and its audit row
if [ -z "$SQL" ] || [ -z "$AUDIT_SQL" ]; then
	echo "SKIP the failure cases of the transaction (set SQL and AUDIT_SQL)"
else
	sed 's/Q9 version two/Q9 smoke fail/' "$TMP/v2.json" >"$TMP/v3.json"
	puts=$(audit_count "$NAME" quest_data.put)
	sh -c "$SQL" >/dev/null 2>&1 <<'EOF'
DROP TRIGGER IF EXISTS hs_smoke_q9_action;
DELIMITER //
CREATE TRIGGER hs_smoke_q9_action BEFORE INSERT ON hs_quest_action FOR EACH ROW
BEGIN
	IF NEW.args LIKE '%Q9 smoke fail%' THEN
		SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'quest_data_put.sh: forced failure';
	END IF;
END//
DELIMITER ;
EOF
	run quest-data:put "$TMP/v3.json" --base="$H2"; rc=$?
	echo 'DROP TRIGGER IF EXISTS hs_smoke_q9_action;' | sh -c "$SQL" >/dev/null 2>&1
	if [ $rc = 1 ] && [ "$(hash_of_get)" = "$H2" ] && [ "$(audit_count "$NAME" quest_data.put)" = "$puts" ]; then
		pass "a refused draft write: no draft change, no audit row"
	else cat "$TMP/log"; fail "a refused draft write (exit $rc)"; fi
	sh -c "$AUDIT_SQL" >/dev/null 2>&1 <<EOF
DROP TRIGGER IF EXISTS hs_smoke_q9_audit;
DELIMITER //
CREATE TRIGGER hs_smoke_q9_audit BEFORE INSERT ON hs_audit_log FOR EACH ROW
BEGIN
	IF NEW.target_key = '$NAME' THEN
		SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'quest_data_put.sh: forced failure';
	END IF;
END//
DELIMITER ;
EOF
	run quest-data:put "$TMP/v1.json" --base="$H2"; rc=$?
	echo 'DROP TRIGGER IF EXISTS hs_smoke_q9_audit;' | sh -c "$AUDIT_SQL" >/dev/null 2>&1
	if [ $rc = 1 ] && grep -q 'audit row could not be written' "$TMP/log" && [ "$(hash_of_get)" = "$H2" ]; then
		pass "a refused audit row: the draft is as it was"
	else cat "$TMP/log"; fail "a refused audit row (exit $rc)"; fi
fi

# 8. delete
run quest-data:delete "$NAME" --base="$H1"; rc=$?
if [ $rc = 3 ] && [ "$(hash_of_get)" = "$H2" ]; then pass "delete on a stale hash is refused (exit 3)"; else cat "$TMP/log"; fail "delete on a stale hash (exit $rc)"; fi
if run quest-data:delete "$NAME" --base="$H2" && grep -q '^written quest hs_probe/Q9_Put removed' "$TMP/log" &&
	! "$WORLD" quest-data:get "$NAME" >/dev/null 2>&1; then
	pass "delete on the current hash removes the draft"
else cat "$TMP/log"; fail "delete on the current hash"; fi
if [ -n "$AUDIT_SQL" ]; then
	row=$(echo "SELECT CONCAT_WS(' ', SHA2(\`before\`, 256), IFNULL(\`after\`, 'NULL')) FROM hs_audit_log
		WHERE target_type = 'hs_quest' AND target_key = '$NAME' AND action = 'quest_data.delete' ORDER BY id DESC LIMIT 1" |
		sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null)
	if [ "$(audit_count "$NAME" quest_data.delete)" = $((DELS0 + 1)) ] && [ "$row" = "$H2 NULL" ]; then
		pass "one quest_data.delete row, JSON before, NULL after"
	else echo "$row"; fail "the quest_data.delete row"; fi
fi

# 9. a broken draft can still be replaced and removed through the editor contract
if [ -z "$SQL" ]; then
	echo "SKIP the broken draft (set SQL)"
else
	break_draft() {
		echo "UPDATE hs_quest_action a JOIN hs_quest_rule r ON r.id = a.rule_id JOIN hs_quest q ON q.id = r.quest_id
			SET a.args = '[]' WHERE q.name = '$NAME' AND r.event = 'say';" | sh -c "$SQL" >/dev/null 2>&1
	}
	broken_hash() { "$WORLD" quest-data:get "$NAME" 2>&1 >/dev/null | sed -n 's/.*make no document.*base_hash \([0-9a-f]\{64\}\):.*/\1/p' | head -n 1; }
	# step 8 removed the probe: put it back as step 4 left it
	run quest-data:put "$TMP/v2.json" --base=new || { cat "$TMP/log"; fail "put the probe back for the broken draft"; }
	puts=$(audit_count "$NAME" quest_data.put)
	break_draft
	HB=$(broken_hash)
	if [ "$(hash_of_get)" = "" ] && [ -n "$HB" ] && ! "$WORLD" quest-data:get "$NAME" >/dev/null 2>&1; then
		pass "a broken draft: get fails and prints its base_hash $HB"
		run quest-data:put "$TMP/v2.json" --base="$H2"; rc=$?
		if [ $rc = 3 ]; then pass "put on the hash before it broke is refused (exit 3)"; else cat "$TMP/log"; fail "put on the old hash (exit $rc)"; fi
		if run quest-data:put "$TMP/v2.json" --base="$HB" && grep -q '^written quest hs_probe/Q9_Put updated' "$TMP/log" &&
			[ "$(hash_of_get)" = "$H2" ]; then
			pass "put on the broken draft's hash repairs it"
		else cat "$TMP/log"; fail "put on the broken draft's hash"; fi
		if [ -n "$AUDIT_SQL" ]; then
			row=$(echo "SELECT LEFT(\`before\`, 11) FROM hs_audit_log WHERE target_type = 'hs_quest' AND target_key = '$NAME'
				AND action = 'quest_data.put' ORDER BY id DESC LIMIT 1" | sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null)
			if [ "$(audit_count "$NAME" quest_data.put)" = $((puts + 1)) ] && [ "$row" = '{"broken":"' ]; then
				pass "its audit row holds the broken document before"
			else echo "$row"; fail "the repair's audit row"; fi
		fi
		break_draft
		HB=$(broken_hash)
		if [ -n "$HB" ] && run quest-data:delete "$NAME" --base="$HB" && grep -q 'removed' "$TMP/log" &&
			! "$WORLD" quest-data:get "$NAME" >/dev/null 2>&1; then
			pass "delete on the broken draft's hash removes it"
		else cat "$TMP/log"; fail "delete of a broken draft"; fi
	else
		"$WORLD" quest-data:get "$NAME"; fail "a broken draft: get should fail with its base_hash"
	fi
fi

# 10. quests:import audits the quests it adds and removes (Q9_IMPORT=1, a quiet test server only)
if [ -z "$AUDIT_SQL" ] || [ -z "$Q9_IMPORT" ]; then
	echo "SKIP the quest_data.import rows (set AUDIT_SQL and Q9_IMPORT=1; it re-imports the whole quests content: a quiet test server only)"
else
	# the probe must not be in the first export (the import of the second folder adds it): a failed step 9 may
	# have left it
	"$WORLD" quest-data:get "$NAME" >"$TMP/left" 2>/dev/null &&
		"$WORLD" quest-data:delete "$NAME" --base="$(sed -n '1s/^base_hash //p' "$TMP/left")" >/dev/null 2>&1
	IMPORTS0=$(audit_count "{\"name\":\"$NAME\"}" quest_data.import)
	# the database still holds what DIR holds (nobody wrote since): else stop, before an import reverts their work
	same_as() {
		rm -rf "$TMP/now"
		"$WORLD" quests:export "$TMP/now" >/dev/null 2>&1 && diff -r -x .git "$1" "$TMP/now" >/dev/null 2>&1
	}
	if run quests:export "$TMP/base"; then
		cp -a "$TMP/base" "$TMP/work"
		mkdir -p "$TMP/work/quest_data/hs_probe"
		cp "$TMP/canonical1.json" "$TMP/work/quest_data/hs_probe/Q9_Put.json"
		if ! same_as "$TMP/base"; then
			KEEP_TMP=1; fail "the content changed during the export: step 10 stopped, nothing imported"
		elif ! run quests:import "$TMP/work"; then
			cat "$TMP/log"; fail "import with the probe quest"
		elif ! same_as "$TMP/work"; then
			KEEP_TMP=1
			fail "the content changed after the probe's import: NOT restored ($TMP/base is the export before it; import it by hand once you have checked)"
		else
			run quests:import "$TMP/base" || { cat "$TMP/log"; KEEP_TMP=1; fail "import of the first export"; }
		fi
		rows=$(echo "SELECT CONCAT_WS(' ', source, IFNULL(SHA2(\`before\`, 256), 'NULL'), IFNULL(SHA2(\`after\`, 256), 'NULL'))
			FROM hs_audit_log WHERE target_type = 'hs_quest' AND target_key = '{\"name\":\"$NAME\"}' AND action = 'quest_data.import'
			ORDER BY id DESC LIMIT 2" | sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null | tr '\n' '|')
		if [ "$(audit_count "{\"name\":\"$NAME\"}" quest_data.import)" = $((IMPORTS0 + 2)) ] && [ "$rows" = "cli-local $H1 NULL|cli-local NULL $H1|" ]; then
			pass "quests:import wrote a quest_data.import row for the added and the removed quest"
		else echo "$rows"; fail "quest_data.import rows"; fi
	else
		cat "$TMP/log"; fail "export for the import check"
	fi
fi

if [ $FAILS = 0 ]; then echo "ALL PASS"; else echo "$FAILS FAILED"; fi
[ $FAILS = 0 ]
