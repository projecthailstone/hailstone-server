#!/bin/bash
# Live test of slice N3, guild invitations (docs/server/hailstone-native.md section 6, "Live tests").
# Needs the slice N0 playprobe verbs (guild-invite, guild-wait-invite, guild-answer, expect-guild,
# expect-guild-rank, guild-forge-accept) in the Hailstone client's playprobe.
#
# Usage: guild_invites.sh HOST[:PORT] PASS GUILD USER_A CHAR_A USER_B CHAR_B USER_C CHAR_C
#   A: a GM (status 255), leader of guild GUILD (or a member allowed to invite).
#   B: a GM on another account, in any guild or none (the script leaves it).
#   C: NOT a GM, on a third account, in no guild, last logged out in ZONE_A (it cannot #zone itself).
#   One password for the three test accounts (PASS). Environment: PLAYPROBE (default
#   ../hailstone-client/build/playprobe), EQ_GAME_DIR (the game folder, as playprobe needs), ZONE_A (default
#   qeynos2), ZONE_B (default qeynos), ZONE_C (default qrg). Logs go to LOGS (default /tmp/guild-invites-<time>).
#
# Never commit an address, an account or a password: pass them here.
set -uo pipefail

if [ $# -lt 9 ]; then
  sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
fi
host=$1 pass=$2 guild=$3 user_a=$4 char_a=$5 user_b=$6 char_b=$7 user_c=$8 char_c=$9
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-$here/../../../../hailstone-client/build/playprobe}
zone_a=${ZONE_A:-qeynos2} zone_b=${ZONE_B:-qeynos} zone_c=${ZONE_C:-qrg}
logs=${LOGS:-/tmp/guild-invites-$(date +%Y%m%d-%H%M%S)}
[ -x "$probe" ] || { echo "guild_invites: no playprobe at $probe (set PLAYPROBE)" >&2; exit 2; }
[ -n "${EQ_GAME_DIR:-}" ] || { echo "guild_invites: set EQ_GAME_DIR to the game folder" >&2; exit 2; }
mkdir -p "$logs/quests"

# The scripts with the names filled in.
for f in "$here"/guild_*.quest; do
  sed -e "s/@A@/$char_a/g" -e "s/@B@/$char_b/g" -e "s/@C@/$char_c/g" -e "s/@GUILD@/$guild/g" \
      -e "s/@ZONE_A@/$zone_a/g" -e "s/@ZONE_B@/$zone_b/g" -e "s/@ZONE_C@/$zone_c/g" \
      "$f" > "$logs/quests/$(basename "$f")"
done

play() { # USER CHAR SCRIPT
  timeout 600 "$probe" "$host" "$1" "$pass" --char "$2" --seconds 480 --quest "$logs/quests/$3" \
    > "$logs/${3%.quest}.log" 2>&1
}
summary() {
  local r
  r=$(grep -o 'QUEST SUMMARY: .*' "$logs/${1%.quest}.log" | tail -1)
  echo "${1%.quest}: ${r:-no summary (see $logs/${1%.quest}.log)}"
}

failed=0
echo "== across zones: A in $zone_a invites B in $zone_b"
play "$user_a" "$char_a" guild_invite_a.quest & pa=$!
sleep 5
play "$user_b" "$char_b" guild_invite_b.quest & pb=$!
wait $pa || failed=1
wait $pb || failed=1
summary guild_invite_a.quest
summary guild_invite_b.quest

sleep 30 # the last zone shuts down and saves before the next logins
echo "== forged accepts: C in $zone_a, A beside it"
play "$user_a" "$char_a" guild_forge_helper.quest & pa=$!
sleep 5
play "$user_c" "$char_c" guild_accept_forge.quest & pc=$!
wait $pc || failed=1
wait $pa || failed=1
summary guild_accept_forge.quest
summary guild_forge_helper.quest

echo "logs: $logs"
[ "$failed" = 0 ] && echo "PASS" || echo "FAIL"
exit $failed
