# Sourced by the slice M4b live checks (quest_live.sh, delivery.sh; docs/server/management.md slice 4b). Adds to
# m3_env.sh (sourced first; its settings apply):
#
#   HSC_URL        hs-control as the host reaches it (default http://127.0.0.1:3005), for the developer's first login
#   HSC_STATE      auth.sh's owner file (default ~/.config/hsctl-smoke/owner: name, password, TOTP secret)
#   HSC_DEV_STATE  the content developer made here once and reused (default ~/.config/hsctl-smoke/developer)
#   M4B_ZONE       the zone the probe plays in (default qeynos2)
#   M4B_PATH       the probe script's path in quest_scripts (default hs_control/probe_player.lua): a player script
#                  for M4B_ZONE, version 0 (place <zone>/v0/player.lua; nothing else may attach there)
#
# The content developer (probe_m4b_dev) is made with the owner's login session the first time (hsctl admin add,
# then its first login: TOTP enrollment with oathtool and the password change), and gets a 1 h API token from
# `hs-control admin:token` every run. Needs curl, jq and oathtool on the host.

. "$(cd "$(dirname "$0")" && pwd)/m3_env.sh"

url=${HSC_URL:-http://127.0.0.1:3005}
zone=${M4B_ZONE:-qeynos2}
probe_path=${M4B_PATH:-hs_control/probe_player.lua}
owner_state=${HSC_STATE:-$HOME/.config/hsctl-smoke/owner}
dev_state=${HSC_DEV_STATE:-$HOME/.config/hsctl-smoke/developer}

for tool in curl oathtool; do
	command -v "$tool" >/dev/null || { echo "FAIL $tool is not installed on this host"; exit 1; }
done

# api METHOD PATH [JSON] [curl args...]: sets $status and $body (as auth.sh)
api() {
	local method=$1 path=$2 data=${3:-}
	shift 3 2>/dev/null || shift $#
	[[ $path == auth/login || $path == auth/totp ]] && sleep 0.3
	local args=(-s -o "$work/api_body" -w '%{http_code}' -X "$method" "$@")
	[[ -n $data ]] && args+=(-H 'Content-Type: application/json' --data-binary "$data")
	status=$(curl "${args[@]}" "$url/api/v1/$path")
	body=$(cat "$work/api_body" 2>/dev/null)
}
j() { jq -r "$1" <<<"$body"; }
totp() { oathtool --totp -b -N "@$(( ($(date +%s) / 30 + ${2:-0}) * 30 ))" "$1"; }

# The developer's token (made once, see above).
dev=probe_m4b_dev
if [[ ! -f $dev_state ]]; then
	[[ -f $owner_state ]] || { echo "FAIL no owner state $owner_state (run auth.sh first)"; exit 1; }
	read -r o_name o_pw o_secret <"$owner_state"
	api POST auth/login "$(jq -nc --arg n "$o_name" --arg p "$o_pw" '{name:$n,password:$p}')"
	ticket=$(j .ticket)
	# a fresh step: auth.sh may have used the current one
	sleep $(( 31 - $(date +%s) % 30 ))
	api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(totp "$o_secret")" '{ticket:$t,code:$c}')"
	owner_session=$(j .token)
	[[ $status == 200 && -n $owner_session ]] || { echo "FAIL owner login for the developer account: $status $body"; exit 1; }
	api POST admins "$(jq -nc --arg n "$dev" '{name:$n,role:"content_developer"}')" -H "Authorization: Bearer $owner_session"
	dev_tmp=$(j .temporary_password)
	[[ $status == 201 || $status == 200 ]] && [[ -n $dev_tmp && $dev_tmp != null ]] ||
		{ echo "FAIL creating $dev: $status $body"; exit 1; }
	api POST auth/login "$(jq -nc --arg n "$dev" --arg p "$dev_tmp" '{name:$n,password:$p}')"
	dev_secret=$(j .secret) ticket=$(j .ticket)
	api POST auth/totp "$(jq -nc --arg t "$ticket" --arg c "$(totp "$dev_secret")" '{ticket:$t,code:$c}')"
	dev_session=$(j .token)
	dev_pw="m4b-$(head -c 12 /dev/urandom | base64 | tr -d '/+=')"
	api POST auth/password "$(jq -nc --arg o "$dev_tmp" --arg n "$dev_pw" '{old:$o,new:$n}')" -H "Authorization: Bearer $dev_session"
	[[ $status == 200 ]] || { echo "FAIL $dev's first login: $status $body"; exit 1; }
	mkdir -p "$(dirname "$dev_state")"
	(umask 077; echo "$dev $dev_pw $dev_secret" >"$dev_state")
	echo "made the content developer $dev (kept in $dev_state)"
fi
read -r dev _ <"$dev_state"
dev_token=$(docker exec "$container" /server/bin/hs-control admin:token "$dev" --expires 1h --name m4b-smoke 2>/dev/null |
	sed -n 's/^Token: //p')
[ -n "$dev_token" ] || { echo "FAIL no API token for $dev"; exit 1; }

# hsctl as the developer (hsctl, from m3_env.sh, is the owner)
hsctl_dev() { docker exec -i -e HSCTL_TOKEN="$dev_token" "$container" /server/bin/hsctl --url "http://$bridge:3010" "$@"; }

# put_file NAME TEXT: a file in the container for hsctl to read (under /tmp)
put_file() { printf '%s' "$2" | docker exec -i "$container" sh -c "cat >/tmp/m4b_$1"; }

# script_body TEXT: the probe script, a version-0 player script for $zone answering "controltest" with TEXT
script_body() {
	cat <<EOF
-- hs-control live test (utils/control/smoke, slice M4b): removed again by the test
quest.player({zone = "$zone", version = 0}, {
	say = function(e)
		if e.message:find("controltest") then
			e.self:Message(15, "$1")
		end
	end,
})
EOF
}

# The id of a change set a JSON answer names (publish answers carry "id")
cs_id() { jq -r '.id // empty' 2>/dev/null; }

# cs_field ID FIELD: one field of hsctl cs show
cs_field() { hsctl --json cs show "$1" 2>/dev/null | jq -r ".$2"; }

# wait_live ID...: waits up to 30 s for every named change set to be live_state live
wait_live() {
	local end=$(($(date +%s) + 30)) id
	while [ "$(date +%s)" -lt "$end" ]; do
		local all=1
		for id in "$@"; do [ "$(cs_field "$id" live_state)" = live ] || all=0; done
		[ $all = 1 ] && return 0
		sleep 1
	done
	return 1
}

# restart_control: stops hs-control; the container's restart loop starts it again in 5 s (skeleton.sh). Waits up to
# 60 s for its API and for world's hello.
restart_control() {
	docker exec "$container" pkill -x hs-control
	sleep 6
	local end=$(($(date +%s) + 60))
	while [ "$(date +%s)" -lt "$end" ]; do
		[ "$(hsctl --json status 2>/dev/null | jq -r '.world.connected')" = true ] && return 0
		sleep 1
	done
	return 1
}

# set_hold true|false: control.debug_hold_delivery in /server/hailstorm.json (a copy of the file is kept once in
# hailstorm.json.m4b-backup and put back by restore_hold)
set_hold() {
	docker exec "$container" sh -c '[ -f /server/hailstorm.json.m4b-backup ] || cp /server/hailstorm.json /server/hailstorm.json.m4b-backup'
	docker exec "$container" cat /server/hailstorm.json | jq ".control.debug_hold_delivery = $1" >"$work/hailstorm.json" &&
		docker exec -i "$container" sh -c 'cat >/server/hailstorm.json' <"$work/hailstorm.json"
}
restore_hold() {
	docker exec "$container" sh -c '[ -f /server/hailstorm.json.m4b-backup ] &&
		cat /server/hailstorm.json.m4b-backup >/server/hailstorm.json && rm /server/hailstorm.json.m4b-backup'
}

# quest_file NAME: the probe quest with the zone filled in
quest_file() { sed "s/@ZONE@/$zone/g" "$smoke_dir/$1" >"$work/$1"; echo "$work/$1"; }
