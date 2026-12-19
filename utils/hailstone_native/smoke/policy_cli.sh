#!/bin/sh
# world policy:import / policy:export, live (docs/server/hailstone-native.md section 1 "Editing", slice N8a).
#
# Run from the server folder (where ./bin/world finds its config), with world built from this branch:
#
#     sh utils/hailstone_native/smoke/policy_cli.sh            # WORLD=./bin/world by default
#     WORLD=/path/to/world SQL='mariadb ... <content db>' sh .../policy_cli.sh
#     AUDIT_SQL='mariadb ... <logs db>'       # a client for the database holding hs_audit_log (step 4)
#
# It changes hs_client_policy and puts it back as it was (the last step imports the export it took first; with SQL
# set, the notes and updated_by of the keys it touched are not restored, the values are). Nothing is applied.
# Checks:
#   1. export (all and --client) of the current table; --client leaves out [client] min_build; FILE "-" writes the
#      same bytes to the standard output, in either flag order;
#   2. --check judges a file without writing; a file with an error ([qol] npc_level = maybe) or a parse error (a key
#      set twice) is refused and changes nothing; [client] deny is refused;
#   3. an import writes exactly the file: export after it equals the file's RenderAll form; a second import of the
#      same file changes nothing ([0] added, [0] changed, [0] removed); an unknown key imports with a warning;
#   4. (only with AUDIT_SQL set) the import writes its hs_audit_log row in its transaction (action policy.import,
#      source cli-local, target hs_client_policy, the table before and after; slice M3 moved it there from the
#      interim file); a refused import writes none;
#   5. (only with SQL set) while another session holds GET_LOCK('hs_content_publish'), the import waits 10 s, is
#      refused ("being published") and changes nothing;
#   6. importing the first export puts the table back.
set -u
WORLD=${WORLD:-./bin/world}
SQL=${SQL:-}
AUDIT_SQL=${AUDIT_SQL:-}
TMP=$(mktemp -d)
LOCKER=
cleanup() { [ -n "$LOCKER" ] && kill "$LOCKER" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT
FAILS=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; FAILS=$((FAILS + 1)); }
run() { "$WORLD" "$@" >"$TMP/log" 2>&1; }

# 1. exports
run policy:export "$TMP/base.cfg" || { cat "$TMP/log"; echo "FAIL baseline export"; exit 1; }
pass "export"
run policy:export "$TMP/base_client.cfg" --client || fail "export --client"
if grep -q '^min_build' "$TMP/base_client.cfg"; then fail "--client leaves out min_build"; else pass "--client leaves out min_build"; fi
"$WORLD" policy:export - >"$TMP/stdout.cfg" 2>"$TMP/stderr" || fail "export -"
if cmp -s "$TMP/base.cfg" "$TMP/stdout.cfg"; then pass "export - writes the file to stdout"; else diff "$TMP/base.cfg" "$TMP/stdout.cfg"; fail "export - writes the file to stdout"; fi
"$WORLD" policy:export - --client >"$TMP/stdout_client.cfg" 2>"$TMP/stderr" || fail "export - --client"
"$WORLD" policy:export --client - >"$TMP/stdout_client2.cfg" 2>"$TMP/stderr" || fail "export --client -"
if cmp -s "$TMP/base_client.cfg" "$TMP/stdout_client.cfg" && cmp -s "$TMP/base_client.cfg" "$TMP/stdout_client2.cfg"; then
	pass "export - --client / --client - write the client form to stdout"
else fail "export - --client / --client - write the client form to stdout"; fi
audit_lines() {
	[ -n "$AUDIT_SQL" ] || { echo 0; return; }
	echo "SELECT COUNT(*) FROM hs_audit_log WHERE action = 'policy.import'" | sh -c "$AUDIT_SQL --skip-column-names" 2>/dev/null || echo 0
}
AUDIT_START=$(audit_lines)

# 2. refused files change nothing
cat >"$TMP/test.cfg" <<'CFG'
; a policy:import test file
[QOL]
npc_level = off   ; comment
NPC_Class=off
[map]
vanilla = on
[client]
min_build = 0.1.0
[smoke_script]
greeting = hello there
CFG
cat >"$TMP/expected_all.cfg" <<'CFG'
[client]
min_build = 0.1.0

[map]
vanilla = on

[qol]
npc_class = off
npc_level = off

[smoke_script]
greeting = hello there
CFG
if run policy:import "$TMP/test.cfg" --check && grep -q 'is a valid policy' "$TMP/log"; then pass "--check accepts a valid file"; else cat "$TMP/log"; fail "--check accepts a valid file"; fi
sed 's/npc_level = off   ; comment/npc_level = maybe/' "$TMP/test.cfg" >"$TMP/bad.cfg"
if run policy:import "$TMP/bad.cfg"; then fail "bad value refused"; else pass "bad value refused: $(grep -o 'qol.npc_level: .*' "$TMP/log" | head -n 1)"; fi
printf '[map]\nvanilla = on\nvanilla = off\n' >"$TMP/dup.cfg"
if run policy:import "$TMP/dup.cfg"; then fail "key set twice refused"; else pass "key set twice refused"; fi
printf '[client]\ndeny = on\n' >"$TMP/deny.cfg"
if run policy:import "$TMP/deny.cfg"; then fail "[client] deny refused"; else pass "[client] deny refused"; fi
run policy:export "$TMP/after_refused.cfg" || fail "export after refusals"
if [ "$(audit_lines)" -eq "$AUDIT_START" ]; then pass "refused imports wrote no audit record"; else fail "refused imports wrote no audit record"; fi
if cmp -s "$TMP/base.cfg" "$TMP/after_refused.cfg"; then pass "refused imports and --check changed nothing"; else fail "refused imports and --check changed nothing"; fi

# 3. an import, then the same again
if run policy:import "$TMP/test.cfg"; then pass "import"; else cat "$TMP/log"; fail "import"; fi
if [ -n "$AUDIT_SQL" ]; then
	echo "SELECT CONCAT_WS(' ', source, target_type, result, \`after\`) FROM hs_audit_log WHERE action = 'policy.import' ORDER BY id DESC LIMIT 1" |
		sh -c "$AUDIT_SQL --skip-column-names" >"$TMP/audit" 2>/dev/null || : >"$TMP/audit"
else
	: >"$TMP/audit"
fi
run policy:export "$TMP/out.cfg" || fail "export after import"
if cmp -s "$TMP/expected_all.cfg" "$TMP/out.cfg"; then pass "table holds exactly the file"; else diff "$TMP/expected_all.cfg" "$TMP/out.cfg"; fail "table holds exactly the file"; fi
run policy:import "$TMP/test.cfg" || fail "second import"
if grep -q '\[0\] added, \[0\] changed, \[0\] removed' "$TMP/log"; then pass "second import changes nothing"; else cat "$TMP/log"; fail "second import changes nothing"; fi
printf '[qol]\nnpc_lvl = off\n' >"$TMP/unknown.cfg"
if run policy:import "$TMP/unknown.cfg" && grep -q 'qol.npc_lvl' "$TMP/log"; then pass "unknown key imported with a warning"; else cat "$TMP/log"; fail "unknown key imported with a warning"; fi

# 4. the audit row
if [ -z "$AUDIT_SQL" ]; then
	echo "SKIP the hs_audit_log row of the import (set AUDIT_SQL to check it)"
elif grep -q '^cli-local hs_client_policy ok \[{"section":"client","name":"min_build","value":"0.1.0"}' "$TMP/audit"; then
	pass "audit row in hs_audit_log: $(cut -c1-200 "$TMP/audit")"
else
	cat "$TMP/audit"; fail "audit row in hs_audit_log"
fi

# 5. the publish lock
if [ -z "$SQL" ]; then
	echo "SKIP import refused while hs_content_publish is held (set SQL to run it)"
else
	run policy:export "$TMP/before_lock.cfg" || fail "export before the lock"
	# held 14 s: the import starts 2 s in and gives up after 10 s. The session ends by itself (killing the subshell
	# would leave the client holding the lock).
	(echo "SELECT GET_LOCK('hs_content_publish', 0); SELECT SLEEP(14);" | sh -c "$SQL" >/dev/null 2>&1) &
	LOCKER=$!
	sleep 2
	start=$(date +%s)
	if run policy:import "$TMP/test.cfg"; then fail "import refused while the lock is held"; else
		pass "import refused while the lock is held after $(( $(date +%s) - start )) s: $(grep -o 'being published.*' "$TMP/log" | head -n 1)"
	fi
	wait "$LOCKER" 2>/dev/null; LOCKER=
	run policy:export "$TMP/after_lock.cfg" || fail "export after the lock"
	if cmp -s "$TMP/before_lock.cfg" "$TMP/after_lock.cfg"; then pass "refused import changed nothing"; else fail "refused import changed nothing"; fi
fi

# 6. back to the start
run policy:import "$TMP/base.cfg" || { cat "$TMP/log"; fail "restore import"; }
run policy:export "$TMP/end.cfg" || fail "restore export"
if cmp -s "$TMP/base.cfg" "$TMP/end.cfg"; then pass "restored"; else diff "$TMP/base.cfg" "$TMP/end.cfg"; fail "restored"; fi

if [ "$FAILS" -eq 0 ]; then echo "policy_cli: all passed"; else echo "policy_cli: $FAILS failed"; exit 1; fi
