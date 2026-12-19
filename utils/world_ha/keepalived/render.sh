#!/bin/sh
# Renders the keepalived files for one Hailstorm control machine (docs/server/runbook-world-ha.md; slice W5-10).
#
#   utils/world_ha/keepalived/render.sh ENV_FILE OUT_DIR
#
# ENV_FILE is a copy of keepalived.env.example with this machine's values (KEY=VALUE lines, read, never run). OUT_DIR
# gets:
#   keepalived.conf          -> /etc/keepalived/keepalived.conf (or the keepalived container's)
#   hs-leader-check          -> CHECK_SCRIPT (mode 0755, owned by root, its folder writable by root only)
#   hs-keepalived-notify     -> NOTIFY_SCRIPT (likewise)
#   leader-check.env         -> /etc/keepalived/leader-check.env (the check's settings)
#   compose-keepalived.yml   the keepalived service for the control stack (only for the container way)
#   hs-vip-cleanup.conf      -> /etc/systemd/system/keepalived.service.d/ (keepalived on the host): removes a floating
#                               address left by a keepalived that was SIGKILLed, before keepalived starts
# Every value is checked first; nothing is written when one is wrong (exit 1), and a template placeholder left over
# is an error too. Exit 2: usage.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ $# -eq 2 ] || { sed -n '2,15p' "$0" >&2; exit 2; }
env_file=$1
out=$2
[ -r "$env_file" ] || { echo "render.sh: cannot read $env_file" >&2; exit 2; }

keys="NODE_NAME INTERFACE VIP VRID PRIORITY UNICAST_SRC UNICAST_PEERS SCRIPT_USER CHECK_SCRIPT NOTIFY_SCRIPT
HS_CONTROL_CONTAINER HS_NODE_BIN HS_SERVER_DIR HS_LEADER_CHECK_ARGS HS_LEADER_CHECK_TIMEOUT
KEEPALIVED_IMAGE CONTROL_SERVICE SERVER_DIR"
for k in $keys; do unset "$k" 2>/dev/null || true; done
# defaults for the optional keys
UNICAST_SRC= UNICAST_PEERS= SCRIPT_USER=root CHECK_SCRIPT=/etc/keepalived/hs-leader-check
NOTIFY_SCRIPT=/etc/keepalived/hs-keepalived-notify HS_CONTROL_CONTAINER= HS_NODE_BIN=/server/bin/hs-node
HS_SERVER_DIR=/server HS_LEADER_CHECK_ARGS= HS_LEADER_CHECK_TIMEOUT=2 KEEPALIVED_IMAGE=hailstorm-keepalived:24.04
CONTROL_SERVICE=control SERVER_DIR=/srv/hailstorm/server PRIORITY=100

errors=0
err() { echo "render.sh: $*" >&2; errors=$((errors + 1)); }
lineno=0
while IFS= read -r line || [ -n "$line" ]; do
	lineno=$((lineno + 1))
	trimmed=$(printf '%s' "$line" | sed 's/^[ \t]*//; s/[ \t]*$//')
	case $trimmed in '' | '#'*) continue ;; esac
	case $trimmed in *=*) ;; *) err "$env_file:$lineno: not KEY=VALUE"; continue ;; esac
	key=${trimmed%%=*}
	value=${trimmed#*=}
	case $value in \"*\") value=${value#\"}; value=${value%\"} ;; \'*\') value=${value#\'}; value=${value%\'} ;; esac
	known=0
	for k in $keys; do [ "$k" = "$key" ] && known=1; done
	[ $known = 1 ] || { err "$env_file:$lineno: unknown key $key"; continue; }
	eval "$key=\$value"
done <"$env_file"

# ---- checks ----
matches() { [ "$(printf '%s\n' "$1" | wc -l)" -eq 1 ] && printf '%s\n' "$1" | grep -Eq "^($2)\$"; }
octet='(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])'
ipv4="$octet\\.$octet\\.$octet\\.$octet"
num_in() { matches "$1" '[0-9]{1,5}' && [ "$1" -ge "$2" ] && [ "$1" -le "$3" ]; }

[ -n "${NODE_NAME:-}" ] && matches "$NODE_NAME" '[A-Za-z0-9._-]{1,64}' || err "NODE_NAME must be 1-64 letters, digits, '.', '_', '-'"
[ -n "${INTERFACE:-}" ] && matches "$INTERFACE" '[A-Za-z0-9._@-]{1,15}' || err "INTERFACE must be an interface name (1-15 characters)"
if [ -n "${VIP:-}" ] && matches "$VIP" "$ipv4/[0-9]{1,2}"; then
	num_in "${VIP#*/}" 1 32 || err "VIP's prefix must be 1-32"
else
	err "VIP must be an IPv4 address with its prefix, e.g. 192.0.2.30/24"
fi
[ -n "${VRID:-}" ] && num_in "$VRID" 1 255 || err "VRID must be 1-255"
num_in "$PRIORITY" 1 254 || err "PRIORITY must be 1-254"
if [ -n "$UNICAST_SRC$UNICAST_PEERS" ]; then
	matches "$UNICAST_SRC" "$ipv4" || err "UNICAST_SRC must be this machine's IPv4 address (with UNICAST_PEERS)"
	[ -n "$UNICAST_PEERS" ] || err "UNICAST_PEERS must name the other control machines (with UNICAST_SRC)"
	for p in $UNICAST_PEERS; do
		matches "$p" "$ipv4" || err "UNICAST_PEERS: $p is not an IPv4 address"
		[ "$p" != "$UNICAST_SRC" ] || err "UNICAST_PEERS must not hold this machine's own address $p"
	done
fi
matches "$SCRIPT_USER" '[a-z_][a-z0-9_-]{0,31}' || err "SCRIPT_USER must be a user name"
for v in CHECK_SCRIPT NOTIFY_SCRIPT HS_NODE_BIN HS_SERVER_DIR SERVER_DIR; do
	eval "val=\$$v"
	matches "$val" '/[A-Za-z0-9._/+-]*' || err "$v must be an absolute path without spaces or quotes"
done
[ -z "$HS_CONTROL_CONTAINER" ] || matches "$HS_CONTROL_CONTAINER" '[A-Za-z0-9][A-Za-z0-9_.-]{0,127}' ||
	err "HS_CONTROL_CONTAINER must be a container name"
matches "$HS_LEADER_CHECK_ARGS" '[A-Za-z0-9 ._:/=,-]*' ||
	err "HS_LEADER_CHECK_ARGS may hold only letters, digits, spaces and . _ : / = , -"
num_in "$HS_LEADER_CHECK_TIMEOUT" 1 60 || err "HS_LEADER_CHECK_TIMEOUT must be 1-60 seconds"
matches "$KEEPALIVED_IMAGE" '[A-Za-z0-9][A-Za-z0-9_./:@-]*' || err "KEEPALIVED_IMAGE must be an image name"
matches "$CONTROL_SERVICE" '[A-Za-z0-9][A-Za-z0-9_.-]*' || err "CONTROL_SERVICE must be a compose service name"
[ $errors -eq 0 ] || { echo "render.sh: $errors error(s); nothing written" >&2; exit 1; }

# ---- render ----
if [ -n "$UNICAST_SRC" ]; then
	UNICAST_BLOCK="    unicast_src_ip $UNICAST_SRC
    unicast_peer {"
	for p in $UNICAST_PEERS; do
		UNICAST_BLOCK="$UNICAST_BLOCK
        $p"
	done
	UNICAST_BLOCK="$UNICAST_BLOCK
    }"
else
	UNICAST_BLOCK="    # multicast VRRP (224.0.0.18); set UNICAST_SRC and UNICAST_PEERS for unicast"
fi
# The address's label "<interface>:hs" must fit IFNAMSIZ (15 characters) and start with the interface's name, so
# interfaces with names over 12 characters (enx<mac>, br-<id>) get the address without a label.
if [ ${#INTERFACE} -le 12 ]; then
	VIP_LABEL=" label $INTERFACE:hs"
else
	VIP_LABEL=
	echo "render.sh: note: INTERFACE $INTERFACE is over 12 characters: the address gets no label" >&2
fi
ENV_FILE=$(basename "$env_file")
export NODE_NAME INTERFACE VIP VRID PRIORITY SCRIPT_USER CHECK_SCRIPT NOTIFY_SCRIPT UNICAST_BLOCK ENV_FILE \
	KEEPALIVED_IMAGE CONTROL_SERVICE SERVER_DIR VIP_LABEL

fill() { # template -> stdout; @NAME@ from the environment
	awk '{
		line = $0; out = ""
		while (match(line, /@[A-Z_]+@/)) {
			name = substr(line, RSTART + 1, RLENGTH - 2)
			if (name in ENVIRON) { out = out substr(line, 1, RSTART - 1) ENVIRON[name] }
			else { out = out substr(line, 1, RSTART + RLENGTH - 1) }
			line = substr(line, RSTART + RLENGTH)
		}
		print out line
	}' "$1"
}

mkdir -p "$out"
tmp=$(mktemp -d "$out/.render.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fill "$here/keepalived.conf.in" >"$tmp/keepalived.conf"
fill "$here/compose-keepalived.yml.in" >"$tmp/compose-keepalived.yml"
fill "$here/hs-vip-cleanup.conf.in" >"$tmp/hs-vip-cleanup.conf"
{
	echo "# hs-leader-check's settings for $NODE_NAME (rendered from $ENV_FILE)"
	echo "HS_CONTROL_CONTAINER=$HS_CONTROL_CONTAINER"
	echo "HS_NODE_BIN=$HS_NODE_BIN"
	echo "HS_SERVER_DIR=$HS_SERVER_DIR"
	echo "HS_LEADER_CHECK_ARGS=$HS_LEADER_CHECK_ARGS"
	echo "HS_LEADER_CHECK_TIMEOUT=$HS_LEADER_CHECK_TIMEOUT"
} >"$tmp/leader-check.env"
cp "$here/hs-leader-check" "$here/hs-keepalived-notify" "$tmp/"
chmod 0755 "$tmp/hs-leader-check" "$tmp/hs-keepalived-notify"
chmod 0644 "$tmp/keepalived.conf" "$tmp/compose-keepalived.yml" "$tmp/leader-check.env" "$tmp/hs-vip-cleanup.conf"
if left=$(grep -n '@[A-Z_]*@' "$tmp/keepalived.conf" "$tmp/compose-keepalived.yml" "$tmp/hs-vip-cleanup.conf"); then
	echo "render.sh: placeholders left:" >&2
	echo "$left" >&2
	exit 1
fi
for f in keepalived.conf compose-keepalived.yml hs-vip-cleanup.conf leader-check.env hs-leader-check hs-keepalived-notify; do
	mv -f "$tmp/$f" "$out/$f"
done
echo "rendered $NODE_NAME into $out"
