#!/bin/sh
# Offline tests of the keepalived templates and scripts (slice W5-10): render.sh's checks and output, hs-leader-check
# passing hs-node's exit code through (direct and through docker exec, with stubs), its timeout, and the notify
# script. No DB, no keepalived, no root. When a `keepalived` binary is on PATH (or KEEPALIVED names one), the rendered
# configuration is also checked with `keepalived -t`.
#
#   utils/world_ha/keepalived/test-keepalived.sh        exit 0 when every check passes
set -u
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failed=0
passed=0
ok() { passed=$((passed + 1)); }
bad() { echo "FAIL: $*"; failed=$((failed + 1)); }
check() { # description, command...
	d=$1; shift
	if "$@"; then ok; else bad "$d"; fi
}
has() { grep -q -- "$2" "$1"; }
hasnt() { ! grep -q -- "$2" "$1"; }

# ---- render.sh ----
env="$work/a.env"
sed -e 's/^HS_LEADER_CHECK_ARGS=.*/HS_LEADER_CHECK_ARGS=--machine control-a --proc off/' "$here/keepalived.env.example" >"$env"
if "$here/render.sh" "$env" "$work/a" >"$work/render.out" 2>&1; then
	ok
	conf="$work/a/keepalived.conf"
	check "state BACKUP" has "$conf" '^    state BACKUP$'
	check "nopreempt" has "$conf" '^    nopreempt$'
	check "check every 1 s" has "$conf" '^    interval 1$'
	check "fall 2" has "$conf" '^    fall 2$'
	check "rise 1" has "$conf" '^    rise 1$'
	check "init_fail" has "$conf" '^    init_fail$'
	check "script path" has "$conf" 'script "/etc/keepalived/hs-leader-check"'
	check "track_script names the check" has "$conf" '^        hs_world_leader$'
	check "vip" has "$conf" '^        192.0.2.30/24 dev eth0 label eth0:hs$'
	check "vrid" has "$conf" 'virtual_router_id 51'
	check "router_id" has "$conf" 'router_id control-a'
	check "script security" has "$conf" 'enable_script_security'
	check "multicast note" has "$conf" 'multicast VRRP'
	check "no unicast block" hasnt "$conf" 'unicast_peer'
	check "notify" has "$conf" 'notify "/etc/keepalived/hs-keepalived-notify"'
	check "no placeholders" hasnt "$conf" '@[A-Z_]*@'
	check "compose: no shared pid namespace" hasnt "$work/a/compose-keepalived.yml" '^ *pid:'
	check "compose: starts after control" has "$work/a/compose-keepalived.yml" '^      - control$'
	check "compose: removes a left address first" has "$work/a/compose-keepalived.yml" \
		'ip addr del 192.0.2.30/24 dev eth0 2>/dev/null; exec keepalived '
	check "compose: state folder on the host" has "$work/a/compose-keepalived.yml" '/run/hs-keepalived:/run/hs-keepalived$'
	check "drop-in removes a left address" has "$work/a/hs-vip-cleanup.conf" \
		'^ExecStartPre=-/usr/sbin/ip addr del 192.0.2.30/24 dev eth0$'
	check "drop-in [Service]" has "$work/a/hs-vip-cleanup.conf" '^\[Service\]$'
	check "drop-in no placeholders" hasnt "$work/a/hs-vip-cleanup.conf" '@[A-Z_]*@'
	check "compose host network" has "$work/a/compose-keepalived.yml" 'network_mode: host'
	check "compose server folder" has "$work/a/compose-keepalived.yml" '/srv/hailstorm/server:/server:ro'
	check "compose no placeholders" hasnt "$work/a/compose-keepalived.yml" '@[A-Z_]*@'
	check "check env container" has "$work/a/leader-check.env" '^HS_CONTROL_CONTAINER=hailstorm-control$'
	check "check env args" has "$work/a/leader-check.env" '^HS_LEADER_CHECK_ARGS=--machine control-a --proc off$'
	check "scripts executable" test -x "$work/a/hs-leader-check" -a -x "$work/a/hs-keepalived-notify"
	check "conf mode 0644" test "$(stat -c %a "$conf")" = 644
	check "no temp folder left" test -z "$(find "$work/a" -name '.render.*')"
else
	bad "render.sh failed on the example: $(cat "$work/render.out")"
fi

# unicast
sed -e 's/^UNICAST_SRC=.*/UNICAST_SRC=192.0.2.10/' -e 's/^UNICAST_PEERS=.*/UNICAST_PEERS="192.0.2.12 192.0.2.13"/' \
	"$here/keepalived.env.example" >"$work/u.env"
if "$here/render.sh" "$work/u.env" "$work/u" >/dev/null 2>&1; then
	check "unicast src" has "$work/u/keepalived.conf" '^    unicast_src_ip 192.0.2.10$'
	check "unicast peer 1" has "$work/u/keepalived.conf" '^        192.0.2.12$'
	check "unicast peer 2" has "$work/u/keepalived.conf" '^        192.0.2.13$'
	check "unicast block closed" test "$(grep -c '^    }$' "$work/u/keepalived.conf")" -ge 3
else
	bad "render.sh failed with unicast peers"
fi

# address labels must fit 15 characters: a 12-character interface keeps it, a longer one renders none
for ifname in abcdefghijkl enx001122334455; do
	sed -e "s/^INTERFACE=.*/INTERFACE=$ifname/" "$here/keepalived.env.example" >"$work/i.env"
	rm -rf "$work/i"
	if "$here/render.sh" "$work/i.env" "$work/i" >"$work/i.out" 2>&1; then
		line=$(grep " dev $ifname" "$work/i/keepalived.conf")
		label=$(printf '%s\n' "$line" | sed -n 's/.* label \([^ ]*\)$/\1/p')
		if [ ${#ifname} -le 12 ]; then
			check "interface $ifname: label $ifname:hs" test "$label" = "$ifname:hs"
		else
			check "interface $ifname: no label ($line)" test -z "$label" -a "$line" = "        192.0.2.30/24 dev $ifname"
			check "interface $ifname: render says so" has "$work/i.out" 'gets no label'
		fi
		check "interface $ifname: any label fits 15 characters" test ${#label} -le 15
	else
		bad "render.sh failed with INTERFACE=$ifname: $(cat "$work/i.out")"
	fi
done

# refused values: each one alone, nothing written
refuse() { # description, sed expression
	sed -e "$2" "$here/keepalived.env.example" >"$work/r.env"
	rm -rf "$work/r"
	"$here/render.sh" "$work/r.env" "$work/r" >"$work/r.out" 2>&1
	rc=$?
	if [ $rc -eq 1 ] && [ ! -e "$work/r/keepalived.conf" ]; then ok; else bad "$1 (exit $rc): $(cat "$work/r.out")"; fi
}
refuse "VIP without a prefix" 's|^VIP=.*|VIP=192.0.2.30|'
refuse "VIP octet 256" 's|^VIP=.*|VIP=192.0.2.256/24|'
refuse "VIP prefix 33" 's|^VIP=.*|VIP=192.0.2.30/33|'
refuse "VRID 0" 's|^VRID=.*|VRID=0|'
refuse "VRID 256" 's|^VRID=.*|VRID=256|'
refuse "PRIORITY 255" 's|^PRIORITY=.*|PRIORITY=255|'
refuse "no NODE_NAME" 's|^NODE_NAME=.*|NODE_NAME=|'
refuse "NODE_NAME with a space" 's|^NODE_NAME=.*|NODE_NAME=control a|'
refuse "INTERFACE too long" 's|^INTERFACE=.*|INTERFACE=abcdefghijklmnop|'
refuse "unicast src without peers" 's|^UNICAST_SRC=.*|UNICAST_SRC=192.0.2.10|'
refuse "unicast peer not an address" 's|^UNICAST_PEERS=.*|UNICAST_PEERS=peer-b|'
refuse "relative check script" 's|^CHECK_SCRIPT=.*|CHECK_SCRIPT=hs-leader-check|'
refuse "check args with a quote" "s|^HS_LEADER_CHECK_ARGS=.*|HS_LEADER_CHECK_ARGS=--machine a'b|"
refuse "check args with a semicolon" 's|^HS_LEADER_CHECK_ARGS=.*|HS_LEADER_CHECK_ARGS=--machine a;reboot|'
refuse "timeout 0" 's|^HS_LEADER_CHECK_TIMEOUT=.*|HS_LEADER_CHECK_TIMEOUT=0|'
refuse "unknown key" '$a NOT_A_KEY=1'
refuse "not KEY=VALUE" '$a just words'
"$here/render.sh" >/dev/null 2>&1; check "usage exit 2" test $? -eq 2
"$here/render.sh" "$work/none.env" "$work/n" >/dev/null 2>&1; check "missing env file exit 2" test $? -eq 2

# ---- hs-leader-check, with a stub hs-node ----
mkdir -p "$work/bin"
cat >"$work/bin/hs-node" <<'EOF'
#!/bin/sh
echo "$@" >"$STUB_ARGS"
[ -n "${STUB_SLEEP:-}" ] && sleep "$STUB_SLEEP"
echo "stub answer"
exit "${STUB_RC:-0}"
EOF
cat >"$work/bin/docker" <<'EOF'
#!/bin/sh
echo "docker $*" >"$STUB_DOCKER"
[ "$1" = exec ] || exit 99
shift 2   # exec CONTAINER
exec "$@"
EOF
chmod +x "$work/bin/hs-node" "$work/bin/docker"
export STUB_ARGS="$work/args" STUB_DOCKER="$work/docker"
lc_env="$work/leader-check.env"
cat >"$lc_env" <<EOF
# direct
HS_NODE_BIN=$work/bin/hs-node
HS_SERVER_DIR="/srv/x"
HS_LEADER_CHECK_ARGS=--machine control-a --proc on
HS_LEADER_CHECK_TIMEOUT=1
NOT_USED=\$(touch $work/ran)
EOF
for rc in 0 1 3 4 5; do
	HS_LEADER_CHECK_ENV=$lc_env STUB_RC=$rc "$here/hs-leader-check" >/dev/null
	check "exit $rc passed through" test $? -eq $rc
done
check "arguments" test "$(cat "$work/args")" = "leader-check world --server /srv/x --machine control-a --proc on"
check "env file never run" test ! -e "$work/ran"
t0=$(date +%s)
HS_LEADER_CHECK_ENV=$lc_env STUB_SLEEP=5 "$here/hs-leader-check" >/dev/null
rc=$?
t1=$(date +%s)
check "a hung check fails (exit $rc)" test $rc -ne 0
check "a hung check ends within 3 s ($((t1 - t0)) s)" test $((t1 - t0)) -le 3

cat >"$work/docker.env" <<EOF
HS_CONTROL_CONTAINER=hailstorm-control
HS_NODE_BIN=$work/bin/hs-node
DOCKER=$work/bin/docker
EOF
HS_LEADER_CHECK_ENV="$work/docker.env" STUB_RC=3 "$here/hs-leader-check" >/dev/null
check "docker exec: exit 3 passed through" test $? -eq 3
check "docker exec: the container" test "$(cut -d' ' -f1-3 "$work/docker")" = "docker exec hailstorm-control"
check "docker exec: arguments" test "$(cat "$work/args")" = "leader-check world --server /server"
HS_LEADER_CHECK_ENV="$work/none.env" HS_NODE_BIN="$work/bin/hs-node" STUB_RC=1 "$here/hs-leader-check" >/dev/null
check "no env file: environment and defaults" test $? -eq 1

# ---- hs-keepalived-notify ----
cat >"$work/bin/logger" <<'EOF'
#!/bin/sh
echo "$*" >>"$STUB_LOG"
EOF
chmod +x "$work/bin/logger"
STUB_LOG="$work/log" LOGGER="$work/bin/logger" HS_KEEPALIVED_STATE_FILE="$work/state" \
	"$here/hs-keepalived-notify" INSTANCE hs_control MASTER 100
check "notify exit 0" test $? -eq 0
check "notify state file" test "$(cut -d' ' -f1,3 "$work/state")" = "MASTER hs_control"
check "notify log line" has "$work/log" "INSTANCE hs_control is now MASTER (priority 100)"
STUB_LOG="$work/log" LOGGER="$work/bin/logger" HS_KEEPALIVED_STATE_FILE="$work/newdir/state" \
	"$here/hs-keepalived-notify" INSTANCE hs_control BACKUP 100
check "notify creates the state folder" test "$(cut -d' ' -f1 "$work/newdir/state" 2>/dev/null)" = BACKUP
: >"$work/afile"
HS_KEEPALIVED_STATE_FILE="$work/afile/state" LOGGER=true "$here/hs-keepalived-notify" INSTANCE hs_control FAULT 0
check "notify never fails" test $? -eq 0
check "notify default state file" grep -q 'HS_KEEPALIVED_STATE_FILE:-/run/hs-keepalived/state}' "$here/hs-keepalived-notify"

# ---- keepalived -t, when there is one ----
ka=${KEEPALIVED:-$(command -v keepalived 2>/dev/null || true)}
if [ -n "$ka" ] && [ -f "$work/a/keepalived.conf" ]; then
	if "$ka" -t -f "$work/a/keepalived.conf" >"$work/ka.out" 2>&1; then ok; else bad "keepalived -t: $(cat "$work/ka.out")"; fi
else
	echo "note: no keepalived binary; its own syntax check (keepalived -t) is skipped"
fi

echo "$passed passed, $failed failed"
[ $failed -eq 0 ]
