#!/bin/sh
# hs-control slice M3 live checks (docs/server/management.md slice 3): content is being published. A mariadb
# session holds GET_LOCK('hs_content_publish', 0); every apply is answered at once, and world keeps serving.
#
#   MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <content-db>' PLAYPROBE=<playprobe> \
#     EQ_GAME_DIR=<dir> utils/control/smoke/busy.sh HOST[:PORT] USER PASS GMCHAR
#
# Settings: m3_env.sh; LOCK_SECONDS (default 90) is how long the lock is held. GMCHAR has status 255.
# Checks:
#   1. with the lock held, `hsctl content apply` is refused at once (409 busy, "being published", under 5 s), and
#      hs-control audits the refusal (content.apply, result failed);
#   2. hsctl status still answers from world (content.status, current) while the lock is held;
#   3. busy.quest: the in-game #content apply is answered "being published" at once, and the probe zones twice;
#   4. once the lock is gone, `hsctl content apply` goes through (applied or unchanged).
set -u
[ $# -eq 4 ] || { sed -n '5,8p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m3_env.sh"
host=$1 user=$2 passwd=$3 char=$4

# the lock, held by a session that then ends by itself (killing a client through docker exec would leave it held)
echo "SELECT GET_LOCK('hs_content_publish', 0); SELECT SLEEP(${LOCK_SECONDS:-90});" |
	$mariadb --unbuffered --skip-column-names >"$work/lock.out" 2>"$work/lock.err" &
holder=$!
sleep 2
if ! head -1 "$work/lock.out" | grep -q '^1$'; then
	echo "FAIL busy: could not take the lock"
	exit 1
fi

# 1. hs-control's apply
start=$(date +%s)
if out=$(hsctl content apply -m busy 2>&1); then
	fail "hsctl content apply went through while the lock was held: $out"
else
	took=$(($(date +%s) - start))
	case $out in
	*"409 busy"*"being published"*)
		if [ "$took" -lt 5 ]; then pass "hsctl content apply refused in ${took} s: $out"; else fail "refused, but after ${took} s"; fi
		;;
	*) fail "hsctl content apply under the lock: $out" ;;
	esac
fi
row=$(last_audit content.apply)
if echo "$row" | jq -e '.result == "failed" and (.message | contains("being published"))' >/dev/null 2>&1; then
	pass "audit: the refused apply (failed, being published)"
else
	fail "audit row of the refused apply: $row"
fi

# 2. world answers
if [ -n "$(served_version)" ]; then
	pass "hsctl status answered by world while the lock is held"
else
	fail "hsctl status under the lock: $(hsctl --json status 2>&1 | jq -c '.feed')"
fi

# 3. the GM's apply, and world keeps serving
play busy "$smoke_dir/busy.quest" "$host" "$user" "$passwd" "$char"

# 4. after the lock
wait "$holder" 2>/dev/null
holder=
sleep 2
out=$(hsctl content apply -m after-busy 2>&1)
case $out in
"Content applied"* | "Content unchanged"*) pass "after the lock: $out" ;;
*) fail "after the lock: $out" ;;
esac

exit $failed
