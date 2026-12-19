#!/usr/bin/env bash
# hs-control slice M1 live checks (docs/server/management.md, slice 1). Run on the Docker host of the test server,
# with hs-control running in the server container and published on the host's 127.0.0.1 only:
#
#   compose ports:   - "127.0.0.1:3005:3010/tcp"
#   compose command: (while true; do /server/bin/hs-control --listen "$(hostname -i | awk '{print $1}')"; sleep 5; done) &
#   hailstorm.json:  "control": {"allow_non_loopback_listen": true}
#
#   utils/control/smoke/skeleton.sh                      # defaults: container hailstorm-server, http://127.0.0.1:3005
#   HSC_CONTAINER=name HSC_URL=http://127.0.0.1:3005 utils/control/smoke/skeleton.sh
#
# Checks: health through 127.0.0.1; Host evil.example refused; Origin of the neighbouring port (Spire, 3004) refused;
# a same-origin request accepted; a chunked body refused (411); the security headers; the GUI page answers (200 when
# built, 503 "not built" or "wrong version" otherwise); a refused request's X-Request-Id found in hs-control's log
# (log files or the container's output); a second hs-control refused by the instance lock (exit 1); `docker port`
# shows the API on 127.0.0.1:3005 only. Prints PASS/FAIL per check, exits 1 if any failed.
set -u
container=${HSC_CONTAINER:-hailstorm-server}
url=${HSC_URL:-http://127.0.0.1:3005}
hostport=${url#http://}
failed=0

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }

# status code of a request; extra curl arguments follow the path
code() { local path=$1; shift; curl -s -o /dev/null -w '%{http_code}' "$@" "$url$path"; }

body=$(curl -s "$url/api/v1/health")
if [[ $body == *'"ok":true'* && $body == *'"build":'* ]]; then pass "health: $body"; else fail "health: '$body'"; fi

c=$(code /api/v1/health -H 'Host: evil.example')
[[ $c == 403 ]] && pass "Host evil.example refused (403)" || fail "Host evil.example: $c"

# The refusal is logged with its request id (management.md, API > Conventions).
rid=$(curl -s -D - -o /dev/null -H 'Host: evil.example' "$url/api/v1/health" | tr -d '\r' |
	sed -n 's/^[Xx]-[Rr]equest-[Ii]d: //p')
sleep 1
if [[ -n $rid ]] && { docker exec "$container" sh -c "grep -rqs '$rid' /server/logs" ||
	docker logs "$container" 2>&1 | grep -q "$rid"; }; then
	pass "refused request $rid logged (host_refused)"
else
	fail "refused request '$rid' not found in hs-control's log"
fi

c=$(code /api/v1/health -H 'Host: localhost.evil.example:3005')
[[ $c == 403 ]] && pass "Host localhost.evil.example refused (403)" || fail "Host localhost.evil.example: $c"

c=$(code /api/v1/health -H "Host: localhost:${hostport##*:}" -H 'Origin: http://localhost:3004')
[[ $c == 403 ]] && pass "Origin http://localhost:3004 refused (403)" || fail "Origin http://localhost:3004: $c"

c=$(code /api/v1/health -H "Host: localhost:${hostport##*:}" -H "Origin: http://localhost:${hostport##*:}")
[[ $c == 200 ]] && pass "same-origin request accepted" || fail "same-origin request: $c"

c=$(code /api/v1/health -X POST -H 'Transfer-Encoding: chunked' --data-binary 'x')
[[ $c == 411 ]] && pass "chunked body refused (411)" || fail "chunked body: $c"

c=$(code /api/v1/nothing)
[[ $c == 404 ]] && pass "unknown API path 404" || fail "unknown API path: $c"

headers=$(curl -s -D - -o /dev/null "$url/api/v1/health" | tr -d '\r')
for h in "Content-Security-Policy: default-src 'self'" "X-Content-Type-Options: nosniff" \
         "Referrer-Policy: no-referrer" "Cache-Control: no-store" "X-Request-Id: "; do
	grep -qiF "$h" <<<"$headers" && pass "header $h" || fail "header $h missing"
done
grep -qi '^set-cookie' <<<"$headers" && fail "a cookie was set" || pass "no cookie"

c=$(code /)
case $c in
	200) pass "GUI served (200)" ;;
	503) page=$(curl -s "$url/"); pass "GUI page answers 503: $(grep -o '<h1>[^<]*' <<<"$page" | sed 's/<h1>//')" ;;
	*) fail "GUI page: $c" ;;
esac
c=$(code /../../etc/passwd --path-as-is)
[[ $c == 404 || $c == 503 || $c == 400 ]] && pass "traversal refused ($c)" || fail "traversal: $c"

# A second copy: the instance lock refuses it before it listens (another port, so the lock is what stops it).
out=$(docker exec "$container" timeout 20 /server/bin/hs-control --listen 127.0.0.1 --port 3011 2>&1)
rc=$?
if [[ $rc == 1 && $out == *"Another hs-control is running"* ]]; then
	pass "second hs-control refused by the instance lock (exit 1)"
else
	fail "second hs-control: exit $rc, output: $(tail -n 3 <<<"$out")"
fi

ports=$(docker port "$container" 3010/tcp 2>/dev/null)
if [[ -n $ports ]] && ! grep -qv '^127\.0\.0\.1:' <<<"$ports"; then
	pass "published on 127.0.0.1 only: $(tr '\n' ' ' <<<"$ports")"
else
	fail "docker port $container 3010/tcp: '$ports'"
fi

exit $failed
