#!/usr/bin/env bash
# hs-control slices M7, M8 and M9 live checks at the HTTP level (docs/server/management.md slices 7 to 9): the GUI's
# files as hs-control serves them, the endpoints the Content, Policy, Change set, Admins and Quest data pages use (as the GUI
# sends them: bearer token and its Origin), and the WebSocket. The browser half is the checklist in gui.md. Run on the Docker host of
# the test server, with the M7 hs-control running in the server container (published on the host's 127.0.0.1 only)
# and the GUI installed in its web_root (gui.md, "Before you start").
#
#   utils/control/smoke/gui_http.sh
#   HSC_CONTAINER=name HSC_URL=http://127.0.0.1:3005 HSC_OWNER=probe_owner HSC_WEB_ROOT=/server/hs-control/web \
#       utils/control/smoke/gui_http.sh
#
# Needs curl, jq, sha256sum and Node 22 or newer (gui_ws.mjs uses its built-in WebSocket) on the host. HSC_OWNER is
# an owner account (auth.sh makes probe_owner); two 1 h API tokens are minted for it with `hs-control admin:token`
# and revoked by the end. Takes about 30 s (the revoke check waits for the 15 s re-check).
#
# Checks: health and the GUI agree on the build id; / answers index.html with the security headers; every file in
# the manifest is served with the manifest's hash, and manifest.json itself is not served; a path outside the
# manifest is 404, under / and under /api/v1; GET /api/v1/ws without an upgrade is
# 426; an upgrade with no ticket, a bad ticket, a foreign Origin or a foreign Host is refused (401, 401, 403, 403);
# slice M8: content/tables with the row form's column facts, a table's search, a row with its base_hash and its
# references, GET policy, GET admins (and POST admins refused to an API token), a change set's partial put, a stale
# base_hash (409), a rebase without and with base_hash (400, 200), the row in GET changesets/{id}, validate, the row
# taken out, abandon (nothing published), a foreign Origin on a put (403);
# slice M9: GET quest-data (the list), GET quest-data/schema (the kind registry's JSON Schema, with $defs), POST
# quest-data/check of a probe document out of canonical form (ok, its canonical text, base_hash = SHA-256 of it, the
# dead link warned), a refused structure (ok false, canonical null), an empty document (400); in a draft that is
# abandoned at the end: the probe quest put as an hs_quest insert and read back in GET changesets/{id}; when a stored
# quest exists, its row, its document's check giving the same base_hash, a put on a stale base_hash (409) and on its
# own (200);
# a fresh ticket upgrades (101) and the same ticket again is refused (used once); subscribe, ping and refused
# topics (gui_ws.mjs topics); a ticket taken before a logout is refused after it; revoking the socket's token closes it with 4401 within 20 s. Prints PASS/FAIL per
# check, exits 1 if any failed.
set -u
container=${HSC_CONTAINER:-hailstorm-server}
url=${HSC_URL:-http://127.0.0.1:3005}
owner=${HSC_OWNER:-probe_owner}
web_root=${HSC_WEB_ROOT:-/server/hs-control/web}
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
failed=0
hold_pid=

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }

for tool in curl jq sha256sum node; do
	command -v "$tool" >/dev/null || { echo "FAIL $tool is not installed on this host"; exit 1; }
done
node -e 'process.exit(typeof WebSocket === "function" ? 0 : 1)' ||
	{ echo "FAIL node has no built-in WebSocket (needs Node 22 or newer)"; exit 1; }

mint() { # mint NAME: prints "token id"
	docker exec "$container" /server/bin/hs-control admin:token "$owner" --expires 1h --name "$1" 2>/dev/null |
		awk '/^Token: /{t=$2} /^id /{sub(",", "", $2); i=$2} END{if (t && i) print t, i}'
}
read -r token_a id_a <<<"$(mint gui-smoke-a)"
read -r token_b id_b <<<"$(mint gui-smoke-b)"
[ -n "${token_a:-}" ] && [ -n "${token_b:-}" ] || { echo "FAIL no API token for $owner (run auth.sh first, or set HSC_OWNER)"; exit 1; }

cleanup() {
	[ -n "$hold_pid" ] && kill "$hold_pid" 2>/dev/null
	for id in "$id_a" "$id_b"; do
		curl -s -o /dev/null -X DELETE -H "Authorization: Bearer $token_b" "$url/api/v1/tokens/$id"
	done
	rm -rf "$work"
}
trap cleanup EXIT

ticket() { # a fresh WebSocket ticket for token $1
	curl -s -X POST -H "Authorization: Bearer $1" -H 'Content-Type: application/json' -d '{}' "$url/api/v1/auth/ws-ticket" |
		jq -r '.ticket // empty'
}
upgrade() { # upgrade QUERY [curl args...]: prints the status of a WebSocket upgrade of /api/v1/ws?QUERY
	local query=$1
	shift
	curl -s -o /dev/null -w '%{http_code}' --max-time 3 --http1.1 \
		-H 'Connection: Upgrade' -H 'Upgrade: websocket' -H 'Sec-WebSocket-Version: 13' \
		-H 'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==' "$@" "$url/api/v1/ws?$query"
}

# --- 1. the GUI's files ---
build=$(curl -s "$url/api/v1/health" | jq -r '.build // empty')
docker exec "$container" cat "$web_root/manifest.json" >"$work/manifest.json" 2>/dev/null ||
	fail "no manifest.json in $web_root (install the GUI: gui.md, Before you start)"
gui_build=$(jq -r '.build // empty' "$work/manifest.json" 2>/dev/null)
if [ -n "$build" ] && [ "$build" != unknown ] && [ "$build" = "$gui_build" ]; then
	pass "health and the GUI agree on build $build"
else
	fail "health says build '$build', the GUI's manifest '$gui_build' (both must be the same, and not 'unknown')"
fi

curl -s -D "$work/root.h" -o "$work/index.html" "$url/"
grep -qi '^HTTP/1.1 200' "$work/root.h" && grep -q '<div id="app"' "$work/index.html" &&
	pass "/ answers index.html" || fail "/ answers $(head -1 "$work/root.h" | tr -d '\r')"
grep -qi "^content-security-policy: default-src 'self'; script-src 'self'" "$work/root.h" &&
	grep -qi '^x-content-type-options: nosniff' "$work/root.h" && grep -qi '^referrer-policy: no-referrer' "$work/root.h" &&
	pass "/ carries the CSP, nosniff and no-referrer headers" || fail "security headers missing on /"
! grep -qi '^set-cookie' "$work/root.h" && pass "/ sets no cookie" || fail "/ sets a cookie"

bad=0
count=0
while IFS=$'\t' read -r file hash; do
	count=$((count + 1))
	got=$(curl -s "$url/$file" | sha256sum | cut -d' ' -f1)
	[ "$got" = "$hash" ] || { bad=1; fail "/$file is served with hash $got, the manifest says $hash"; }
done < <(jq -r '.files | to_entries[] | "\(.key)\t\(.value)"' "$work/manifest.json" 2>/dev/null)
[ "$count" -gt 0 ] && [ "$bad" = 0 ] && pass "all $count files of the manifest are served with its hashes"
[ "$count" -gt 0 ] || fail "the manifest lists no files"
code=$(curl -s -o /dev/null -w '%{http_code}' "$url/manifest.json")
[ "$code" = 404 ] && pass "manifest.json itself is not served" || fail "manifest.json answered $code"
code=$(curl -s -o /dev/null -w '%{http_code}' "$url/quests/edit")
[ "$code" = 404 ] && pass "a path outside the manifest is 404 (the GUI routes by #hash)" || fail "/quests/edit answered $code"
code=$(curl -s -o /dev/null -w '%{http_code}' "$url/api/v1/no-such-route")
[ "$code" = 404 ] && pass "an unknown API path is a 404, not the GUI" || fail "/api/v1/no-such-route answered $code"

# --- 1b. the endpoints of the Content, Policy, Change set and Admins pages (slice M8) ---
# gapi METHOD PATH [JSON]: as the GUI sends it (owner token A, the GUI's Origin); sets $code and $resp
gapi() {
	local args=(-s -o "$work/gapi" -w '%{http_code}' -X "$1" -H "Authorization: Bearer $token_a" -H "Origin: $url"
		-H 'Accept: application/json')
	[ -n "${3:-}" ] && args+=(-H 'Content-Type: application/json' --data-binary "$3")
	code=$(curl "${args[@]}" "$url/api/v1/$2")
	resp=$(cat "$work/gapi" 2>/dev/null)
}
r() { jq -r "$1" <<<"$resp" 2>/dev/null; }

gapi GET content/tables
[ "$code" = 200 ] && [ "$(r '[.tables[] | select((.key | length) > 0 and (.columns | length) > 0)] | length > 0')" = true ] &&
	pass "content/tables lists descriptors with keys and columns ($(r '.tables | length') tables)" || fail "content/tables answered $code"
[ "$(r '[.tables[] | select(.name == "npc_types") | .columns[] | select(has("unsigned") and has("utf8"))] | length > 0')" = true ] &&
	pass "content/tables: columns carry unsigned and utf8 for the row form" || fail "content/tables: no unsigned/utf8 on npc_types"
gapi GET "content/npc_types?limit=1"
npc=$(r '.items[0].key.id // empty')
[ "$code" = 200 ] && [ -n "$npc" ] && pass "content/npc_types?limit=1 gives a row (id $npc)" || fail "content/npc_types answered $code $resp"
key=$(jq -rn --arg id "$npc" '{id:$id} | tojson | @uri')
gapi GET "content/npc_types/row?key=$key"
base=$(r .base_hash)
level=$(r .row.level)
[ "$code" = 200 ] && [[ $base =~ ^[0-9a-f]{64}$ ]] && pass "content/npc_types/row: the row and a 64-digit base_hash" ||
	fail "content/npc_types/row answered $code $(head -c 200 <<<"$resp")"
gapi GET "content/npc_types/refs?key=$key"
[ "$code" = 200 ] && [ "$(r '.refs | type')" = array ] && pass "content/npc_types/refs lists $(r '.refs | length') reference group(s)" ||
	fail "content/npc_types/refs answered $code"
gapi GET "content/npc_types/row?key=not-json"
[ "$code" = 400 ] && pass "a row key that is not JSON is 400" || fail "a bad row key answered $code"
gapi GET policy
[ "$code" = 200 ] && [ "$(r '.schema.sections | length > 0')" = true ] && [ "$(r '.current.client_bytes | type')" = number ] &&
	pass "policy: the schema and the current client form ($(r .current.client_bytes) bytes)" || fail "policy answered $code $(head -c 200 <<<"$resp")"
gapi GET admins
[ "$code" = 200 ] && [ "$(jq -r --arg o "$owner" '[.items[] | select(.name == $o)] | length' <<<"$resp")" = 1 ] &&
	pass "admins lists the accounts" || fail "admins answered $code"
gapi POST admins '{"name":"gui_smoke_never","role":"read_only"}'
[ "$code" = 403 ] && pass "POST admins with an API token is 403 (accounts are managed from a login session)" ||
	fail "POST admins with a token answered $code"

gapi POST changesets '{"title":"gui_http.sh (abandoned)","description":"slice M8 HTTP checks"}'
cs=$(r '.id // empty')
[ "$code" = 201 ] && [ -n "$cs" ] && pass "POST changesets made draft $cs" || fail "POST changesets answered $code $resp"
new_level=$((level < 100 ? level + 1 : level - 1))
row_put() { # row_put JSON-EXTRA: a partial update of the NPC's level, with the extra fields
	jq -nc --arg id "$npc" --arg l "$new_level" --argjson x "$1" '{table:"npc_types",key:{id:$id},op:"update",row:{level:$l},partial:true} + $x'
}
gapi PUT "changesets/$cs/rows" "$(row_put "$(jq -nc --arg b "$base" '{base_hash:$b}')")"
[ "$code" = 200 ] && pass "the row form's partial put with base_hash (200)" || fail "partial put answered $code $resp"
gapi PUT "changesets/$cs/rows" "$(row_put "$(jq -nc --arg b "$(printf 'ab%.0s' {1..32})" '{base_hash:$b}')")"
[ "$code" = 409 ] && [ "$(r .error.code)" = conflict ] && pass "a stale base_hash is 409 conflict" || fail "a stale base_hash answered $code $resp"
gapi PUT "changesets/$cs/rows" "$(row_put '{"rebase":true}')"
[ "$code" = 400 ] && pass "a rebase without base_hash is 400" || fail "a rebase without base_hash answered $code $resp"
gapi PUT "changesets/$cs/rows" "$(row_put "$(jq -nc --arg b "$base" '{base_hash:$b,rebase:true}')")"
[ "$code" = 200 ] && pass "a rebase onto the row as it is now is 200" || fail "a rebase answered $code $resp"
gapi GET "changesets/$cs"
[ "$(r '.rows[0].op')" = update ] && [ "$(r '.rows[0].after.level')" = "$new_level" ] && [ "$(r '.rows[0].before.level')" = "$level" ] &&
	pass "GET changesets/$cs: the row's before and after (level $level -> $new_level)" || fail "GET changesets/$cs: $(head -c 300 <<<"$resp")"
gapi POST "changesets/$cs/validate" '{}'
[ "$code" = 200 ] && [ "$(r .ok)" = true ] && pass "the draft validates" || fail "validate answered $code $(head -c 300 <<<"$resp")"
code=$(curl -s -o /dev/null -w '%{http_code}' -X PUT -H "Authorization: Bearer $token_a" -H 'Origin: http://evil.example' \
	-H 'Content-Type: application/json' --data-binary "$(row_put '{}')" "$url/api/v1/changesets/$cs/rows")
[ "$code" = 403 ] && pass "a put from a foreign Origin is 403" || fail "a put from a foreign Origin answered $code"
gapi DELETE "changesets/$cs/rows?table=npc_types&key=$key"
[ "$code" = 200 ] && [ "$(r .removed)" = true ] && pass "the row taken out of the draft" || fail "DELETE rows answered $code $resp"
gapi POST "changesets/$cs/abandon" '{"note":"gui_http.sh"}'
[ "$code" = 200 ] && [ "$(r .state)" = abandoned ] && pass "the draft abandoned (nothing published)" || fail "abandon answered $code $resp"

# --- 1c. the endpoints of the Quest data pages (slice M9) ---
gapi GET "quest-data?limit=5"
[ "$code" = 200 ] && [ "$(r '.items | type')" = array ] && pass "quest-data lists $(r '.items | length') quest(s)" ||
	fail "quest-data answered $code $(head -c 200 <<<"$resp")"
stored_quest=$(r '.items[0].name // empty')
if [ -n "$stored_quest" ]; then
	# the search ignores case (hs_quest is utf8mb4_bin)
	upper=$(tr '[:lower:]' '[:upper:]' <<<"$stored_quest")
	gapi GET "quest-data?limit=50&q=$(jq -rn --arg q "$upper" '$q | @uri')"
	[ "$code" = 200 ] && [ "$(jq -r --arg n "$stored_quest" '[.items[] | select(.name == $n)] | length' <<<"$resp" 2>/dev/null)" = 1 ] &&
		pass "quest-data?q=$upper finds $stored_quest (case ignored)" || fail "quest-data?q=$upper answered $code $(head -c 200 <<<"$resp")"
fi
gapi GET quest-data/schema
[ "$code" = 200 ] && [ "$(r '."$defs" | type')" = object ] && [ "$(r '."$defs" | has("action.say")')" = true ] &&
	pass "quest-data/schema is the kind registry's JSON Schema (\$defs, action.say)" || fail "quest-data/schema answered $code"
probe=hs_probe/GUI_HTTP
# out of canonical form on purpose: keys out of order, one line, a {link:...} no rule answers
probe_doc=$(printf '{"say": [{"actions": [{"text": "Hail. Ask about {link:nothing here}.", "kind": "say", "form": "say"}], "keywords": [{"text": "hail"}]}], "name": "%s", "format": 1}' "$probe")
gapi POST quest-data/check "$(jq -nc --arg d "$probe_doc" '{document:$d}')"
canon=$(r '.canonical // empty')
[ "$code" = 200 ] && [ "$(r .ok)" = true ] && [ "$(r .name)" = "$probe" ] && [ -n "$canon" ] && [ "$canon" != "$probe_doc" ] &&
	pass "quest-data/check: the probe compiles and comes back in canonical form" || fail "quest-data/check answered $code $(head -c 300 <<<"$resp")"
# jq -j: the canonical text's bytes as they are (a command substitution would drop its last newline)
[ "$(r .base_hash)" = "$(jq -j .canonical <<<"$resp" | sha256sum | cut -d' ' -f1)" ] &&
	pass "quest-data/check: base_hash is the SHA-256 of the canonical text" || fail "quest-data/check: base_hash $(r .base_hash) is not the canonical text's"
[ "$(r '[.warnings[] | select(test("dead link"))] | length')" = 1 ] && [ "$(r '.scripts | type')" = array ] &&
	pass "quest-data/check: the dead link warned, scripts listed" || fail "quest-data/check warnings: $(r '.warnings')"
gapi POST quest-data/check '{"document":"{\"format\": 1}"}'
[ "$code" = 200 ] && [ "$(r .ok)" = false ] && [ "$(r .canonical)" = null ] && [ "$(r '.errors[0] | startswith("structure")')" = true ] &&
	pass "quest-data/check: a document with no name is refused as a structure" || fail "a bad structure answered $code $(head -c 200 <<<"$resp")"
gapi POST quest-data/check '{"document":""}'
[ "$code" = 400 ] && pass "quest-data/check of an empty document is 400" || fail "an empty document answered $code"

gapi POST changesets '{"title":"gui_http.sh quest data (abandoned)","description":"slice M9 HTTP checks"}'
qcs=$(r '.id // empty')
if [ "$code" = 201 ] && [ -n "$qcs" ]; then
	gapi PUT "changesets/$qcs/rows" "$(jq -nc --arg n "$probe" --arg d "$canon" '{table:"hs_quest",key:{name:$n},op:"insert",row:{document:$d}}')"
	[ "$code" = 200 ] && pass "the editor's put: the probe quest as an hs_quest insert (200)" || fail "the hs_quest insert answered $code $resp"
	gapi GET "changesets/$qcs"
	[ "$(jq -r '.rows[0].key.name' <<<"$resp")" = "$probe" ] && [ "$(jq -r '.rows[0].after.document' <<<"$resp")" = "$canon" ] &&
		pass "GET changesets/$qcs holds the document as put" || fail "GET changesets/$qcs: $(head -c 300 <<<"$resp")"
	if [ -n "$stored_quest" ]; then
		qkey=$(jq -rn --arg n "$stored_quest" '{name:$n} | tojson | @uri')
		gapi GET "content/hs_quest/row?key=$qkey"
		qbase=$(r .base_hash)
		qdoc=$(r .row.document)
		[ "$code" = 200 ] && [[ $qbase =~ ^[0-9a-f]{64}$ ]] && pass "content/hs_quest/row: $stored_quest with its base_hash" ||
			fail "content/hs_quest/row answered $code"
		gapi POST quest-data/check "$(jq -nc --arg d "$qdoc" '{document:$d}')"
		[ "$(r .base_hash)" = "$qbase" ] && [ "$(r .canonical)" = "$qdoc" ] &&
			pass "the stored document is canonical: its check gives the row's base_hash" || fail "check of $stored_quest: $(head -c 200 <<<"$resp")"
		qput() { jq -nc --arg n "$stored_quest" --arg d "$qdoc" --arg b "$1" '{table:"hs_quest",key:{name:$n},op:"update",base_hash:$b,row:{document:$d}}'; }
		gapi PUT "changesets/$qcs/rows" "$(qput "$(printf 'cd%.0s' {1..32})")"
		[ "$code" = 409 ] && pass "an hs_quest put on a stale base_hash is 409" || fail "a stale hs_quest put answered $code $resp"
		gapi PUT "changesets/$qcs/rows" "$(qput "$qbase")"
		[ "$code" = 200 ] && pass "an hs_quest put on its own base_hash is 200" || fail "the hs_quest update answered $code $resp"
	else
		echo "SKIP the stored quest checks (no hs_quest row yet)"
	fi
	gapi POST "changesets/$qcs/abandon" '{"note":"gui_http.sh"}'
	[ "$code" = 200 ] && [ "$(r .state)" = abandoned ] && pass "the quest draft abandoned (nothing published)" || fail "abandon answered $code $resp"
else
	fail "POST changesets for the quest checks answered $code $resp"
fi

# --- 2. the WebSocket ---
curl -s -D "$work/ws.h" -o "$work/ws.json" "$url/api/v1/ws"
grep -qi '^HTTP/1.1 426' "$work/ws.h" && grep -qi '^upgrade: websocket' "$work/ws.h" &&
	pass "GET /api/v1/ws without an upgrade is 426 with Upgrade: websocket" ||
	fail "GET /api/v1/ws answered $(head -1 "$work/ws.h" | tr -d '\r')"

code=$(upgrade "")
[ "$code" = 401 ] && pass "an upgrade with no ticket is 401" || fail "an upgrade with no ticket answered $code"
code=$(upgrade "ticket=not-a-ticket")
[ "$code" = 401 ] && pass "an upgrade with a bad ticket is 401" || fail "an upgrade with a bad ticket answered $code"
t=$(ticket "$token_a")
code=$(upgrade "ticket=$t" -H 'Origin: http://evil.example')
[ "$code" = 403 ] && pass "an upgrade from a foreign Origin is 403" || fail "an upgrade from a foreign Origin answered $code"
code=$(upgrade "ticket=$t" -H 'Host: hs-control.example')
[ "$code" = 403 ] && pass "an upgrade with a foreign Host is 403" || fail "an upgrade with a foreign Host answered $code"

t=$(ticket "$token_a")
[ -n "$t" ] || fail "POST auth/ws-ticket gave no ticket"
code=$(upgrade "ticket=$t")
[ "$code" = 101 ] && pass "a fresh ticket upgrades (101)" || fail "a fresh ticket answered $code"
code=$(upgrade "ticket=$t")
[ "$code" = 401 ] && pass "the same ticket again is 401 (used once)" || fail "a used ticket answered $code"

node "$here/gui_ws.mjs" "$url" "$(ticket "$token_a")" topics || failed=1

# logout drops the caller's unused tickets (token_b stays valid: a token's logout does not revoke it)
t=$(ticket "$token_b")
code=$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "Authorization: Bearer $token_b" -H 'Content-Type: application/json' \
	-d '{}' "$url/api/v1/auth/logout")
if [ "$code" = 200 ]; then
	code=$(upgrade "ticket=$t")
	[ "$code" = 401 ] && pass "a ticket taken before logout is refused after it (401)" ||
		fail "a ticket taken before logout answered $code"
else
	fail "POST auth/logout with a token answered $code"
fi

node "$here/gui_ws.mjs" "$url" "$(ticket "$token_a")" hold >"$work/hold.out" 2>&1 &
hold_pid=$!
sleep 2
code=$(curl -s -o /dev/null -w '%{http_code}' -X DELETE -H "Authorization: Bearer $token_b" "$url/api/v1/tokens/$id_a")
[ "$code" = 200 ] || fail "revoking token $id_a answered $code"
wait "$hold_pid"
hold_pid=
grep -q '^CLOSE 4401' "$work/hold.out" && pass "revoking the socket's token closed it with 4401" ||
	fail "after the revoke: $(tr '\n' ' ' <"$work/hold.out")"

[ "$failed" = 0 ] && echo "gui_http.sh: all checks passed" || echo "gui_http.sh: some checks FAILED"
exit "$failed"
