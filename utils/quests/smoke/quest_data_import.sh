#!/bin/sh
# Quest data drafts in quests:export / quests:import, live (docs/server/quest-data.md, slice 1).
#
# Run from the server folder (where ./bin/world finds its config), with world built from this branch:
#
#     sh utils/quests/smoke/quest_data_import.sh            # WORLD=./bin/world by default
#     WORLD=/path/to/world sh .../quest_data_import.sh
#
# It changes the content database's quest_scripts and draft tables and puts them back as they were (the last
# step imports the export it took first). Checks:
#   1. a hand-written quest_data/ file imports, and exports in canonical form;
#   2. export -> import -> export is byte-identical, and the second import changes nothing;
#   3. an edit of the draft (changed text, a dropped keyword, rules added and reordered, other hand-ins) with a
#      changed script goes through WriteDraft's update path and exports as the edited canonical form;
#   4. a folder with one bad quest data file (and a changed script) is refused and changes nothing, scripts
#      included; so is a file whose name is not its path;
#   5. (only with SQL set) a draft whose insert the database refuses inside the transaction, after the scripts and
#      another draft were written, fails the import, and the rollback leaves everything as it was;
#   6. importing the first export removes the probe drafts and leaves the database as it was.
#
# SQL, when set, is a command that runs the SQL on its stdin against the content database, for example
#     SQL='mariadb -h <host> -u <user> -p<password> <content db>'
# It needs the TRIGGER privilege (and SUPER, or log_bin_trust_function_creators, when binary logging is on): step 5
# adds a trigger hs_smoke_fail on hs_quest_action for the test and drops it again. Without SQL, step 5 is skipped.
set -u
WORLD=${WORLD:-./bin/world}
SQL=${SQL:-}
TMP=$(mktemp -d)
drop_trigger() { [ -n "$SQL" ] && echo 'DROP TRIGGER IF EXISTS hs_smoke_fail;' | sh -c "$SQL" >/dev/null 2>&1; }
trap 'drop_trigger; rm -rf "$TMP"' EXIT
FAILS=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; FAILS=$((FAILS + 1)); }
run() { "$WORLD" "$@" >"$TMP/log" 2>&1; }

run quests:export "$TMP/base" || { cat "$TMP/log"; echo "FAIL baseline export"; exit 1; }

# 1. a hand-written draft (keys out of order, one line, unsorted items)
cp -a "$TMP/base" "$TMP/work"
mkdir -p "$TMP/work/quest_data/hs_probe"
cat >"$TMP/work/quest_data/hs_probe/Data_Probe.json" <<'EOF'
{"name": "hs_probe/Data_Probe", "format": 1, "return_items": "always",
 "trade": [{"items": [{"item": 13915, "count": 4}, {"item": 1001}], "actions": [{"amount": 500, "kind": "exp"}]}],
 "say": [{"keywords": [{"text": "hail"}], "actions": [{"text": "Hail, {name}! \"quoted\"", "kind": "say", "form": "say"}]}]}
EOF
cat >"$TMP/expected.json" <<'EOF'
{
	"format": 1,
	"name": "hs_probe/Data_Probe",
	"title": "",
	"return_items": "always",
	"enabled": true,
	"notes": "",
	"say": [
		{
			"keywords": [{"match": "contains", "text": "hail"}],
			"stop": true,
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Hail, {name}! \"quoted\""}
			]
		}
	],
	"trade": [
		{
			"items": [{"item": 1001, "count": 1}, {"item": 13915, "count": 4}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "before",
			"conditions": [],
			"actions": [
				{"kind": "exp", "amount": 500}
			]
		}
	]
}
EOF
if run quests:import "$TMP/work"; then pass "import with a quest data file"; else cat "$TMP/log"; fail "import with a quest data file"; fi
run quests:export "$TMP/out1" || fail "export 1"
if cmp -s "$TMP/expected.json" "$TMP/out1/quest_data/hs_probe/Data_Probe.json"; then
	pass "draft exported in canonical form"
else
	diff "$TMP/expected.json" "$TMP/out1/quest_data/hs_probe/Data_Probe.json"
	fail "draft exported in canonical form"
fi
if diff -r -x quest_data "$TMP/base" "$TMP/out1" >/dev/null; then pass "scripts unchanged by the data import"; else fail "scripts unchanged by the data import"; fi

# 2. export -> import -> export
run quests:import "$TMP/out1" || fail "import 2"
if [ "$(grep -c '\[0\] added, \[0\] changed, \[0\] removed' "$TMP/log")" -ge 2 ]; then
	pass "re-import changes nothing"
else
	cat "$TMP/log"
	fail "re-import changes nothing"
fi
run quests:export "$TMP/out2" || fail "export 2"
if diff -r "$TMP/out1" "$TMP/out2" >/dev/null; then pass "export, import, export is byte-identical"; else fail "export, import, export is byte-identical"; fi

# 3. an edit: WriteDraft's update path (new rule ids, old child rows gone), with a changed script
cp -a "$TMP/out1" "$TMP/edit"
SCRIPT=$(cd "$TMP/edit" && find . -name '*.lua' -not -path './quest_data/*' | head -n 1)
echo "-- edited by quest_data_import.sh" >>"$TMP/edit/$SCRIPT"
cat >"$TMP/edit/quest_data/hs_probe/Data_Probe.json" <<'EOF'
{"name": "hs_probe/Data_Probe", "format": 1, "title": "Probe", "notes": "edited",
 "say": [
  {"keywords": [{"text": "quest"}, {"match": "regex", "text": "^task"}], "stop": false, "note": "second",
   "actions": [{"kind": "say", "text": "A task."}]},
  {"actions": [{"form": "say", "kind": "say", "text": "Hail again, {name}!"}]}],
 "trade": [
  {"items": [{"item": 13915, "count": 2}], "money": {"gold": 3}, "conditions_when": "after",
   "conditions": [{"level": 5, "kind": "level", "op": ">="}],
   "actions": [{"kind": "exp", "amount": 250}, {"kind": "say", "text": "Thanks"}]},
  {"items": [{"item": 1001}], "stop": false}]}
EOF
cat >"$TMP/edited.json" <<'EOF'
{
	"format": 1,
	"name": "hs_probe/Data_Probe",
	"title": "Probe",
	"return_items": "rule",
	"enabled": true,
	"notes": "edited",
	"say": [
		{
			"keywords": [{"match": "contains", "text": "quest"}, {"match": "regex", "text": "^task"}],
			"stop": false,
			"note": "second",
			"conditions": [],
			"actions": [
				{"kind": "say", "text": "A task."}
			]
		},
		{
			"keywords": [],
			"stop": true,
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Hail again, {name}!"}
			]
		}
	],
	"trade": [
		{
			"items": [{"item": 13915, "count": 2}],
			"money": {"platinum": 0, "gold": 3, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "after",
			"conditions": [
				{"kind": "level", "op": ">=", "level": 5}
			],
			"actions": [
				{"kind": "exp", "amount": 250},
				{"kind": "say", "text": "Thanks"}
			]
		},
		{
			"items": [{"item": 1001, "count": 1}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": false,
			"conditions_when": "before",
			"conditions": [],
			"actions": []
		}
	]
}
EOF
if run quests:import "$TMP/edit"; then pass "import of an edited draft"; else cat "$TMP/log"; fail "import of an edited draft"; fi
run quests:export "$TMP/out_edit" || fail "export after the edit"
if cmp -s "$TMP/edited.json" "$TMP/out_edit/quest_data/hs_probe/Data_Probe.json"; then
	pass "edited draft exported in canonical form"
else
	diff "$TMP/edited.json" "$TMP/out_edit/quest_data/hs_probe/Data_Probe.json"
	fail "edited draft exported in canonical form"
fi
if cmp -s "$TMP/edit/$SCRIPT" "$TMP/out_edit/$SCRIPT"; then pass "edited script written"; else fail "edited script written"; fi
# back to out1 through the update path again: rules removed, keywords back
run quests:import "$TMP/out1" || fail "import 3"
run quests:export "$TMP/out_back" || fail "export 3"
if diff -r "$TMP/out1" "$TMP/out_back" >/dev/null; then pass "edit undone by re-importing the earlier export"; else fail "edit undone by re-importing the earlier export"; fi

# 4. refused imports change nothing
cp -a "$TMP/out1" "$TMP/bad"
SCRIPT=$(cd "$TMP/bad" && find . -name '*.lua' -not -path './quest_data/*' | head -n 1)
echo "-- changed by quest_data_import.sh" >>"$TMP/bad/$SCRIPT"
echo '{"format": 1, "name": "hs_probe/Bad", "trade": [{"items": [{"item": 5}, {"item": 5}]}]}' >"$TMP/bad/quest_data/hs_probe/Bad.json"
if run quests:import "$TMP/bad"; then fail "bad document refused"; else pass "bad document refused: $(grep -o 'item 5 is listed twice' "$TMP/log" | head -n 1)"; fi
rm "$TMP/bad/quest_data/hs_probe/Bad.json"
echo '{"format": 1, "name": "hs_probe/Other"}' >"$TMP/bad/quest_data/hs_probe/Wrong.json"
if run quests:import "$TMP/bad"; then fail "name not its path refused"; else pass "name not its path refused"; fi
run quests:export "$TMP/out3" || fail "export 3"
if diff -r "$TMP/out1" "$TMP/out3" >/dev/null; then pass "refused imports changed nothing (scripts included)"; else fail "refused imports changed nothing (scripts included)"; fi

# 5. a failure inside the transaction, after scripts and one draft were written, rolls everything back
if [ -z "$SQL" ]; then
	echo "SKIP failure inside the transaction rolls back (set SQL to run it)"
else
	if ! sh -c "$SQL" >"$TMP/sql.log" 2>&1 <<'EOF'
DROP TRIGGER IF EXISTS hs_smoke_fail;
DELIMITER //
CREATE TRIGGER hs_smoke_fail BEFORE INSERT ON hs_quest_action FOR EACH ROW
BEGIN
	IF NEW.kind = 'smoke_fail' THEN
		SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'quest_data_import.sh: forced failure';
	END IF;
END//
DELIMITER ;
EOF
	then
		cat "$TMP/sql.log"
		fail "trigger hs_smoke_fail created"
	else
		# the edited probe and script are written first ("hs_probe/Data_Probe" < "hs_probe/zz_Fail"), then this fails
		cp -a "$TMP/edit" "$TMP/midfail"
		echo '{"format": 1, "name": "hs_probe/zz_Fail", "say": [{"actions": [{"kind": "smoke_fail"}]}]}' \
			>"$TMP/midfail/quest_data/hs_probe/zz_Fail.json"
		if run quests:import "$TMP/midfail"; then
			fail "import failing inside the transaction reports failure"
		else
			pass "import failing inside the transaction reports failure: $(grep -o 'forced failure' "$TMP/log" | head -n 1)"
		fi
		drop_trigger
		run quests:export "$TMP/out_midfail" || fail "export after the failed import"
		if diff -r "$TMP/out1" "$TMP/out_midfail" >/dev/null; then
			pass "failed import rolled back (scripts and drafts)"
		else
			diff -r "$TMP/out1" "$TMP/out_midfail" | head -n 20
			fail "failed import rolled back (scripts and drafts)"
		fi
	fi
fi

# 6. back to the start
run quests:import "$TMP/base" || fail "restore import"
run quests:export "$TMP/out4" || fail "restore export"
if diff -r "$TMP/base" "$TMP/out4" >/dev/null; then pass "restored: probe draft removed"; else fail "restored: probe draft removed"; fi

if [ "$FAILS" -eq 0 ]; then echo "quest_data_import: all passed"; else echo "quest_data_import: $FAILS failed"; exit 1; fi
