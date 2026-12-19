#!/usr/bin/env bash
# hs-control slice M4b live checks, quests (docs/server/management.md slice 4b): scripts published through change
# sets go live in every zone without a reload by hand; the Lua and header checks refuse bad scripts; a stale base
# is a conflict; the review rule holds for scripts (a content developer cannot draft them, step4-plan.md answer 34).
#
#   MARIADB='...' PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/control/smoke/quest_live.sh HOST[:PORT] USER PASS CHAR
#
# Settings: m3_env.sh and m4b_env.sh (M4B_ZONE, M4B_PATH). Run auth.sh once first (the owner). Takes about 3 minutes.
# Checks:
#   1. world connected; nothing stored at M4B_PATH; `hsctl quests check` of v1 passes (a warning at most);
#   2. `quests check` refuses a syntax error (with its line) and a header taking v1's place from another path
#      once v1 is stored; the content developer cannot put a script (403);
#   3. v1 published (change set A, `hsctl quests put`), live_state goes live; the probe hears "Control test one";
#   4. at marker 1: v2 published (B); the probe hears "Control test two" after the zones reload;
#   5. at marker 2: `hsctl cs revert B` (C), `hsctl cs publish C`; the probe hears "Control test one" again;
#   6. a stale draft: D drafted from the current script, E published over it, D's publish is a conflict (409, D
#      failed); `quests edit` while another publish lands (an $EDITOR that publishes v1 as F, then edits): 409,
#      the script holds F's v1, v2 put back (G); a syntax error put and published is refused (422, failed); a
#      header collision too;
#   7. audit: changeset.publish rows by the owner name A, B and C with their content versions;
#   8. revert A and publish it: the script is gone (quests cat: 404); A, B, C and the clean-up live.
set -u
[ $# -eq 4 ] || { sed -n '5,9p' "$0"; exit 2; }
. "$(cd "$(dirname "$0")" && pwd)/m4b_env.sh"
host=$1 user=$2 passwd=$3 char=$4

# 1. the link and a clean start
status=$(hsctl --json status 2>&1)
[ "$(echo "$status" | jq -r '.world.connected' 2>/dev/null)" = true ] && pass "world connected" ||
	{ fail "world not connected to hs-control: $status"; exit 1; }
if hsctl quests cat "$probe_path" >/dev/null 2>&1; then
	fail "$probe_path is already stored (an earlier run?): remove it with hsctl quests rm $probe_path"
	exit 1
fi
put_file v1.lua "$(script_body "Control test one")"
put_file v2.lua "$(script_body "Control test two")"
put_file bad.lua "$(printf 'quest.player({zone = "%s", version = 0}, {\n  say = function(e)\n    if then\n  end,\n})\n' "$zone")"
out=$(hsctl --json quests check /tmp/m4b_v1.lua --as "$probe_path" 2>&1)
if echo "$out" | jq -e --arg p "$zone/v0/player.lua" '.ok == true and .attach == $p' >/dev/null 2>&1; then
	pass "quests check v1: ok, attaches to $zone/v0/player.lua"
else
	fail "quests check v1: $out (another script on $zone/v0/player.lua? utils/quests/smoke/probe.py remove)"
	exit 1
fi

# 2. checks that refuse
out=$(hsctl --json quests check /tmp/m4b_bad.lua --as "$probe_path" 2>&1)
echo "$out" | jq -e '.ok == false and ([.problems[] | select(.kind == "syntax" and .line == 3)] | length) == 1' >/dev/null 2>&1 &&
	pass "a syntax error refused, line 3" || fail "syntax check: $out"
out=$(hsctl_dev quests put "$probe_path" /tmp/m4b_v1.lua -m "dev script" 2>&1)
[[ $? == 1 && $out == *"403"* ]] && pass "a content developer cannot draft a script (403)" || fail "developer put: $out"
dev_cs=$(echo "$out" | sed -n 's/^Change set \([0-9]*\) is left.*/\1/p')
[ -n "$dev_cs" ] && hsctl_dev cs abandon "$dev_cs" >/dev/null 2>&1

# 3. v1, then the probe
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v1.lua -m "probe v1" 2>&1)
A=$(echo "$out" | cs_id)
[ -n "$A" ] && pass "v1 published: change set $A, version $(echo "$out" | jq -r .version)" || { fail "v1: $out"; exit 1; }
wait_live "$A" && pass "change set $A live" || fail "change set $A not live: $(cs_field "$A" live_state)"
out=$(hsctl --json quests check /tmp/m4b_v2.lua --as "elsewhere/probe_copy.lua" 2>&1)
echo "$out" | jq -e '.ok == false and ([.problems[] | select(.kind == "header" and .error)] | length) == 1' >/dev/null 2>&1 &&
	pass "a second script on v1's place refused (new collision)" || fail "collision check: $out"

start_probe quest_live "$(quest_file quest_live.quest)" "$host" "$user" "$passwd" "$char"
if wait_marker quest_live 'QUEST PASS \[[0-9]*\]: chat "Control test one"' 120; then
	out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v2.lua -m "probe v2" 2>&1)
	B=$(echo "$out" | cs_id)
	[ -n "$B" ] && pass "v2 published: change set $B" || fail "v2: $out"
else
	fail "quest_live: v1 never answered"
fi
if [ -n "${B:-}" ] && wait_marker quest_live 'QUEST PASS \[[0-9]*\]: chat "Control test two"' 90; then
	out=$(hsctl --json cs revert "$B" 2>&1)
	C=$(echo "$out" | cs_id)
	out=$(hsctl --json cs publish "$C" 2>&1)
	[ -n "$C" ] && [ "$(echo "$out" | jq -r .state)" = published ] && pass "revert of $B published: change set $C" ||
		fail "revert of $B: $out"
fi
finish_probe quest_live

# 6. a stale draft, a syntax error, a collision
out=$(hsctl --json cs new "stale draft" 2>&1); D=$(echo "$out" | cs_id)
hsctl quests put "$probe_path" /tmp/m4b_v2.lua --draft "$D" >/dev/null 2>&1
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v2.lua -m "over the draft" 2>&1); E=$(echo "$out" | cs_id)
out=$(hsctl cs publish "$D" 2>&1)
[[ $? == 1 && $out == *"409 conflict"* && $out == *"changed since it was drafted"* ]] &&
	[ "$(cs_field "$D" state)" = failed ] && pass "a stale draft is a conflict (409), change set $D failed" ||
	fail "stale draft: $out"
hsctl cs abandon "$D" >/dev/null 2>&1
# the editor publishes v1 over the script hsctl read (v2) before it saves
printf '%s\n' '#!/bin/sh' \
	'/server/bin/hsctl --url "$M4B_URL" --json quests put "$M4B_PROBE" /tmp/m4b_v1.lua -m "published during an edit" >/tmp/m4b_race_out 2>&1' \
	'printf "%s\n-- edited\n" "$(cat /tmp/m4b_v2.lua)" >"$1"' |
	docker exec -i "$container" sh -c 'cat >/tmp/m4b_race_editor.sh && chmod 755 /tmp/m4b_race_editor.sh'
out=$(docker exec -i -e HSCTL_TOKEN="$token" -e EDITOR=/tmp/m4b_race_editor.sh -e M4B_URL="http://$bridge:3010" \
	-e M4B_PROBE="$probe_path" "$container" /server/bin/hsctl --url "http://$bridge:3010" quests edit "$probe_path" -m "race" 2>&1)
F=$(docker exec "$container" cat /tmp/m4b_race_out 2>/dev/null | cs_id)
race=$(echo "$out" | sed -n 's/^Change set \([0-9]*\) is left.*/\1/p')
[[ $out == *"409 conflict"* && $out == *"changed since it was read"* ]] && [ -n "$F" ] &&
	[ "$(hsctl quests cat "$probe_path" 2>/dev/null)" = "$(script_body "Control test one")" ] &&
	pass "quests edit over a publish made meanwhile is a conflict (409); F=$F kept" || fail "edit race: $out (F=$F)"
[ -n "$race" ] && hsctl cs abandon "$race" >/dev/null 2>&1
out=$(hsctl --json quests put "$probe_path" /tmp/m4b_v2.lua -m "v2 back after the edit race" 2>&1); G=$(echo "$out" | cs_id)
[ -n "$G" ] || fail "putting v2 back: $out"
docker exec "$container" rm -f /tmp/m4b_race_editor.sh /tmp/m4b_race_out
out=$(hsctl quests put "$probe_path" /tmp/m4b_bad.lua -m "syntax error" 2>&1)
bad=$(echo "$out" | sed -n 's/^Change set \([0-9]*\) is left.*/\1/p')
[[ $out == *"422 check_failed"* ]] && [ -n "$bad" ] && [ "$(cs_field "$bad" state)" = failed ] &&
	pass "a syntax error is not published (422), change set $bad failed" || fail "syntax publish: $out"
[ -n "$bad" ] && hsctl cs abandon "$bad" >/dev/null 2>&1
out=$(hsctl quests put "elsewhere/probe_copy.lua" /tmp/m4b_v1.lua -m "collision" 2>&1)
col=$(echo "$out" | sed -n 's/^Change set \([0-9]*\) is left.*/\1/p')
[[ $out == *"422 check_failed"* && $out == *"attach to $zone/v0/player.lua"* ]] &&
	pass "a header collision is not published (422)" || fail "collision publish: $out"
[ -n "$col" ] && hsctl cs abandon "$col" >/dev/null 2>&1

# 7. audit
sleep 1
rows=$(hsctl --json audit --action changeset.publish --since 15m --limit 20 2>/dev/null)
for id in ${A:-} ${B:-} ${C:-}; do
	if echo "$rows" | jq -e --arg o "$owner" --argjson id "$id" \
		'[.items[] | select(.changeset_id == $id and .admin_name == $o and .content_version != null)] | length == 1' \
		>/dev/null 2>&1; then
		pass "audit: changeset.publish of $id by $owner"
	else
		fail "audit row of change set $id: $(echo "$rows" | jq -c --argjson id "$id" '[.items[] | select(.changeset_id == $id)]')"
	fi
done

# 8. clean up: revert A (deletes the script), the later ones are over it; everything live
out=$(hsctl --json cs revert "${E:-$A}" 2>&1); R=$(echo "$out" | cs_id)
[ -n "$R" ] && hsctl cs publish "$R" >/dev/null 2>&1
out=$(hsctl --json cs revert "$A" 2>&1); R2=$(echo "$out" | cs_id)
# A's revert deletes the script, whose base is v1's hash: after E's revert it holds v1 again
out=$(hsctl cs publish "$R2" 2>&1)
if hsctl quests cat "$probe_path" >/dev/null 2>&1; then
	fail "clean-up: $probe_path still stored ($out); remove it with hsctl quests rm $probe_path"
else
	pass "clean-up: $probe_path removed (change sets $R, $R2)"
fi
wait_live ${A:-} ${B:-} ${C:-} ${E:-} ${F:-} ${G:-} ${R:-} ${R2:-} && pass "every published change set is live" ||
	fail "not live: $(for id in ${A:-} ${B:-} ${C:-} ${E:-} ${F:-} ${G:-} ${R:-} ${R2:-}; do echo -n "$id=$(cs_field "$id" live_state) "; done)"

exit $failed
