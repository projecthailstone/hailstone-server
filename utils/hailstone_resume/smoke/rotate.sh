#!/usr/bin/env bash
# Client resume, slice C5-1 live checks for hs-control (docs/server/client-resume.md 5.3, step5-plan.md 1.10):
# resume.key exists beside secret.key with mode 0600, POST resume/rotate is refused without cluster.manage (gm,
# content_developer, read_only tokens: 403) and rotates the key for owner and admin tokens (the key id counts up, the
# old current becomes the previous one), `hsctl resume rotate` does the same, every rotation leaves a resume.rotate
# audit row, and the new permissions show in auth/me. The keys themselves are never printed.
#
#   utils/hailstone_resume/smoke/rotate.sh
#
# Run on the Docker host of the test server with hs-control and hsctl from the C5-1 build installed in /server/bin and
# hs-control running in the server container (restarted once after the install: it makes resume.key at its start).
#   HSC_CONTAINER  the server container (default hailstorm-server)
#   HSC_URL        hs-control from the host (default http://127.0.0.1:3005, the published port; it answers only
#                  Host 127.0.0.1 or localhost)
#   HSC_OWNER      an hs-control owner account (default probe_owner, the one control/smoke/auth.sh made); the checks
#                  mint 1 h API tokens for it with `hs-control admin:token --role R` (audited, cli-local)
# Needs curl and jq on the host. Rotating is harmless on a live server (120 s tokens; nothing signs them before C5-3).
set -u
container=${HSC_CONTAINER:-hailstorm-server}
owner=${HSC_OWNER:-probe_owner}
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
for tool in curl jq; do
	command -v "$tool" >/dev/null || { echo "FAIL $tool is not installed on this host"; exit 1; }
done

bridge=$(docker exec "$container" sh -c "hostname -i | awk '{print \$1}'")
# hs-control answers only Host 127.0.0.1/localhost (403 host_refused otherwise): from the host, use the published port,
# as control/smoke/auth.sh does. hsctl runs in the container against the bridge address.
url=${HSC_URL:-http://127.0.0.1:3005}
mint() {
	docker exec "$container" /server/bin/hs-control admin:token "$owner" --role "$1" --expires 1h --name "c51-$1" \
		2>/dev/null | sed -n 's/^Token: //p'
}
# api TOKEN METHOD PATH: sets $status and $body
api() {
	local out
	out=$(curl -s -w '\n%{http_code}' -X "$2" -H "Authorization: Bearer $1" -H 'Content-Type: application/json' \
		--data-binary '{}' "$url/api/v1/$3")
	status=${out##*$'\n'}
	body=${out%$'\n'*}
}
key_file=$(docker exec "$container" sh -c 'cd /server && ls hs-control/resume.key 2>/dev/null')
# the key ids only (the lines' first two fields), never the key bytes
key_ids() { docker exec "$container" sh -c "cd /server && awk '\$1==\"current\"||\$1==\"previous\" {print \$1, \$2}' hs-control/resume.key"; }

# 1. the file
if [[ -n $key_file ]]; then
	mode=$(docker exec "$container" stat -c '%a' /server/hs-control/resume.key)
	[[ $mode == 600 ]] && pass "resume.key exists beside secret.key, mode 600" || fail "resume.key mode $mode"
	echo "  keys now: $(key_ids | tr '\n' ' ')"
else
	fail "no /server/hs-control/resume.key (restart hs-control after the install)"
	exit 1
fi

# 2. refused without cluster.manage
for role in gm content_developer read_only; do
	t=$(mint "$role")
	[[ -n $t ]] || { fail "no $role token for $owner (run control/smoke/auth.sh first, or set HSC_OWNER)"; continue; }
	before=$(key_ids)
	api "$t" POST resume/rotate
	# a host or origin refusal is also 403: only "forbidden" (the role lacks the permission) counts
	[[ $status == 403 && $(jq -r '.error.code' <<<"$body") == forbidden && $before == "$(key_ids)" ]] && pass "$role: POST resume/rotate refused (403), keys unchanged" ||
		fail "$role: status $status, body $body"
	api "$t" GET auth/me
	perms=$(jq -r '.permissions | join(" ")' <<<"$body")
	case $role in
	gm) want_has="cluster.read deploy.read" want_not="cluster.manage deploy.run backups.read" ;;
	*) want_has="deploy.read" want_not="cluster.read cluster.manage deploy.run backups.read" ;;
	esac
	ok=1
	for p in $want_has; do [[ " $perms " == *" $p "* ]] || ok=0; done
	for p in $want_not; do [[ " $perms " == *" $p "* ]] && ok=0; done
	[[ $ok == 1 ]] && pass "$role: auth/me has $want_has and not $want_not" || fail "$role permissions: $perms"
done

# 3. owner and admin rotate
for role in owner admin; do
	t=$(mint "$role")
	[[ -n $t ]] || { fail "no $role token"; continue; }
	cur=$(key_ids | awk '$1=="current" {print $2}')
	api "$t" POST resume/rotate
	new=$(jq -r '.key_id' <<<"$body")
	prev=$(jq -r '.previous_key_id' <<<"$body")
	want=$(( cur >= 255 ? 1 : cur + 1 ))
	[[ $status == 200 && $new == "$want" && $prev == "$cur" && $(key_ids | awk '$1=="current" {print $2}') == "$want" ]] &&
		pass "$role: rotated, key $cur -> $new (previous $prev)" || fail "$role: status $status, body $body"
	[[ $body != *bytes* && $body != *[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]* ]] &&
		pass "$role: the answer holds no key bytes" || fail "$role: the answer looks like it holds key bytes"
done
mode=$(docker exec "$container" stat -c '%a' /server/hs-control/resume.key)
[[ $mode == 600 ]] && pass "resume.key still mode 600 after rotations" || fail "resume.key mode $mode after rotation"

# 4. hsctl
t=$(mint owner)
cur=$(key_ids | awk '$1=="current" {print $2}')
out=$(docker exec -e HSCTL_TOKEN="$t" "$container" /server/bin/hsctl --url "http://$bridge:3010" resume rotate 2>&1)
want=$(( cur >= 255 ? 1 : cur + 1 ))
[[ $out == *"key $want current, $cur previous"* ]] && pass "hsctl resume rotate: $out" || fail "hsctl resume rotate: $out"
out=$(docker exec -e HSCTL_TOKEN="$(mint gm)" "$container" /server/bin/hsctl --url "http://$bridge:3010" resume rotate 2>&1)
[[ $? != 0 && $out == *403* && $out != *host_refused* ]] && pass "hsctl resume rotate as gm refused" || fail "hsctl as gm: $out"

# 5. audit
n=$(docker exec -e HSCTL_TOKEN="$t" "$container" /server/bin/hsctl --url "http://$bridge:3010" --json audit \
	--action resume.rotate --since 10m --limit 20 2>/dev/null | jq '[.items[] | select(.result == "ok")] | length')
[[ ${n:-0} -ge 3 ]] && pass "audit: $n resume.rotate rows in the last 10 minutes" || fail "audit: ${n:-no} resume.rotate rows"

exit $failed
