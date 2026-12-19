#!/usr/bin/env bash
# Turns off Spire's quest hot reload on the test server (docs/server/management.md "Spire in step 4", slice M5):
# web-admin.quests.hotReload = false in the server folder's eqemu_config.json. While the script store is on, Spire's
# file edits never load, hs-control's export overwrites them, and every export would make Spire send a
# reloadzonequests. Quests are edited through hs-control (hsctl, the GUI) from here on.
#
#   utils/control/smoke/spire_hot_reload_off.sh [--check]
#
# HSC_CONTAINER: the server container (default hailstorm-server). --check only reports the value. The file is
# rewritten in place with its mode kept (it holds passwords: nothing of it is printed). Spire reads it at start:
# restart the container afterwards (docker compose restart server, from the test-server folder), then run this
# again with --check: Spire must not have written the value back.
set -eu
container=${HSC_CONTAINER:-hailstorm-server}
cfg=/server/eqemu_config.json
# not `// "unset"`: jq's // takes false as missing too
value() { docker exec "$container" jq -r '."web-admin".quests.hotReload | if . == null then "unset" else tostring end' "$cfg"; }

now=$(value)
if [ "${1:-}" = --check ]; then
	[ "$now" = false ] && { echo "PASS Spire quest hot reload is off"; exit 0; }
	echo "FAIL web-admin.quests.hotReload is $now"
	exit 1
fi
if [ "$now" = false ]; then
	echo "Spire quest hot reload is already off"
	exit 0
fi
docker exec "$container" sh -c "umask 077 && jq '.\"web-admin\".quests.hotReload = false' '$cfg' >'$cfg.hotreload.tmp' &&
	test -s '$cfg.hotreload.tmp' && cat '$cfg.hotreload.tmp' >'$cfg' && rm -f '$cfg.hotreload.tmp'"
after=$(value)
[ "$after" = false ] || { echo "FAIL could not set it (it is $after)"; exit 1; }
echo "Spire quest hot reload: $now -> false. Restart the server container, then run: $0 --check"
