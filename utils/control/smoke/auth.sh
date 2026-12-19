#!/usr/bin/env bash
# hs-control slice M2 live checks (docs/server/management.md, slice 2): accounts, TOTP, sessions, tokens, the audit
# log and its sealer. Run on the Docker host of the test server, with the M2 hs-control and hsctl in /server/bin and
# hs-control running in the server container, published on the host's 127.0.0.1 only (see skeleton.sh).
#
#   utils/control/smoke/auth.sh                  # defaults: container hailstorm-server, http://127.0.0.1:3005
#   HSC_CONTAINER=name HSC_URL=http://127.0.0.1:3005 HSC_OWNER=probe_owner utils/control/smoke/auth.sh
#
# Needs curl, jq and oathtool on the host. Takes about 5 minutes (TOTP steps, the 30 s waits after 5 failures, the
# 60 s sealing margin).
#
# The owner: the first run creates HSC_OWNER with `hs-control admin:create-owner --password-stdin` and keeps its
# password and TOTP secret in $HSC_STATE (default ~/.config/hsctl-smoke/owner, mode 0600) for later runs. If an
# owner already exists and the state file is missing, put "name password base32-secret" in that file by hand.
#
# Checks: create the owner (TOTP from the printed secret with oathtool); log in (password, then code); a wrong code
# refused; a replayed code refused; the right code still works on that ticket; a request with a cookie and no
# Authorization refused; the security headers on an API answer; hsctl login (password and code on stdin) and whoami;
# an account made with `hsctl admin add` must enroll TOTP and change its temporary password at first login; the
# sixth code on one ticket refused; lockout after 10 failed passwords (the right password refused, `admin ls` shows
# the lock); an API token from `hs-control admin:token` and from `hsctl token new`, its effective role, revoked
# then refused; a read_only token refused on audit (403); an owner token refused on POST admins; no quests.edit
# grant (step4-plan.md answer 34); a reset revokes the account's tokens, which a manager can list with `hsctl token
# ls NAME`; `hsctl audit` lists the failures; logout ends the
# session; after 70 s every row is sealed and `audit/verify` is clean. Prints PASS/FAIL per check, exits 1 if any
# failed. The disposable accounts it makes (probe_m2_*) are disabled at the end.
set -u
container=${HSC_CONTAINER:-hailstorm-server}
url=${HSC_URL:-http://127.0.0.1:3005}
owner=${HSC_OWNER:-probe_owner}
state=${HSC_STATE:-$HOME/.config/hsctl-smoke/owner}
failed=0

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }

for tool in curl jq oathtool; do
	command -v "$tool" >/dev/null || { echo "FAIL $tool is not installed on this host"; exit 1; }
done

# api METHOD PATH [JSON] [extra curl args...]: sets $status and $body.
api() {
	local method=$1 path=$2 data=${3:-}
	shift 3 2>/dev/null || shift $#
	# Open routes are limited to 5 a second per address (and every request from the host comes from Docker's
	# gateway address): pace them.
	[[ $path == auth/login || $path == auth/totp ]] && sleep 0.3
	local args=(-s -o /tmp/hsc_auth_body.$$ -w '%{http_code}' -X "$method" "$@")
	[[ -n $data ]] && args+=(-H 'Content-Type: application/json' --data-binary "$data")
	status=$(curl "${args[@]}" "$url/api/v1/$path")
	body=$(cat /tmp/hsc_auth_body.$$ 2>/dev/null)
	rm -f /tmp/hsc_auth_body.$$
}
bearer() { echo "Authorization: Bearer $1"; }
j() { jq -r "$1" <<<"$body"; }

# TOTP codes: each step is accepted once per account, so every code comes from a step above the last one used. The
# last step is kept in a file per account: code_for is called in command substitutions, whose variables are lost.
steps_dir=$(mktemp -d)
trap 'rm -rf "$steps_dir"' EXIT
code_for() { # code_for KEY SECRET -> prints a code for a step above the last one used for KEY (waits when needed)
	local key=$1 secret=$2 now s use last
	last=$(cat "$steps_dir/$key" 2>/dev/null || echo 0)
	now=$(date +%s); s=$((now / 30)); use=$s
	(( use <= last )) && use=$(( last + 1 ))
	if (( use > s + 1 )); then
		sleep $(( (use - 1) * 30 - now + 1 ))
	fi
	echo "$use" >"$steps_dir/$key"
	oathtool --totp -b -N "@$((use * 30))" "$secret"
}

# login NAME PASSWORD SECRET -> sets $token (empty on failure)
login() {
	token=
	api POST auth/login "$(jq -nc --arg n "$1" --arg p "$2" '{name:$n,password:$p}')"
	[[ $status == 200 ]] || return 1
	local ticket; ticket=$(j .ticket)
	api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(code_for "$1" "$3")" '{ticket:$t,code:$c}')"
	[[ $status == 200 ]] || return 1
	token=$(j .token)
}

bridge=$(docker exec "$container" sh -c "hostname -i | awk '{print \$1}'")
hsctl() { docker exec -i "$container" /server/bin/hsctl --url "http://$bridge:3010" "$@"; }

# --- hs-control answers with M2 ---
api POST auth/login '{}'
if [[ $status == 404 ]]; then
	echo "FAIL auth/login is 404: hs-control in the container is older than M2 (copy the new build to /server/bin and restart it)"
	exit 1
fi

# --- 1. The owner ---
if [[ -f $state ]]; then
	read -r owner owner_pw owner_secret <"$state"
	pass "owner $owner from $state"
else
	owner_pw="M2-$(head -c 18 /dev/urandom | base64 | tr -d '/+=')"
	out=$(printf '%s\n' "$owner_pw" | docker exec -i "$container" /server/bin/hs-control admin:create-owner "$owner" --password-stdin 2>&1)
	owner_secret=$(sed -n 's/^TOTP secret: //p' <<<"$out")
	if [[ -n $owner_secret ]] && grep -q '^otpauth URI: otpauth://totp/' <<<"$out" && [[ $(grep -c '^  [A-Z2-7]\{5\}-' <<<"$out") == 10 ]]; then
		mkdir -p "$(dirname "$state")"; (umask 077; echo "$owner $owner_pw $owner_secret" >"$state")
		pass "admin:create-owner $owner: secret, otpauth URI and 10 recovery codes printed"
	else
		fail "admin:create-owner: $(grep -v '^ ' <<<"$out" | tail -n 2)"
		exit 1
	fi
	out=$(printf '%s\n' "$owner_pw" | docker exec -i "$container" /server/bin/hs-control admin:create-owner "${owner}2" --password-stdin 2>&1)
	[[ $? == 1 && $out == *"an owner exists"* ]] && pass "second admin:create-owner refused" || fail "second create-owner: $out"
fi

# --- 2. Login, wrong and replayed codes ---
api POST auth/login "$(jq -nc --arg n "$owner" --arg p "$owner_pw" '{name:$n,password:$p}')"
if [[ $status == 200 && $(j .stage) == totp ]]; then pass "password accepted, stage totp"; else fail "login: $status $body"; exit 1; fi
ticket=$(j .ticket)
code=$(code_for "$owner" "$owner_secret")
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$code" '{ticket:$t,code:$c}')"
[[ $status == 200 ]] && pass "TOTP accepted, session issued" || { fail "totp: $status $body"; exit 1; }
session=$(j .token)

api GET auth/me '' -H "$(bearer "$session")"
[[ $status == 200 && $(j .role) == owner ]] && pass "auth/me: owner" || fail "auth/me: $status $body"

api POST auth/login "$(jq -nc --arg n "$owner" --arg p "$owner_pw" '{name:$n,password:$p}')"
ticket=$(j .ticket)
wrong=000000; [[ $code == 000000 ]] && wrong=111111
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$wrong" '{ticket:$t,code:$c}')"
[[ $status == 401 && $(j .error.code) == wrong_code ]] && pass "wrong code refused" || fail "wrong code: $status $body"
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$code" '{ticket:$t,code:$c}')"
[[ $status == 401 ]] && pass "replayed code refused" || fail "replayed code: $status $body"
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(code_for "$owner" "$owner_secret")" '{ticket:$t,code:$c}')"
[[ $status == 200 ]] && pass "a fresh code on the same ticket accepted (third try)" || fail "fresh code: $status $body"
session2=$(j .token)

# --- 3. Cookies are not credentials; headers ---
api GET auth/me '' -H "Cookie: session=$session; token=$session"
[[ $status == 401 ]] && pass "cookie without Authorization refused (401)" || fail "cookie: $status"
headers=$(curl -s -D - -o /dev/null -H "$(bearer "$session")" "$url/api/v1/auth/me" | tr -d '\r')
grep -qi '^set-cookie' <<<"$headers" && fail "a cookie was set" || pass "no cookie set"
grep -qi '^Cache-Control: no-store' <<<"$headers" && pass "Cache-Control: no-store" || fail "Cache-Control missing"
api GET auth/me '' -H "Authorization: Bearer ${session}x"
[[ $status == 401 ]] && pass "altered session token refused" || fail "altered token: $status"

# --- 4. hsctl login with the password and code on stdin, then whoami ---
out=$(printf '%s\n%s\n' "$owner_pw" "$(code_for "$owner" "$owner_secret")" |
	docker exec -i -e HOME=/tmp/hsctl-smoke "$container" /server/bin/hsctl --url "http://$bridge:3010" login "$owner" 2>&1)
if [[ $? == 0 && $out == *"Logged in as $owner (owner)"* ]]; then
	pass "hsctl login"
	who=$(docker exec -e HOME=/tmp/hsctl-smoke "$container" /server/bin/hsctl whoami 2>&1)
	[[ $who == "$owner (owner) via cli"* ]] && pass "hsctl whoami (session file)" || fail "hsctl whoami: $who"
	mode=$(docker exec "$container" stat -c %a /tmp/hsctl-smoke/.config/hsctl/session 2>&1)
	[[ $mode == 600 ]] && pass "session file mode 0600" || fail "session file mode $mode"
	docker exec -e HOME=/tmp/hsctl-smoke "$container" /server/bin/hsctl logout >/dev/null 2>&1
	docker exec "$container" rm -rf /tmp/hsctl-smoke
else
	fail "hsctl login: $out"
fi

# --- 5. A new account: temporary password, enrollment, password change ---
probe="probe_m2_$(date +%s)"
out=$(hsctl --token "$session" admin add "$probe" read_only 2>&1)
probe_pw=$(sed -n 's/.*Temporary password: //p' <<<"$out")
[[ -n $probe_pw ]] && pass "hsctl admin add $probe" || fail "admin add: $out"
api POST auth/login "$(jq -nc --arg n "$probe" --arg p "$probe_pw" '{name:$n,password:$p}')"
probe_secret=$(j .secret)
[[ $status == 200 && $(j .stage) == enroll && -n $probe_secret ]] && pass "first login asks for TOTP enrollment" ||
	fail "enroll stage: $status $body"
ticket=$(j .ticket)
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(code_for "$probe" "$probe_secret")" '{ticket:$t,code:$c}')"
probe_session=$(j .token)
[[ $status == 200 && $(j '.recovery_codes | length') == 10 && $(j .must_change_password) == true ]] &&
	pass "enrolled: 10 recovery codes, password change required" || fail "enroll: $status $body"
api GET admins '' -H "$(bearer "$probe_session")"
[[ $status == 403 && $(j .error.code) == password_change_required ]] && pass "temporary password: other routes refused" ||
	fail "before password change: $status $body"
probe_pw2="probe-$(head -c 12 /dev/urandom | base64 | tr -d '/+=')"
api POST auth/password "$(jq -nc --arg o "$probe_pw" --arg n "$probe_pw2" '{old:$o,new:$n}')" -H "$(bearer "$probe_session")"
[[ $status == 200 ]] && pass "temporary password changed" || fail "password change: $status $body"
api GET admins '' -H "$(bearer "$probe_session")"
[[ $status == 403 && $(j .error.code) == forbidden ]] && pass "read_only refused on admins (403 forbidden)" ||
	fail "read_only admins: $status $body"

# --- 6. Six codes on one ticket ---
api POST auth/login "$(jq -nc --arg n "$probe" --arg p "$probe_pw2" '{name:$n,password:$p}')"
ticket=$(j .ticket)
ok=1
for i in 1 2 3 4 5; do
	api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "00000$i" '{ticket:$t,code:$c}')"
	[[ $status == 401 ]] || ok=0
done
api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(code_for "$probe" "$probe_secret")" '{ticket:$t,code:$c}')"
[[ $ok == 1 && $status == 401 && $(j .error.ticket_void) == true ]] && pass "sixth code on one ticket refused (ticket void)" ||
	fail "sixth code: $status $body"

# --- 7. Lockout after 10 failures (5 TOTP failures above + 5 wrong passwords, 30 s apart after the fifth) ---
for i in 6 7 8 9 10; do
	sleep 31
	api POST auth/login "$(jq -nc --arg n "$probe" --arg p wrong-password-$i '{name:$n,password:$p}')"
done
api POST auth/login "$(jq -nc --arg n "$probe" --arg p "$probe_pw2" '{name:$n,password:$p}')"
[[ $status == 401 ]] && pass "after 10 failures the right password is refused" || fail "lockout: $status $body"
api GET admins '' -H "$(bearer "$session")"
locked=$(jq -r --arg n "$probe" '.items[] | select(.name == $n) | .locked_until' <<<"$body")
if [[ $locked =~ ^[0-9]+$ ]] && (( locked > $(date +%s) + 800 )); then pass "admin ls: locked for 15 minutes"; else fail "locked_until '$locked'"; fi

# --- 8. API tokens ---
out=$(docker exec "$container" /server/bin/hs-control admin:token "$owner" --role read_only --expires 1h --name smoke-cli 2>&1)
cli_token=$(sed -n 's/^Token: //p' <<<"$out")
[[ $cli_token == hst_* ]] && pass "hs-control admin:token" || fail "admin:token: $out"
who=$(hsctl --token "$cli_token" whoami 2>&1)
[[ $who == "$owner (read_only) via an API token"* ]] && pass "token effective role read_only" || fail "token whoami: $who"
api GET audit '' -H "$(bearer "$cli_token")"
[[ $status == 403 ]] && pass "read_only token refused on audit (403)" || fail "read_only audit: $status"
out=$(hsctl --token "$cli_token" token new from-token 2>&1)
[[ $? == 1 && $out == *"login session"* ]] && pass "a token cannot make a token" || fail "token from token: $out"
out=$(hsctl --token "$session" token new smoke-gm --role gm --expires 91d 2>&1)
[[ $? == 1 && $out == *"90 days"* ]] && pass "gm token over 90 days refused" || fail "91d token: $out"
out=$(hsctl --token "$session" token new smoke-gm --role gm --expires 2h 2>&1)
gm_token=$(sed -n 's/^Token (shown once): //p' <<<"$out")
gm_id=$(sed -n 's/^id \([0-9]*\),.*/\1/p' <<<"$out")
[[ $gm_token == hst_* ]] && pass "hsctl token new (gm)" || fail "token new: $out"
hsctl --token "$session" token ls 2>&1 | grep -q "smoke-gm" && pass "hsctl token ls" || fail "token ls"
hsctl --token "$gm_token" audit --since 10m --limit 1 >/dev/null 2>&1 && pass "gm token reads audit" || fail "gm audit"
hsctl --token "$session" token revoke "$gm_id" >/dev/null 2>&1 && pass "token revoked" || fail "token revoke"
hsctl --token "$gm_token" whoami >/dev/null 2>&1
[[ $? == 1 ]] && pass "revoked token refused (exit 1)" || fail "revoked token still works"

# --- 8b. Review fixes: account management needs a session; no quests.edit grant before step 5; a reset revokes the
# account's tokens and a manager sees and revokes them ---
out=$(docker exec "$container" /server/bin/hs-control admin:token "$owner" --role owner --expires 1h --name smoke-owner 2>&1)
owner_token=$(sed -n 's/^Token: //p' <<<"$out")
api POST admins "$(jq -nc --arg n "probe_m2_tok$(date +%s)" '{name:$n,role:"owner"}')" -H "$(bearer "$owner_token")"
[[ $status == 403 ]] && pass "an owner API token cannot create accounts (403)" || fail "token POST admins: $status $body"
api GET admins '' -H "$(bearer "$owner_token")"
[[ $status == 200 ]] && pass "an owner API token still lists accounts" || fail "token GET admins: $status"
dev="probe_m2_dev$(date +%s)"
out=$(hsctl --token "$session" admin add "$dev" content_developer 2>&1)
[[ $out == *"Temporary password"* ]] && pass "hsctl admin add $dev content_developer" || fail "add dev: $out"
dev_id=$(hsctl --token "$session" --json admin ls 2>/dev/null | jq -r --arg n "$dev" '.items[] | select(.name == $n) | .id')
api PATCH "admins/$dev_id" '{"grants":["quests.edit"]}' -H "$(bearer "$session")"
[[ $status == 400 ]] && pass "quests.edit cannot be granted before step 5 (400)" || fail "grant: $status $body"
api POST tokens '{"name":"probe-tok","role":"read_only","expires":"1h"}' -H "$(bearer "$probe_session")"
probe_token=$(j .token)
[[ $status == 201 && $probe_token == hst_* ]] && pass "probe account made a token" || fail "probe token: $status $body"
hsctl --token "$session" token ls "$probe" 2>&1 | grep -q "probe-tok" && pass "hsctl token ls NAME (another account's)" ||
	fail "token ls $probe"
api GET "tokens?admin=$dev_id" '' -H "$(bearer "$probe_session")"
[[ $status == 403 ]] && pass "read_only cannot list another account's tokens" || fail "probe lists tokens: $status"
out=$(hsctl --token "$session" admin reset "$probe" 2>&1)
[[ $out == *"tokens are revoked"* ]] && pass "hsctl admin reset $probe" || fail "reset: $out"
api GET auth/me '' -H "$(bearer "$probe_token")"
[[ $status == 401 ]] && pass "a reset revokes the account's API tokens" || fail "token after reset: $status"
out=$(hsctl --token "$session" audit --since 5m --action admin.reset 2>&1)
grep -q "token(s) revoked" <<<"$out" && pass "admin.reset audited with the tokens revoked" || fail "reset audit: $out"

# --- 9. The audit log ---
out=$(hsctl --token "$session" audit --since 15m --action 'auth.*' 2>&1)
grep -q "auth.totp_failed" <<<"$out" && grep -q "auth.login_failed" <<<"$out" && grep -q "auth.login " <<<"$out" &&
	pass "hsctl audit lists logins and failures" || fail "audit: $(head -n 3 <<<"$out")"
out=$(hsctl --token "$session" audit --since 15m --action token.create 2>&1)
grep -q "cli-local" <<<"$out" && pass "admin:token audited with source cli-local" || fail "cli-local audit: $out"

# --- 10. Logout ---
api POST auth/logout '' -H "$(bearer "$session2")"
api GET auth/me '' -H "$(bearer "$session2")"
[[ $status == 401 ]] && pass "logout ends the session" || fail "after logout: $status"

# --- 11. Clean up: disable the probe accounts (rows stay for the audit) ---
for name in $(hsctl --token "$session" --json admin ls 2>/dev/null | jq -r '.items[] | select(.name | startswith("probe_m2_")) | select(.disabled == false) | .name'); do
	hsctl --token "$session" admin disable "$name" >/dev/null 2>&1 || fail "disable $name"
done

# --- 12. Sealing: rows older than 60 s are sealed within the next 5 s pass ---
sleep 70
api GET audit/verify '' -H "$(bearer "$session")"
if [[ $status == 200 && $(j .ok) == true && $(j '.old_unsealed | length') == 0 && $(j .checked) -gt 0 ]]; then
	pass "audit/verify clean: $(j .checked) sealed rows"
else
	fail "audit/verify: $status $body"
fi
api GET "audit?since=15m&limit=500" '' -H "$(bearer "$session")"
unsealed=$(jq '[.items[] | select(.seal_seq == null)] | length' <<<"$body")
[[ $unsealed -le 3 ]] && pass "this run's rows sealed ($unsealed newer than 60 s still open)" || fail "$unsealed rows unsealed"
out=$(hsctl --token "$session" audit verify 2>&1)
[[ $? == 0 && $out == ok:* ]] && pass "hsctl audit verify: $out" || fail "hsctl audit verify: $out"

api POST auth/logout '' -H "$(bearer "$session")"
exit $failed
