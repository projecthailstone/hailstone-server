#!/usr/bin/env bash
# Step 5 slice W5-0, live run (docs/server/world-ha.md 1.8, "Accounts and characters"): makes the eight throwaway
# accounts and characters that w5_0_scenario.sh and w5_0_world_restart.sh need, puts them in place, and removes them
# again afterwards. Run on the Docker host of the test server, from the repository (it reads common/ for cleanup).
#
#   utils/world_ha/w5_0_setup.sh accounts   # eight login accounts (loginserver login-user:create), random passwords
#                                           # written to the secrets file, never printed
#   utils/world_ha/w5_0_setup.sh chars      # one playprobe --create login each: the world account row and a human
#                                           # warrior; needs EQ_GAME_DIR (and PLAYPROBE unless playprobe is on PATH)
#   utils/world_ha/w5_0_setup.sh prepare    # w5_0_setup.sql: GM status, places, the trader's satchel, the seller's
#                                           # item, the guild member. The characters must be offline
#   utils/world_ha/w5_0_setup.sh check      # read only: prints what the setup still lacks (nothing: ready)
#   utils/world_ha/w5_0_setup.sh all        # accounts, chars, prepare, check
#   utils/world_ha/w5_0_setup.sh show       # names, zones and items (no passwords)
#   utils/world_ha/w5_0_setup.sh cleanup [--dry-run]  # deletes the characters (the tables Database::DeleteCharacter
#                                           # covers, each by its character column, hard), the accounts, the login
#                                           # accounts, what the test sale added to merchantlist_temp (against
#                                           # prepare's snapshot), the guild if this script made it, then the
#                                           # secrets file
#
# prepare and cleanup wait until no character can still be link-dead in a zone (Zone:ClientLinkdeadMS plus a margin
# after the newest probe log was written; w5_0_scenario.sh stop kills the probes, which then do not camp).
#   utils/world_ha/w5_0_setup.sh self-test  # the pure parts and a prepare/cleanup against a fake database
#
# The secrets file (W50_SECRETS, default ~/.config/hailstorm-w5_0/w50.env, mode 600) holds W50_HOST, the eight
# W50_<ROLE>='account:password:Character' specs w5_0_scenario.sh reads, W50_SELL_ITEM, W50_CLOCK_ZONE and what cleanup
# needs. Use it with:  set -a; . ~/.config/hailstorm-w5_0/w50.env; set +a
#
# Roles: leader member trader seller guild new_a new_b clock. Accounts are <W50_ACCOUNT_PREFIX><role> (default
# w50leader, w50newa, ...), characters <W50_CHAR_PREFIX><role> (default Wfzleader, Wfznewa, ...). leader, member and
# clock get status 255.
#
# Settings (environment; a value in the secrets file is used when the variable is unset):
#   W50_HOST          login address for playprobe (default 127.0.0.1:5999)
#   W50_CONTAINER     the server container (default hailstorm-server)
#   MARIADB           the client command for the player database, as in w5_0_world_restart.sh
#   W50_CONTENT_DB    schema of items, zone, spawn2, npc_types, merchantlist (default: the player database)
#   W50_RUNTIME_DB    schema of merchantlist_temp (default as w5_0_world_restart.sh finds it)
#   W50_LEADER_ZONE   the leader's zone (default qeytoqrg); W50_MEMBER_ZONE the member's (default qeynos)
#   W50_SELL_ZONE     the seller's zone, which needs a merchant (default qeynos2)
#   W50_SELL_ITEM     name of the item the seller sells (default Bone Chips)
#   W50_CLOCK_ZONE    the zone the clock character #zones into after the restart (default qrg); it must not be
#                     running when world is killed, and no other role may use it
#   W50_GUILD_ID      the guild the guild character joins (default: the lowest guild id; one is made if none)
#   W50_OFFLINE_WAIT  seconds after the last chars login before the step returns (default 20)
#   W50_SETUP_LOGS    playprobe logs of the chars step (default /tmp/w5_0_setup)
#   W50_PROBES        w5_0_scenario.sh's probe logs (default /tmp/w5_0_probes), read for the link-dead wait
#   W50_SETTLE_MARGIN seconds added to Zone:ClientLinkdeadMS for that wait (default 60)
#   W50_SETTLE_MAX    the longest wait; a longer one refuses instead (default 600)
set -u

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../.." && pwd)
container=${W50_CONTAINER:-hailstorm-server}
secrets=${W50_SECRETS:-$HOME/.config/hailstorm-w5_0/w50.env}
roles="leader member trader seller guild new_a new_b clock"
gm_roles="leader member clock"

# ---------------------------------------------------------------------------------------------------------------
# Pure helpers (self-test covers them)

role_var() { echo "W50_$(echo "$1" | tr '[:lower:]' '[:upper:]')"; }
acct_name() { echo "${W50_ACCOUNT_PREFIX:-w50}$(echo "$1" | tr -d _)"; }
char_name() { echo "${W50_CHAR_PREFIX:-Wfz}$(echo "$1" | tr -d _)"; }
# EQ character names: a capital, then lower-case letters only, 4-15 in all
valid_char_name() { [[ $1 =~ ^[A-Z][a-z]{3,14}$ ]]; }
gen_password() { LC_ALL=C tr -dc 'A-Za-z0-9' </dev/urandom 2>/dev/null | head -c 20; }
spec_user() { echo "${1%%:*}"; }
spec_char() { local s=${1#*:}; echo "${s#*:}"; }
# general slot 23-32 -> the first slot of its bag's contents (EQ::invbag::GENERAL_BAGS_BEGIN 4010, 200 per bag)
bag_first() { echo $((4010 + ($1 - 23) * 200)); }
# a SQL string literal
sq() { printf "'%s'" "$(printf '%s' "$1" | sed "s/\\\\/\\\\\\\\/g; s/'/''/g")"; }
# words -> 'a','b'
sq_list() { local w out=; for w in "$@"; do out="$out${out:+,}$(sq "$w")"; done; echo "$out"; }
# words -> 1,2,3
csv() { echo "$*" | tr -s ' \n' ',' | sed 's/^,//; s/,$//'; }

# render FILE KEY VALUE...: FILE with every @KEY@ replaced (values are taken literally)
render() {
	local file=$1
	shift
	awk 'BEGIN {
			for (i = 1; i < ARGC; i += 2) { k[++n] = "@" ARGV[i] "@"; v[n] = ARGV[i + 1] }
			ARGC = 1
		}
		{
			line = $0
			for (j = 1; j <= n; j++) {
				out = ""
				while ((p = index(line, k[j])) > 0) { out = out substr(line, 1, p - 1) v[j]; line = substr(line, p + length(k[j])) }
				line = out line
			}
			print line
		}' "$@" <"$file"
}
# placeholders left in TEXT (stdin), one per line
unfilled() { grep -o '@[A-Z_]*@' | sort -u; }

# char_tables SCHEMA_H: "table<TAB>column" for each of DatabaseSchema::GetCharacterTables(), with the character's
# column where the list names another one: character_corpses.id is the corpse's and instance_list_player.id the
# instance's (both have the character in charid), so those two are mapped to charid. guilds.id (the guild's) and
# character_parcels_containers.id (the container's) have no character column and are left out; cleanup_sql removes
# the containers by their parcel. upstream's DeleteCharacter deletes by the listed column, which is why cleanup does not
# call it.
char_tables() {
	awk '/GetCharacterTables\(\)/ { f = 1 } f && /^\t*};/ { exit } f' "$1" |
		sed -n 's/.*{"\([a-z0-9_]*\)", *"\([A-Za-z0-9_]*\)"}.*/\1\t\2/p' |
		awk -F'\t' -v OFS='\t' '
			$1 == "guilds" || $1 == "character_parcels_containers" { next }
			($1 == "character_corpses" || $1 == "instance_list_player") && $2 == "id" { $2 = "charid" }
			{ print }'
}
# id_suspects COLUMNS_TSV TABLES_TSV: the tables of TABLES_TSV deleted by `id` that also have a character column
# (charid, char_id, character_id) in the information_schema dump, one per line. Such an id is not the character's;
# cleanup refuses while there is one (a new table in GetCharacterTables that char_tables does not know yet).
id_suspects() {
	awk -F'\t' 'FILENAME == ARGV[1] { if ($3 == "charid" || $3 == "char_id" || $3 == "character_id") c[$2] = 1; next }
		$2 == "id" && ($1 in c) { print $1 }' "$1" "$2" | sort -u
}
# what Database::DeleteCharacter deletes besides GetCharacterTables (common/database.cpp), and the rows of the
# scenario's groups, raids and bazaar that are keyed by character
extra_char_tables() {
	printf '%s\tcharacter_id\n' character_shroud_state character_shroud_stash_inventory character_shroud_stash_skills \
		character_shroud_stash_aa character_shroud_bank character_shroud_unlocks shared_task_monster_assignments \
		fellowship_member
	printf 'raid_members\tcharid\nbuyer\tchar_id\n'
}
account_tables() { printf 'account_flags\tp_accid\naccount_ip\taccid\naccount_rewards\taccount_id\nsharedbank\taccount_id\ndata_buckets\taccount_id\n'; }

# resolve COLUMNS_TSV TABLE COLUMN SCHEMA...: `schema`.`table` of the first SCHEMA holding TABLE.COLUMN (from an
# information_schema.columns dump: schema<TAB>table<TAB>column), or nothing
resolve() {
	local cols=$1 t=$2 c=$3 s
	shift 3
	for s in "$@"; do
		[ -n "$s" ] || continue
		if awk -F'\t' -v s="$s" -v t="$t" -v c="$c" '$1 == s && $2 == t && $3 == c { f = 1 } END { exit !f }' "$cols"; then
			echo "\`$s\`.\`$t\`"
			return 0
		fi
	done
	return 1
}

# merchant_rows_key ROWS: "npcid slot zone_id instance_id<TAB>charges" lines of merchantlist_temp rows
# ("npcid<TAB>slot<TAB>zone_id<TAB>instance_id<TAB>charges", as the query prints them, or the ';'-separated
# "npcid/slot/zone_id/instance_id/charges" of the secrets file)
merchant_rows_key() { tr ';/' '\n\t' | awk -F'\t' 'NF == 5 { print $1 " " $2 " " $3 " " $4 "\t" $5 }'; }
# merchant_snapshot ROWS (stdin, as the query prints them) -> the secrets file's form ("none" when there are none)
merchant_snapshot() {
	local s
	s=$(awk -F'\t' 'NF == 5 { printf "%s%s/%s/%s/%s/%s", (n++ ? ";" : ""), $1, $2, $3, $4, $5 }')
	echo "${s:-none}"
}
# merchant_diff_sql TABLE ITEM_ID BEFORE AFTER: the statements that undo what the test sale added to merchantlist_temp
# for ITEM_ID: a row that is new since prepare is deleted, a row whose charges grew is set back (BEFORE is the
# secrets file's snapshot, AFTER the rows now, as the query prints them). Rows that were there and did not grow are
# not touched, so stock other players sold before the run stays.
merchant_diff_sql() {
	local table=$1 item=$2 before=$3 after=$4
	awk -F'\t' -v t="$table" -v item="$item" '
		FILENAME == ARGV[1] { b[$1] = $2; next }
		{
			split($1, k, " ")
			w = "`npcid` = " k[1] " AND `slot` = " k[2] " AND `zone_id` = " k[3] " AND `instance_id` = " k[4] " AND `itemid` = " item
			if (!($1 in b)) print "DELETE FROM " t " WHERE " w ";"
			else if ($2 + 0 > b[$1] + 0) print "UPDATE " t " SET `charges` = " b[$1] " WHERE " w ";"
		}' <(echo "$before" | merchant_rows_key) <(echo "$after" | merchant_rows_key)
}

# cleanup_sql COLUMNS_TSV PLAYER RUNTIME CHAR_IDS ACCOUNT_IDS ACCOUNT_NAMES SELL_ITEM_ID MERCHANT_BEFORE MERCHANT_AFTER
# GUILD_ID GUILD_CREATED SCHEMA_H: the statements cleanup runs (ids comma separated; empty parts are skipped)
cleanup_sql() {
	local cols=$1 player=$2 runtime=$3 cids=$4 aids=$5 names=$6 item=$7 mbefore=$8 mafter=$9 gid=${10} gmade=${11}
	local schema_h=${12} t c q g
	echo "START TRANSACTION;"
	if [ -n "$cids" ]; then
		# rows keyed by a row of a character table go first, while that row is still there
		q=$(resolve "$cols" character_corpse_items corpse_id "$player" "$runtime") &&
			g=$(resolve "$cols" character_corpses charid "$player" "$runtime") &&
			echo "DELETE FROM $q WHERE \`corpse_id\` IN (SELECT \`id\` FROM $g WHERE \`charid\` IN ($cids));"
		q=$(resolve "$cols" character_parcels_containers parcels_id "$player" "$runtime") &&
			g=$(resolve "$cols" character_parcels char_id "$player" "$runtime") &&
			echo "DELETE FROM $q WHERE \`parcels_id\` IN (SELECT \`id\` FROM $g WHERE \`char_id\` IN ($cids));"
		q=$(resolve "$cols" group_leaders gid "$player" "$runtime") && g=$(resolve "$cols" group_id character_id "$player" "$runtime") &&
			echo "DELETE FROM $q WHERE \`gid\` IN (SELECT \`group_id\` FROM $g WHERE \`character_id\` IN ($cids));"
		q=$(resolve "$cols" group_id character_id "$player" "$runtime") && echo "DELETE FROM $q WHERE \`character_id\` IN ($cids);"
		{ char_tables "$schema_h"; extra_char_tables; } | sort -u | while IFS=$'\t' read -r t c; do
			q=$(resolve "$cols" "$t" "$c" "$player" "$runtime") || continue
			echo "DELETE FROM $q WHERE \`$c\` IN ($cids);"
		done
	fi
	if [ -n "$aids" ]; then
		account_tables | while IFS=$'\t' read -r t c; do
			q=$(resolve "$cols" "$t" "$c" "$player" "$runtime") || continue
			echo "DELETE FROM $q WHERE \`$c\` IN ($aids);"
		done
		q=$(resolve "$cols" account id "$player") && echo "DELETE FROM $q WHERE \`id\` IN ($aids);"
	fi
	[ -n "$names" ] && q=$(resolve "$cols" login_accounts account_name "$player") &&
		echo "DELETE FROM $q WHERE \`account_name\` IN ($names) AND \`source_loginserver\` = 'local';"
	[ -n "$item" ] && [ -n "$mbefore" ] && q=$(resolve "$cols" merchantlist_temp npcid "$runtime" "$player") &&
		merchant_diff_sql "$q" "$item" "$mbefore" "$mafter"
	if [ -n "$gid" ] && [ "$gmade" = 1 ]; then
		q=$(resolve "$cols" guild_members guild_id "$player") && echo "DELETE FROM $q WHERE \`guild_id\` = $gid;"
		q=$(resolve "$cols" guild_ranks guild_id "$player") && echo "DELETE FROM $q WHERE \`guild_id\` = $gid;"
		q=$(resolve "$cols" guilds id "$player") && echo "DELETE FROM $q WHERE \`id\` = $gid;"
	fi
	echo "COMMIT;"
}

# ---------------------------------------------------------------------------------------------------------------
# Live helpers

note() { echo "$*" >&2; }
# die: also from inside $(...), where exit would only end the subshell
die() {
	echo "FAIL $*" >&2
	[ "$BASHPID" != "$$" ] && kill -TERM $$
	exit 1
}
dx() { docker exec "$container" "$@"; }
db() {
	if [ -n "${MARIADB:-}" ]; then
		eval "$MARIADB \"\$@\""
	else
		# shellcheck disable=SC2016 # the variables expand in the DB container
		docker exec -i hailstorm-db sh -c 'exec mariadb -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" "$@"' sh "$@"
	fi
}
sql() { db --batch --skip-column-names -e "$1"; }
# one value (first column of the first row); a failed query stops the script
val() { local r; r=$(sql "$1") || die "query failed: $1"; echo "$r" | head -1 | cut -f1; }
content() { [ -n "${W50_CONTENT_DB:-}" ] && echo "\`$W50_CONTENT_DB\`." || echo ""; }
runtime_db() {
	if [ -n "${W50_RUNTIME_DB:-}" ]; then echo "$W50_RUNTIME_DB"; return; fi
	local s f
	for f in /server/hailstorm.json /server/eqemu_config.json; do
		# shellcheck disable=SC2016 # expands in the container
		s=$(dx sh -c 'cat "$1" 2>/dev/null' sh "$f" | grep -o '"runtime_schema" *: *"[^"]*"' | head -1 | sed 's/.*"\([^"]*\)"$/\1/')
		[ -n "$s" ] && { echo "$s"; return; }
	done
	val 'SELECT DATABASE()'
}

# load_secrets: KEY=VALUE lines of the secrets file, for each KEY not already set
load_secrets() {
	[ -r "$secrets" ] || return 0
	local line key
	while IFS= read -r line; do
		case $line in W50_*=*) ;; *) continue ;; esac
		key=${line%%=*}
		[ -n "${!key+x}" ] || eval "$line"
	done <"$secrets"
}
# save_secrets: writes every W50_ variable cleanup and the scenario need (mode 600)
save_secrets() {
	local k tmp
	mkdir -p "$(dirname "$secrets")"
	tmp=$(umask 077 && mktemp "$secrets.XXXXXX") || die "cannot write $secrets"
	{
		echo "# W5-0 throwaway accounts (utils/world_ha/w5_0_setup.sh). Private: never commit or print."
		echo "# Use: set -a; . $secrets; set +a"
		for k in W50_HOST W50_SELL_ITEM W50_CLOCK_ZONE $(for r in $roles; do role_var "$r"; done) \
			W50_SETUP_MERCHANT_NPC W50_SETUP_SELL_ITEM_ID W50_SETUP_SELL_ZONE_ID W50_SETUP_MERCHANT_BEFORE \
			W50_SETUP_GUILD_ID W50_SETUP_GUILD_CREATED; do
			[ -n "${!k:-}" ] && printf '%s=%q\n' "$k" "${!k}"
		done
	} >"$tmp"
	chmod 600 "$tmp" && mv "$tmp" "$secrets"
}

defaults() {
	: "${W50_HOST:=127.0.0.1:5999}" "${W50_SELL_ITEM:=Bone Chips}" "${W50_CLOCK_ZONE:=qrg}"
	: "${W50_LEADER_ZONE:=qeytoqrg}" "${W50_MEMBER_ZONE:=qeynos}" "${W50_SELL_ZONE:=qeynos2}"
	local z
	for z in "$W50_LEADER_ZONE" "$W50_MEMBER_ZONE" "$W50_SELL_ZONE" bazaar; do
		[ "$z" = "$W50_CLOCK_ZONE" ] && die "W50_CLOCK_ZONE $W50_CLOCK_ZONE is also a role's zone; it must stay empty"
	done
	[ "$W50_LEADER_ZONE" != "$W50_MEMBER_ZONE" ] || die "the leader and the member need two different zones"
	local r
	for r in $roles; do valid_char_name "$(char_name "$r")" || die "bad character name $(char_name "$r") (W50_CHAR_PREFIX)"; done
}

# ---------------------------------------------------------------------------------------------------------------
# Steps

accounts() {
	local r v user pass n made=0
	for r in $roles; do
		v=$(role_var "$r")
		user=$(acct_name "$r")
		n=$(val "SELECT COUNT(*) FROM login_accounts WHERE account_name = $(sq "$user") AND source_loginserver = 'local'")
		if [ -n "${!v:-}" ]; then
			[ "$n" -gt 0 ] && { echo "$r: login account $user exists (password in the secrets file)"; continue; }
			pass=${!v#*:}
			pass=${pass%%:*}
		else
			[ "$n" -gt 0 ] && die "login account $user exists but the secrets file has no password for it (another run's? see cleanup)"
			pass=$(gen_password)
			[ ${#pass} -eq 20 ] || die "could not make a password"
		fi
		# the password is an argument inside the container only; the output (which never holds it) is dropped
		# shellcheck disable=SC2016 # expands in the container
		dx sh -c 'cd /server && exec bin/loginserver login-user:create "$1" "$2"' sh "$user" "$pass" >/dev/null 2>&1
		n=$(val "SELECT COUNT(*) FROM login_accounts WHERE account_name = $(sq "$user") AND source_loginserver = 'local'")
		[ "$n" -gt 0 ] || die "loginserver login-user:create $user made no login_accounts row"
		printf -v "$v" '%s:%s:%s' "$user" "$pass" "$(char_name "$r")"
		save_secrets
		echo "$r: login account $user made"
		made=$((made + 1))
	done
	save_secrets
	echo "accounts ready ($made new); secrets in $secrets"
}

chars() {
	local probe=${PLAYPROBE:-playprobe} logs=${W50_SETUP_LOGS:-/tmp/w5_0_setup} r v spec user pass char n rc
	command -v "$probe" >/dev/null || [ -x "$probe" ] || die "playprobe not found (set PLAYPROBE)"
	[ -n "${EQ_GAME_DIR:-}" ] || die "set EQ_GAME_DIR (playprobe reads the zones' files)"
	mkdir -p "$logs"
	for r in $roles; do
		v=$(role_var "$r")
		spec=${!v:-}
		[ -n "$spec" ] || die "$v is not set: run accounts first"
		user=$(spec_user "$spec")
		char=$(spec_char "$spec")
		pass=${spec#*:}
		pass=${pass%%:*}
		n=$(val "SELECT COUNT(*) FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$char") AND a.name = $(sq "$user") AND c.deleted_at IS NULL")
		[ "$n" -gt 0 ] && { echo "$r: $char exists"; continue; }
		n=$(val "SELECT COUNT(*) FROM character_data WHERE name = $(sq "$char")")
		[ "$n" -gt 0 ] && die "a character named $char exists on another account (W50_CHAR_PREFIX)"
		rc=0
		timeout 180 "$probe" "$W50_HOST" "$user" "$pass" --create "$char" --char "$char" --seconds 8 >"$logs/$r.log" 2>&1 || rc=$?
		n=$(val "SELECT COUNT(*) FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$char") AND a.name = $(sq "$user") AND c.deleted_at IS NULL")
		[ "$n" -gt 0 ] || die "$r: $char was not made (playprobe exit $rc, log $logs/$r.log)"
		echo "$r: $char made (log $logs/$r.log)"
		sleep 3
	done
	echo "waiting ${W50_OFFLINE_WAIT:-20} s for the zones to save the camped characters"
	sleep "${W50_OFFLINE_WAIT:-20}"
}

# probes_running: a playprobe of this setup's characters is still running here
probes_running() { pgrep -f "playprobe.* --char ${W50_CHAR_PREFIX:-Wfz}[a-z]" >/dev/null; }

# settle_left NOW LAST_LOG LINKDEAD_MS MARGIN: seconds still to wait (0: none) until a probe that ended at LAST_LOG
# (epoch seconds; empty: none) can no longer be in a zone
settle_left() {
	[ -n "$2" ] || { echo 0; return; }
	local left=$(($2 + $3 / 1000 + $4 - $1))
	[ $left -gt 0 ] && echo $left || echo 0
}
# settle: waits until no character of this setup can still be in a zone. A probe that is killed (w5_0_scenario.sh
# stop) does not camp: the zone holds its character link-dead for Zone:ClientLinkdeadMS after it notices the lost
# link, then saves it (currency, skills, material, position), which would write over prepare's rows or bring back
# rows of a character cleanup deleted. The last write of the probe logs is when the probe ended; the wait is
# Zone:ClientLinkdeadMS plus W50_SETTLE_MARGIN (default 60 s, for the zone to notice the lost link and save) from
# there. More than W50_SETTLE_MAX seconds (default 600) to go: refuses instead of waiting.
settle() {
	local last ms left
	last=$(find "${W50_PROBES:-/tmp/w5_0_probes}" "${W50_SETUP_LOGS:-/tmp/w5_0_setup}" -maxdepth 1 -name '*.log' \
		-printf '%T@\n' 2>/dev/null | cut -d. -f1 | sort -n | tail -1)
	ms=$(sql "SELECT MAX(CAST(rule_value AS SIGNED)) FROM rule_values WHERE rule_name = 'Zone:ClientLinkdeadMS'" 2>/dev/null |
		head -1)
	[[ $ms =~ ^[0-9]+$ ]] || ms=90000
	left=$(settle_left "$(date +%s)" "$last" "$ms" "${W50_SETTLE_MARGIN:-60}")
	[ "$left" -gt 0 ] || return 0
	[ "$left" -le "${W50_SETTLE_MAX:-600}" ] ||
		die "a probe ended less than Zone:ClientLinkdeadMS ($ms ms) + ${W50_SETTLE_MARGIN:-60} s ago; its character may still be link-dead in a zone: wait $left s"
	note "waiting $left s: a probe ended less than Zone:ClientLinkdeadMS ($ms ms) + ${W50_SETTLE_MARGIN:-60} s ago, so its character may still be link-dead in a zone, which saves it when it goes"
	sleep "$left"
}

# zone_row SHORT -> "id<TAB>x<TAB>y<TAB>z" (the zone's safe point)
zone_row() {
	local r
	r=$(sql "SELECT zoneidnumber, safe_x, safe_y, safe_z FROM $(content)zone WHERE short_name = $(sq "$1") AND version = 0
		ORDER BY id LIMIT 1") || die "zone query failed"
	[ -n "$r" ] || die "no zone $1"
	echo "$r" | head -1
}

# The bazaar spot for the trader: a trader stall (doors opentype 153 or 155, the switch types the client's Begin
# Trader checks under the player), the one nearest the safe point, a little above it. The safe point is not on a
# stall, and the client refuses trader mode off one ("you must be in the Red Dragon Hall ...").
stall_row() {
	local r
	r=$(sql "SELECT z.zoneidnumber, d.pos_x, d.pos_y, d.pos_z + 1 FROM $(content)zone z
		JOIN $(content)doors d ON d.zone = z.short_name AND d.version = z.version
		WHERE z.short_name = 'bazaar' AND z.version = 0 AND d.opentype IN (153, 155)
		ORDER BY POW(d.pos_x - z.safe_x, 2) + POW(d.pos_y - z.safe_y, 2), d.id LIMIT 1") || die "doors query failed"
	[ -n "$r" ] || die "no trader stall (doors opentype 153 or 155) in the bazaar"
	echo "$r" | head -1
}

prepare() {
	local r v id gm=() la ma bz sz satchel items item_id item_rows bag=32 first last slot n
	local merchant gid runtime rows sell_faction seller_faction_sql
	probes_running && die "a playprobe still plays one of the characters; they must be offline"
	settle
	runtime=$(runtime_db)
	for r in $roles; do
		v=$(role_var "$r")
		[ -n "${!v:-}" ] || die "$v is not set: run accounts and chars first"
		id=$(val "SELECT c.id FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$(char_name "$r")") AND a.name = $(sq "$(acct_name "$r")") AND c.deleted_at IS NULL")
		[ -n "$id" ] || die "no character $(char_name "$r") on account $(acct_name "$r"): run chars first"
		printf -v "id_$r" '%s' "$id"
	done
	for r in $gm_roles; do gm+=("$(val "SELECT id FROM account WHERE name = $(sq "$(acct_name "$r")")")"); done
	la=$(zone_row "$W50_LEADER_ZONE")
	ma=$(zone_row "$W50_MEMBER_ZONE")
	bz=$(stall_row)
	zone_row "$W50_CLOCK_ZONE" >/dev/null

	# the Trader's Satchel (bag type 51, EQ::item::BagTypeTradersSatchel) and up to three stackable, tradeable items
	satchel=$(sql "SELECT id, bagslots FROM $(content)items WHERE bagtype = 51 AND bagslots >= 3
		ORDER BY (name = 'Trader''s Satchel') DESC, id LIMIT 1") || die "items query failed"
	[ -n "$satchel" ] || die "no Trader's Satchel (bagtype 51) in items"
	items=$(sql "SELECT id, LEAST(GREATEST(stacksize, 1), 20) FROM $(content)items
		WHERE nodrop <> 0 AND norent <> 0 AND price > 0 AND itemclass = 0 AND loregroup = 0 AND bagslots = 0 AND stackable = 1
		ORDER BY (name IN ('Bone Chips', 'Iron Ration', 'Water Flask')) DESC, id LIMIT 3") || die "items query failed"
	[ -n "$items" ] || die "no tradeable stackable item for the trader"
	first=$(bag_first $bag)
	last=$((first + $(echo "$satchel" | cut -f2) - 1))
	slot=$first
	item_rows=
	while IFS=$'\t' read -r item_id n; do
		item_rows="$item_rows,
	($id_trader, $slot, $item_id, $n, 0, 0, '', 0)"
		slot=$((slot + 1))
	done <<<"$items"

	# the item to sell, and a merchant in W50_SELL_ZONE that does not stock it and keeps what it buys
	item_id=$(val "SELECT id FROM $(content)items WHERE name = $(sq "$W50_SELL_ITEM") AND nodrop <> 0 AND norent <> 0
		AND price > 0 ORDER BY id LIMIT 1")
	[ -n "$item_id" ] || die "no droppable item named $W50_SELL_ITEM with a price (W50_SELL_ITEM)"
	# The merchant must be the one that is there and stays there whenever the zone runs, so the seller's --shop any
	# (the nearest merchant) finds it on the spot: the only NPC of its spawngroup, always spawned (no spawn condition,
	# no time of day, no expansion or content flag), not disabled (the runtime spawn2_disabled), no grid and no roam box.
	# Its primary faction (the sixth column) is seeded ally for the seller below: a merchant whose faction scowls at the
	# seller's race, class or deity refuses the sale ("Creatures like you make me sick"), and the cleanup's delete of the
	# seller's faction_values rows takes the seed away again.
	merchant=$(sql "SELECT n.id, z.zoneidnumber, s.x, s.y, s.z, COALESCE(nf.primaryfaction, 0) FROM $(content)spawn2 s
		JOIN $(content)spawngroup sg ON sg.id = s.spawngroupID
		JOIN $(content)spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN $(content)npc_types n ON n.id = se.npcID
		JOIN $(content)zone z ON z.short_name = s.zone AND z.version = 0
		LEFT JOIN $(content)npc_faction nf ON nf.id = n.npc_faction_id
		WHERE s.zone = $(sq "$W50_SELL_ZONE") AND s.version = 0 AND n.class = 41 AND n.merchant_id > 0
		  AND n.keeps_sold_items = 1 AND se.chance = 100
		  AND s.pathgrid = 0 AND s._condition = 0 AND se.min_time = 0 AND se.max_time = 0
		  AND sg.dist = 0 AND sg.min_x = 0 AND sg.max_x = 0 AND sg.min_y = 0 AND sg.max_y = 0
		  AND s.min_expansion <= 0 AND s.max_expansion = -1 AND se.min_expansion <= 0 AND se.max_expansion = -1
		  AND COALESCE(s.content_flags, '') = '' AND COALESCE(s.content_flags_disabled, '') = ''
		  AND COALESCE(se.content_flags, '') = '' AND COALESCE(se.content_flags_disabled, '') = ''
		  AND (SELECT COUNT(*) FROM $(content)spawnentry o WHERE o.spawngroupID = s.spawngroupID) = 1
		  AND NOT EXISTS (SELECT 1 FROM \`$runtime\`.spawn2_disabled d WHERE d.id = s.id AND d.disabled = 1)
		  AND NOT EXISTS (SELECT 1 FROM $(content)merchantlist m WHERE m.merchantid = n.merchant_id AND m.item = $item_id)
		ORDER BY (nf.primaryfaction IS NOT NULL AND nf.primaryfaction > 0) DESC, n.id LIMIT 1") || die "merchant query failed"
	[ -n "$merchant" ] || die "no merchant in $W50_SELL_ZONE that always stands at its spawn point, keeps sold items and" \
		"does not stock $W50_SELL_ITEM (W50_SELL_ZONE, W50_SELL_ITEM)"
	merchant=$(echo "$merchant" | head -1)
	sz=$(echo "$merchant" | cut -f2-5)
	sell_faction=$(echo "$merchant" | cut -f6)
	seller_faction_sql=
	if [ -n "$sell_faction" ] && [ "$sell_faction" != 0 ]; then
		seller_faction_sql="REPLACE INTO \`faction_values\` (\`char_id\`, \`faction_id\`, \`current_value\`, \`temp\`)
VALUES ($id_seller, $sell_faction, 2000, 0);"
	fi

	# what merchantlist_temp holds of the item in that zone before the sale; cleanup undoes only the difference. A
	# second prepare (before cleanup) keeps the first snapshot, which predates every sale of the run.
	if [ -n "${W50_SETUP_MERCHANT_BEFORE:-}" ]; then
		[ "${W50_SETUP_SELL_ITEM_ID:-}" = "$item_id" ] && [ "${W50_SETUP_SELL_ZONE_ID:-}" = "$(echo "$sz" | cut -f1)" ] ||
			die "the secrets file's merchant snapshot is for another item or zone: run cleanup first"
	else
		rows=$(sql "SELECT npcid, slot, zone_id, instance_id, charges FROM \`$runtime\`.merchantlist_temp
			WHERE itemid = $item_id AND zone_id = $(echo "$sz" | cut -f1)") || die "merchantlist_temp query failed"
		W50_SETUP_MERCHANT_BEFORE=$(echo "$rows" | merchant_snapshot)
	fi
	W50_SETUP_SELL_ZONE_ID=$(echo "$sz" | cut -f1)

	# the guild: W50_GUILD_ID, else the lowest one; one is made only when there is none (running zones learn of a
	# new guild at their next boot, which does not matter for guild_members.online)
	gid=${W50_GUILD_ID:-$(val "SELECT MIN(id) FROM guilds")}
	if [ -z "$gid" ] || [ "$gid" = NULL ]; then
		sql "INSERT INTO guilds (name, leader, minstatus, motd, tribute, motd_setter, channel, url, favor)
			VALUES ('W50 throwaway', $id_guild, 0, '', 0, '', '', '', 0)" || die "could not make a guild"
		gid=$(val "SELECT id FROM guilds WHERE name = 'W50 throwaway'")
		W50_SETUP_GUILD_CREATED=1
	fi
	W50_SETUP_GUILD_ID=$gid
	W50_SETUP_MERCHANT_NPC=$(echo "$merchant" | cut -f1)
	W50_SETUP_SELL_ITEM_ID=$item_id
	: "${W50_SETUP_GUILD_CREATED:=0}"
	save_secrets

	local text
	text=$(render "$here/w5_0_setup.sql" \
		GM_ACCOUNT_IDS "$(csv "${gm[@]}")" \
		LEADER_ID "$id_leader" LEADER_ZONE_ID "$(echo "$la" | cut -f1)" \
		LEADER_X "$(echo "$la" | cut -f2)" LEADER_Y "$(echo "$la" | cut -f3)" LEADER_Z "$(echo "$la" | cut -f4)" \
		MEMBER_ID "$id_member" MEMBER_ZONE_ID "$(echo "$ma" | cut -f1)" \
		MEMBER_X "$(echo "$ma" | cut -f2)" MEMBER_Y "$(echo "$ma" | cut -f3)" MEMBER_Z "$(echo "$ma" | cut -f4)" \
		TRADER_ID "$id_trader" BAZAAR_ZONE_ID "$(echo "$bz" | cut -f1)" \
		BAZAAR_X "$(echo "$bz" | cut -f2)" BAZAAR_Y "$(echo "$bz" | cut -f3)" BAZAAR_Z "$(echo "$bz" | cut -f4)" \
		BAG_SLOT "$bag" BAG_FIRST "$first" BAG_LAST "$last" SATCHEL_ID "$(echo "$satchel" | cut -f1)" \
		TRADER_ITEM_ROWS "$item_rows" \
		SELLER_ID "$id_seller" SELL_ZONE_ID "$(echo "$sz" | cut -f1)" \
		SELL_X "$(echo "$sz" | cut -f2)" SELL_Y "$(echo "$sz" | cut -f3)" SELL_Z "$(echo "$sz" | cut -f4)" \
		SELL_ITEM_ID "$item_id" SELL_CHARGES 1 SELLER_FACTION_SQL "$seller_faction_sql" \
		GUILD_CHAR_ID "$id_guild" GUILD_ID "$gid")
	[ -z "$(echo "$text" | unfilled)" ] || die "w5_0_setup.sql has unfilled values: $(echo "$text" | unfilled | tr '\n' ' ')"
	echo "$text" | db --batch >/dev/null || die "w5_0_setup.sql failed (nothing was changed: it is one transaction)"
	echo "prepared: leader in $W50_LEADER_ZONE, member in $W50_MEMBER_ZONE, trader in bazaar with $(echo "$items" | wc -l)" \
		"items in its satchel, seller by merchant npc $W50_SETUP_MERCHANT_NPC in $W50_SELL_ZONE with $W50_SELL_ITEM," \
		"guild member of guild $gid; GMs: $gm_roles"
}

# zones_running -> the short names of the zones with a live process (from their log names)
zones_running() {
	# shellcheck disable=SC2016 # expands in the container
	dx sh -c 'for p in $(pgrep -x zone); do ls /server/logs/zone/ 2>/dev/null | grep "_$p\.log$"; done' 2>/dev/null |
		sed 's/_version_.*//' | sort -u
}

check() {
	local r v id missing=0 n
	m() { echo "$*"; missing=1; }
	for r in $roles; do
		v=$(role_var "$r")
		[ -n "${!v:-}" ] || { m "$v (secrets file): run accounts"; continue; }
		id=$(val "SELECT c.id FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$(char_name "$r")") AND a.name = $(sq "$(acct_name "$r")") AND c.deleted_at IS NULL")
		[ -n "$id" ] || { m "character $(char_name "$r") on account $(acct_name "$r"): run chars"; continue; }
		printf -v "id_$r" '%s' "$id"
	done
	[ $missing = 0 ] || return 1
	for r in $gm_roles; do
		n=$(val "SELECT status FROM account WHERE name = $(sq "$(acct_name "$r")")")
		[ "${n:-0}" -ge 80 ] || m "$r is not a GM (status ${n:-?}): run prepare"
	done
	n=$(val "SELECT COUNT(DISTINCT zone_id) FROM character_data WHERE id IN ($id_leader, $id_member)")
	[ "$n" = 2 ] || m "leader and member are in the same zone: run prepare"
	n=$(val "SELECT COUNT(*) FROM character_data c JOIN $(content)zone z ON z.zoneidnumber = c.zone_id AND z.version = 0
		WHERE c.id = $id_trader AND z.short_name = 'bazaar'")
	[ "$n" -gt 0 ] || m "the trader is not in the bazaar: run prepare"
	n=$(val "SELECT COUNT(*) FROM inventory i JOIN $(content)items b ON b.id = i.item_id
		WHERE i.character_id = $id_trader AND b.bagtype = 51 AND i.slot_id BETWEEN 23 AND 32")
	[ "$n" -gt 0 ] || m "the trader has no Trader's Satchel in a general slot: run prepare"
	n=$(val "SELECT COUNT(*) FROM inventory WHERE character_id = $id_trader AND slot_id BETWEEN 4010 AND 6009")
	[ "$n" -gt 0 ] || m "the trader's bags are empty: run prepare"
	n=$(val "SELECT COUNT(*) FROM inventory i JOIN $(content)items t ON t.id = i.item_id
		WHERE i.character_id = $id_seller AND t.name LIKE $(sq "%$W50_SELL_ITEM%")")
	[ "$n" -gt 0 ] || m "the seller has no $W50_SELL_ITEM: run prepare (or the last run sold it)"
	n=$(val "SELECT COUNT(*) FROM guild_members WHERE char_id = $id_guild")
	[ "$n" -gt 0 ] || m "the guild character is in no guild: run prepare"
	if zones_running | grep -qx "$W50_CLOCK_ZONE"; then
		m "W50_CLOCK_ZONE $W50_CLOCK_ZONE is running; it must boot after the restart (wait for it to shut down, or pick another)"
	fi
	return $missing
}

show() {
	local r
	echo "secrets file: $secrets"
	echo "host: $W50_HOST"
	for r in $roles; do printf '%-7s account %-11s character %s\n' "$r" "$(acct_name "$r")" "$(char_name "$r")"; done
	echo "GMs: $gm_roles"
	echo "zones: leader $W50_LEADER_ZONE, member $W50_MEMBER_ZONE, trader bazaar, seller $W50_SELL_ZONE, clock zone $W50_CLOCK_ZONE"
	echo "sell item: $W50_SELL_ITEM (id ${W50_SETUP_SELL_ITEM_ID:-?}) to merchant npc ${W50_SETUP_MERCHANT_NPC:-?}"
	echo "guild: ${W50_SETUP_GUILD_ID:-?} (made by this script: ${W50_SETUP_GUILD_CREATED:-0})"
}

cleanup() {
	local dry=${1:-} r names=() cids aids player runtime cols text suspects mafter=
	probes_running && die "a playprobe still plays one of the characters; stop the scenario first (w5_0_scenario.sh stop)"
	[ "$dry" = --dry-run ] || settle
	for r in $roles; do names+=("$(acct_name "$r")"); done
	aids=$(sql "SELECT id FROM account WHERE name IN ($(sq_list "${names[@]}"))") || die "account query failed"
	aids=$(csv "$aids")
	cids=
	if [ -n "$aids" ]; then
		cids=$(sql "SELECT id FROM character_data WHERE account_id IN ($aids)") || die "character query failed"
		cids=$(csv "$cids")
	fi
	player=$(val 'SELECT DATABASE()')
	runtime=$(runtime_db)
	cols=$(mktemp)
	# shellcheck disable=SC2064
	trap "rm -f '$cols'" RETURN
	sql "SELECT table_schema, table_name, column_name FROM information_schema.columns
		WHERE table_schema IN ($(sq_list "$player" "$runtime"))" >"$cols" || die "information_schema query failed"
	suspects=$(id_suspects "$cols" <({ char_tables "$root/common/database_schema.h"; extra_char_tables; }))
	[ -z "$suspects" ] || die "these tables of GetCharacterTables are deleted by id but have a character column, so their" \
		"id may not be the character's: $(echo "$suspects" | tr '\n' ' ')(map them in char_tables)"
	if [ -n "${W50_SETUP_SELL_ITEM_ID:-}" ] && [ -n "${W50_SETUP_SELL_ZONE_ID:-}" ] && [ -n "${W50_SETUP_MERCHANT_BEFORE:-}" ]; then
		mafter=$(sql "SELECT npcid, slot, zone_id, instance_id, charges FROM \`$runtime\`.merchantlist_temp
			WHERE itemid = $W50_SETUP_SELL_ITEM_ID AND zone_id = $W50_SETUP_SELL_ZONE_ID") || die "merchantlist_temp query failed"
	fi
	text=$(cleanup_sql "$cols" "$player" "$runtime" "$cids" "$aids" "$(sq_list "${names[@]}")" \
		"${W50_SETUP_SELL_ITEM_ID:-}" "${W50_SETUP_MERCHANT_BEFORE:-}" "$mafter" \
		"${W50_SETUP_GUILD_ID:-}" "${W50_SETUP_GUILD_CREATED:-0}" "$root/common/database_schema.h")
	if [ "$dry" = --dry-run ]; then
		echo "$text"
		return 0
	fi
	echo "$text" | db --batch >/dev/null || die "cleanup failed (nothing was changed: it is one transaction)"
	echo "removed: characters [${cids:-none}], accounts [${aids:-none}], login accounts ${names[*]}," \
		"the test sale's merchantlist_temp change (item ${W50_SETUP_SELL_ITEM_ID:-none})$([ "${W50_SETUP_GUILD_CREATED:-0}" = 1 ] && echo ", guild $W50_SETUP_GUILD_ID")"
	rm -f "$secrets" && echo "deleted $secrets"
}

# ---------------------------------------------------------------------------------------------------------------

self_test() {
	local failed=0 tmp
	t() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: got '$2', want '$3'"; failed=1; fi; }
	t "role var" "$(role_var new_a)" W50_NEW_A
	t "account name" "$(acct_name new_a)" w50newa
	t "character name" "$(char_name clock)" Wfzclock
	for r in $roles; do valid_char_name "$(char_name "$r")" || { echo "FAIL $(char_name "$r") is no valid name"; failed=1; }; done
	valid_char_name Wfz || echo "PASS short name refused"
	valid_char_name wfzleader || echo "PASS lower-case first letter refused"
	valid_char_name Wfz_lead || echo "PASS underscore refused"
	t "password" "$(gen_password | grep -cE '^[A-Za-z0-9]{20}$')" 1
	[ "$(gen_password)" != "$(gen_password)" ] && echo "PASS passwords differ" || { echo "FAIL two passwords are the same"; failed=1; }
	t "spec user" "$(spec_user 'w50leader:pw:Wfzleader')" w50leader
	t "spec char" "$(spec_char 'w50leader:pw:Wfzleader')" Wfzleader
	t "bag of general1" "$(bag_first 23)" 4010
	t "bag of general10" "$(bag_first 32)" 5810
	t "sql quote" "$(sq "Trader's")" "'Trader''s'"
	t "sql list" "$(sq_list a "b'c")" "'a','b''c'"
	t "csv" "$(csv "$(printf '1\n2\n3\n')")" 1,2,3
	t "csv empty" "$(csv "")" ""
	t "render" "$(echo 'a @X@ b @Y@ @X@' | render /dev/stdin X '1&2' Y '\\n')" 'a 1&2 b \\n 1&2'
	t "unfilled" "$(echo 'x @A_B@ y @C@' | unfilled | tr '\n' ' ')" "@A_B@ @C@ "

	# the character tables come from the code, so cleanup follows them as they change
	local ct n
	ct=$(char_tables "$root/common/database_schema.h")
	n=$(echo "$ct" | wc -l)
	[ "$n" -ge 50 ] && echo "PASS $n character tables from database_schema.h" || { echo "FAIL only $n character tables"; failed=1; }
	for x in character_data inventory trader guild_members data_buckets character_corpses zone_flags; do
		echo "$ct" | grep -q "^$x"$'\t' && echo "PASS cleanup covers $x" || { echo "FAIL cleanup misses $x"; failed=1; }
	done
	t "character_corpses by its character" "$(echo "$ct" | grep $'^character_corpses\t' | cut -f2)" charid
	t "instance_list_player by its character" "$(echo "$ct" | grep $'^instance_list_player\t' | cut -f2)" charid
	t "zone_flags by its character" "$(echo "$ct" | grep $'^zone_flags\t' | cut -f2)" charID
	# every table deleted by `id`: its repository has no other character column (else its id is another row's)
	local tb cl bad=
	while IFS=$'\t' read -r tb cl; do
		[ "$cl" = id ] || continue
		x="$root/common/repositories/base/base_${tb}_repository.h"
		[ -f "$x" ] || { bad="$bad $tb(no repository)"; continue; }
		awk '/static std::vector<std::string> Columns\(\)/ { f = 1 } f && /};/ { exit } f' "$x" |
			grep -qE '"(charid|char_id|character_id)"' && bad="$bad $tb"
	done <<<"$ct"
	t "tables deleted by id have no other character column" "${bad:-none}" none
	t "id suspects" "$(id_suspects <(printf 'p\ta\tid\np\ta\tcharid\np\tb\tid\n') <(printf 'a\tid\nb\tid\nc\tcharid\n'))" a
	t "no id suspects" "$(id_suspects <(printf 'p\tb\tid\n') <(printf 'b\tid\n'))" ""

	# the link-dead wait
	t "settle: no probe log" "$(settle_left 1000 '' 90000 60)" 0
	t "settle: probe just ended" "$(settle_left 1000 990 90000 60)" 140
	t "settle: long ago" "$(settle_left 1000 500 90000 60)" 0

	# merchantlist_temp: only what the sale added is undone
	t "snapshot none" "$(printf '' | merchant_snapshot)" none
	t "snapshot" "$(printf '5\t3\t2\t0\t4\n6\t1\t2\t0\t1\n' | merchant_snapshot)" "5/3/2/0/4;6/1/2/0/1"
	t "diff: a new row goes" "$(merchant_diff_sql T 13073 none "$(printf '5\t3\t2\t0\t1')")" \
		'DELETE FROM T WHERE `npcid` = 5 AND `slot` = 3 AND `zone_id` = 2 AND `instance_id` = 0 AND `itemid` = 13073;'
	t "diff: a grown row is set back" "$(merchant_diff_sql T 13073 "5/3/2/0/4;6/1/2/0/1" "$(printf '5\t3\t2\t0\t5\n6\t1\t2\t0\t1')")" \
		'UPDATE T SET `charges` = 4 WHERE `npcid` = 5 AND `slot` = 3 AND `zone_id` = 2 AND `instance_id` = 0 AND `itemid` = 13073;'
	t "diff: rows that did not grow stay" "$(merchant_diff_sql T 13073 "5/3/2/0/4" "$(printf '5\t3\t2\t0\t4')")" ""
	t "diff: nothing after" "$(merchant_diff_sql T 13073 "5/3/2/0/4" "")" ""
	echo "$ct" | grep -qE '^(guilds|character_parcels_containers)'$'\t' && { echo "FAIL a table keyed by its own id is in the list"; failed=1; } ||
		echo "PASS guilds and character_parcels_containers left out"
	for x in $(extra_char_tables | cut -f1 | grep -vE '^(fellowship_member|raid_members|buyer)$'); do
		grep -q "\"$x\"" "$root/common/database.cpp" && echo "PASS DeleteCharacter deletes $x too" ||
			{ echo "FAIL $x is no longer in Database::DeleteCharacter"; failed=1; }
	done

	# prepare and cleanup against a fake database
	bash "$here/test/w5_0_setup_mock.sh" || failed=1
	[ $failed = 0 ] && echo "self-test: all passed" || echo "self-test: FAILED"
	return $failed
}

# sourced (load_setup.sh uses the helpers above): define only
[ "${BASH_SOURCE[0]}" = "$0" ] || return 0
case ${1:-} in
self-test) self_test; exit $? ;;
accounts | chars | prepare | check | all | show | cleanup) ;;
*) sed -n '2,31p' "$0"; exit 2 ;;
esac
trap 'exit 1' TERM
load_secrets
defaults
case $1 in
accounts) accounts ;;
chars) chars ;;
prepare) prepare ;;
check) if check; then echo "setup in place"; else exit 1; fi ;;
all) accounts && chars && prepare && { check && echo "setup in place"; } ;;
show) show ;;
cleanup) cleanup "${2:-}" ;;
esac
