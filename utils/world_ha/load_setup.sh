#!/usr/bin/env bash
# Step 5 slice LOAD (docs/server/world-ha.md 6.11): makes the throwaway load accounts and characters that W5-5b's
# 30-bot hour (smoke/w5_5b_units.sh) and W5-5c's 1,000 trades (smoke/w5_5c_trades.sh) play, puts them in place, and
# removes them again afterwards. Run on the Docker host of the test server, from the repository (cleanup reads
# common/ through w5_0_setup.sh's helpers).
#
#   utils/world_ha/load_setup.sh accounts   # LOAD_COUNT bot login accounts and one GM (loginserver login-user:create),
#                                           # random passwords written to the secrets files, never printed
#   utils/world_ha/load_setup.sh chars      # one playprobe --create login each: the world account row and a human
#                                           # warrior; needs EQ_GAME_DIR (and PLAYPROBE unless playprobe is on PATH)
#   utils/world_ha/load_setup.sh prepare    # load_setup.sql: GM status, every bot on a merchant's spawn point in
#                                           # LOAD_ZONE, coin, a trade item in general1, a bag in general8 with food
#                                           # and drink. Offline only; waits out the link-dead window first. Required
#                                           # before each live run (W5-5b changes what W5-5c starts from)
#   utils/world_ha/load_setup.sh check      # read only, waits for nothing: prints what the setup still lacks (nothing:
#                                           # ready). After a live run it always lacks something: run prepare first
#   utils/world_ha/load_setup.sh all        # accounts, chars, prepare, check
#   utils/world_ha/load_setup.sh show       # names, zone, merchant, items (no passwords)
#   utils/world_ha/load_setup.sh cleanup [--dry-run]  # deletes the characters (as w5_0_setup.sh cleanup does: every
#                                           # table Database::DeleteCharacter covers, by its character column), the
#                                           # accounts and the login accounts, then the secrets files
#   utils/world_ha/load_setup.sh self-test  # the pure parts, and every step against a fake docker, database and
#                                           # playprobe (test/load_setup_mock.sh)
#
# The secrets files (mode 600, in LOAD_DIR, default ~/.config/hailstorm-load; never commit or print them):
#   bots.txt   one "account:password:Character" line per bot, in order: the BOTS_FILE of both live scripts. Lines 2i
#              and 2i+1 are W5-5c's pair i; lines 6k+1 and 6k+2 are W5-5b's trade pairs. All stand together
#   load.env   GM (the GM's spec), BOTS_FILE, MERCHANT, BUY_ITEM, ZONE, LOAD_HOST and what cleanup needs. Use it with:
#              set -a; . ~/.config/hailstorm-load/load.env; set +a
#
# Accounts are <LOAD_ACCOUNT_PREFIX>01.. (default w5load01..w5load30) and <LOAD_ACCOUNT_PREFIX>gm; characters
# <LOAD_CHAR_PREFIX> and two letters (default Wloadaa, Wloadab, .. Wloadbd: names are letters only) and LOAD_GM_CHAR
# (default Wldgm). Only the GM gets status 255.
#
# Settings (environment; a value in load.env is used when the variable is unset):
#   LOAD_HOST        login address for playprobe (default 127.0.0.1:5999)
#   LOAD_COUNT       bots (default 30; at most 99). W5-5c's 10 pairs use the first 20
#   LOAD_CONTAINER   the server container (default hailstorm-server)
#   MARIADB          the client command for the player database, as in w5_0_setup.sh
#   LOAD_CONTENT_DB  schema of items, zone, spawn2, npc_types, merchantlist (default: the player database)
#   LOAD_RUNTIME_DB  schema of spawn2_disabled (default as w5_0_setup.sh finds it)
#   LOAD_ZONE        the bots' zone, which needs a merchant that always stands at its spawn point (default qeynos2)
#   LOAD_PLATINUM, LOAD_COPPER   coin each bot gets (default 100 and 50)
#   LOAD_OFFLINE_WAIT  seconds after the last chars login before the step returns (default 20)
#   LOAD_LOGIN_GAP   seconds between two chars logins (default 3)
#   LOAD_SETUP_LOGS  playprobe logs of the chars step (default /tmp/load_setup)
#   LOAD_PROBE_LOGS  more probe log directories read for the link-dead wait (default /tmp/w5_5b_units /tmp/w5_5c_trades)
#   LOAD_SETTLE_MARGIN, LOAD_SETTLE_MAX  as W50_SETTLE_MARGIN and W50_SETTLE_MAX (default 60 and 600)
set -u

load_here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# w5_0_setup.sh's pure helpers (sq, sq_list, csv, render, unfilled, gen_password, valid_char_name, settle_left,
# char_tables, id_suspects, cleanup_sql, resolve) and its db/sql/val/dx/die/runtime_db; sourcing runs no step
# shellcheck source=w5_0_setup.sh
. "$load_here/w5_0_setup.sh"
here=$load_here
root=$(cd "$here/../.." && pwd)
container=${LOAD_CONTAINER:-hailstorm-server}
load_dir=${LOAD_DIR:-$HOME/.config/hailstorm-load}
bots_file="$load_dir/bots.txt"
# the bag with the food and drink: general8 (slot 30), which every World:ExpansionSettings has (general9-10 need HoT)
LOAD_BAG_SLOT=30
env_file="$load_dir/load.env"

# ---------------------------------------------------------------------------------------------------------------
# Pure helpers (self-test covers them)

# bot I (0-based) -> its account and character names
bot_acct() { printf '%s%02d\n' "${LOAD_ACCOUNT_PREFIX:-w5load}" $(($1 + 1)); }
letters() { local a=abcdefghijklmnopqrstuvwxyz; echo "${a:$(($1 / 26)):1}${a:$(($1 % 26)):1}"; }
bot_char() { echo "${LOAD_CHAR_PREFIX:-Wload}$(letters "$1")"; }
gm_acct() { echo "${LOAD_ACCOUNT_PREFIX:-w5load}gm"; }
gm_char() { echo "${LOAD_GM_CHAR:-Wldgm}"; }
spec_pass() { local s=${1#*:}; echo "${s%%:*}"; }
# gm_spec_or_empty SPEC -> SPEC when its account is this setup's GM (gm_acct), else nothing (another run's GM)
gm_spec_or_empty() {
	[ -n "$1" ] || return 0
	if [ "$(spec_user "$1")" = "$(gm_acct)" ]; then echo "$1"; else note "ignoring GM of account $(spec_user "$1"): this setup's GM is $(gm_acct)"; fi
}
# bots_spec_for ACCOUNT (stdin: bots.txt) -> its line
bots_spec_for() { awk -F: -v a="$1" '$1 == a { print; exit }'; }

# ---------------------------------------------------------------------------------------------------------------
# Live helpers

# load.env's values for the variables that are unset. GM is the exception: it must be this setup's GM (gm_acct), so a
# GM left in the environment by another run (W5-0's w50leader, ...) is dropped and load.env's is used
load_secrets_load() {
	local line key file_gm=
	if [ -r "$env_file" ]; then
		while IFS= read -r line; do
			case $line in GM=*) eval "file_gm=${line#GM=}"; continue ;; LOAD_*=* | MERCHANT=* | BUY_ITEM=* | ZONE=*) ;; *) continue ;; esac
			key=${line%%=*}
			[ -n "${!key+x}" ] || eval "$line"
		done <"$env_file"
	fi
	GM=$(gm_spec_or_empty "${GM:-}")
	[ -n "$GM" ] || GM=$(gm_spec_or_empty "$file_gm")
}
# write_private FILE (stdin): FILE with mode 600, replaced at once
write_private() {
	local tmp
	mkdir -p "$(dirname "$1")" && chmod 700 "$(dirname "$1")"
	tmp=$(umask 077 && mktemp "$1.XXXXXX") || die "cannot write $1"
	cat >"$tmp" && chmod 600 "$tmp" && mv "$tmp" "$1"
}
save_env() {
	local k
	{
		echo "# LOAD throwaway accounts (utils/world_ha/load_setup.sh). Private: never commit or print."
		echo "# Use: set -a; . $env_file; set +a"
		printf 'BOTS_FILE=%q\n' "$bots_file"
		for k in GM MERCHANT BUY_ITEM ZONE LOAD_HOST LOAD_COUNT LOAD_ZONE LOAD_SETUP_MERCHANT_NPC LOAD_SETUP_ZONE_ID \
			LOAD_SETUP_TRADE_ITEM_ID LOAD_SETUP_FOOD_ITEM_ID LOAD_SETUP_DRINK_ITEM_ID LOAD_SETUP_BAG_ITEM_ID; do
			[ -n "${!k:-}" ] && printf '%s=%q\n' "$k" "${!k}"
		done
	} | write_private "$env_file"
}
content() { [ -n "${LOAD_CONTENT_DB:-}" ] && echo "\`$LOAD_CONTENT_DB\`." || echo ""; }
load_runtime_db() { W50_RUNTIME_DB=${LOAD_RUNTIME_DB:-} runtime_db; }

load_defaults() {
	: "${LOAD_HOST:=127.0.0.1:5999}" "${LOAD_COUNT:=30}" "${LOAD_ZONE:=qeynos2}"
	[[ $LOAD_COUNT =~ ^[0-9]+$ ]] && [ "$LOAD_COUNT" -ge 2 ] && [ "$LOAD_COUNT" -le 99 ] || die "LOAD_COUNT must be 2-99"
	local i
	for ((i = 0; i < LOAD_COUNT; i++)); do
		valid_char_name "$(bot_char "$i")" || die "bad character name $(bot_char "$i") (LOAD_CHAR_PREFIX)"
	done
	valid_char_name "$(gm_char)" || die "bad GM character name $(gm_char) (LOAD_GM_CHAR)"
	case $(gm_char) in "${LOAD_CHAR_PREFIX:-Wload}"*) die "LOAD_GM_CHAR must not start with LOAD_CHAR_PREFIX" ;; esac
}

# all_accts: the account names, the bots in order, then the GM
all_accts() { local i; for ((i = 0; i < LOAD_COUNT; i++)); do bot_acct "$i"; done; gm_acct; }
char_for() { local i; [ "$1" = "$(gm_acct)" ] && { gm_char; return; }; for ((i = 0; i < LOAD_COUNT; i++)); do [ "$(bot_acct "$i")" = "$1" ] && { bot_char "$i"; return; }; done; }
# spec_of ACCOUNT -> "account:password:Character" from bots.txt or GM
spec_of() {
	if [ "$1" = "$(gm_acct)" ]; then gm_spec_or_empty "${GM:-}" 2>/dev/null; else [ -r "$bots_file" ] && bots_spec_for "$1" <"$bots_file"; fi
}

# ---------------------------------------------------------------------------------------------------------------
# Steps

accounts() {
	local a spec pass n made=0 lines=()
	for a in $(all_accts); do
		spec=$(spec_of "$a")
		n=$(val "SELECT COUNT(*) FROM login_accounts WHERE account_name = $(sq "$a") AND source_loginserver = 'local'")
		if [ -n "$spec" ]; then
			[ "$n" -gt 0 ] && { lines+=("$spec"); continue; }
			pass=$(spec_pass "$spec")
		else
			[ "$n" -gt 0 ] && die "login account $a exists but the secrets files have no password for it (another run's? see cleanup)"
			pass=$(gen_password)
			[ ${#pass} -eq 20 ] || die "could not make a password"
			spec="$a:$pass:$(char_for "$a")"
		fi
		# the password is an argument inside the container only; the output (which never holds it) is dropped
		# shellcheck disable=SC2016 # expands in the container
		dx sh -c 'cd /server && exec bin/loginserver login-user:create "$1" "$2"' sh "$a" "$pass" >/dev/null 2>&1
		n=$(val "SELECT COUNT(*) FROM login_accounts WHERE account_name = $(sq "$a") AND source_loginserver = 'local'")
		[ "$n" -gt 0 ] || die "loginserver login-user:create $a made no login_accounts row"
		lines+=("$spec")
		made=$((made + 1))
		# saved after each, so a failure later loses no password
		if [ "$a" = "$(gm_acct)" ]; then GM=$spec; else printf '%s\n' "${lines[@]}" | grep -v "^$(gm_acct):" | write_private "$bots_file"; fi
		save_env
	done
	printf '%s\n' "${lines[@]}" | grep -v "^$(gm_acct):" | write_private "$bots_file"
	save_env
	echo "accounts ready: $LOAD_COUNT bots and a GM ($made new); secrets in $load_dir"
}

chars() {
	local probe=${PLAYPROBE:-playprobe} logs=${LOAD_SETUP_LOGS:-/tmp/load_setup} a spec char n rc
	command -v "$probe" >/dev/null || [ -x "$probe" ] || die "playprobe not found (set PLAYPROBE)"
	[ -n "${EQ_GAME_DIR:-}" ] || die "set EQ_GAME_DIR (playprobe reads the zones' files)"
	mkdir -p "$logs"
	for a in $(all_accts); do
		spec=$(spec_of "$a")
		[ -n "$spec" ] || die "no password for $a: run accounts first"
		char=$(char_for "$a")
		n=$(val "SELECT COUNT(*) FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$char") AND a.name = $(sq "$a") AND c.deleted_at IS NULL")
		[ "$n" -gt 0 ] && { echo "$a: $char exists"; continue; }
		n=$(val "SELECT COUNT(*) FROM character_data WHERE name = $(sq "$char")")
		[ "$n" -gt 0 ] && die "a character named $char exists on another account (LOAD_CHAR_PREFIX, LOAD_GM_CHAR)"
		rc=0
		timeout 180 "$probe" "$LOAD_HOST" "$a" "$(spec_pass "$spec")" --create "$char" --char "$char" --seconds 8 \
			>"$logs/$a.log" 2>&1 || rc=$?
		n=$(val "SELECT COUNT(*) FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$char") AND a.name = $(sq "$a") AND c.deleted_at IS NULL")
		[ "$n" -gt 0 ] || die "$a: $char was not made (playprobe exit $rc, log $logs/$a.log)"
		echo "$a: $char made"
		sleep "${LOAD_LOGIN_GAP:-3}"
	done
	echo "waiting ${LOAD_OFFLINE_WAIT:-20} s for the zones to save the camped characters"
	sleep "${LOAD_OFFLINE_WAIT:-20}"
}

probes_running() { pgrep -f "playprobe.* --char (${LOAD_CHAR_PREFIX:-Wload}[a-z]|$(gm_char))" >/dev/null; }

# settle: as w5_0_setup.sh's, over this setup's logs and the two live scripts' (a killed or timed-out probe leaves
# its character link-dead in a zone for Zone:ClientLinkdeadMS, which saves it when it goes)
# settle_remaining -> "seconds<TAB>Zone:ClientLinkdeadMS" (0 seconds: no character can still be link-dead)
settle_remaining() {
	local last ms d dirs=("${LOAD_SETUP_LOGS:-/tmp/load_setup}")
	for d in ${LOAD_PROBE_LOGS:-/tmp/w5_5b_units /tmp/w5_5c_trades}; do dirs+=("$d"); done
	last=$(find "${dirs[@]}" -maxdepth 1 -name '*.log' -printf '%T@\n' 2>/dev/null | cut -d. -f1 | sort -n | tail -1)
	ms=$(sql "SELECT MAX(CAST(rule_value AS SIGNED)) FROM rule_values WHERE rule_name = 'Zone:ClientLinkdeadMS'" 2>/dev/null | head -1)
	[[ $ms =~ ^[0-9]+$ ]] || ms=90000
	printf '%s\t%s\n' "$(settle_left "$(date +%s)" "$last" "$ms" "${LOAD_SETTLE_MARGIN:-60}")" "$ms"
}
settle() {
	local r left ms
	r=$(settle_remaining)
	left=${r%%$'\t'*} ms=${r#*$'\t'}
	[ "$left" -gt 0 ] || return 0
	[ "$left" -le "${LOAD_SETTLE_MAX:-600}" ] ||
		die "a probe ended less than Zone:ClientLinkdeadMS ($ms ms) + ${LOAD_SETTLE_MARGIN:-60} s ago; its character may still be link-dead in a zone: wait $left s"
	note "waiting $left s: a probe ended less than Zone:ClientLinkdeadMS ($ms ms) + ${LOAD_SETTLE_MARGIN:-60} s ago, so its character may still be link-dead in a zone"
	sleep "$left"
}

# bot_ids: the bots' character ids, comma separated, in order (dies if one is missing)
bot_ids() {
	local i id ids=()
	for ((i = 0; i < LOAD_COUNT; i++)); do
		id=$(val "SELECT c.id FROM character_data c JOIN account a ON a.id = c.account_id
			WHERE c.name = $(sq "$(bot_char "$i")") AND a.name = $(sq "$(bot_acct "$i")") AND c.deleted_at IS NULL")
		[ -n "$id" ] || die "no character $(bot_char "$i") on account $(bot_acct "$i"): run chars first"
		ids+=("$id")
	done
	csv "${ids[@]}"
}

# the merchant: in LOAD_ZONE, always at its spawn point (w5_0_setup.sh's conditions), selling something; with its
# cheapest item -> "npc_id<TAB>zone_id<TAB>x<TAB>y<TAB>z<TAB>item name". The item is one the merchant always stocks
# for a bot (Client::BulkSendMerchantInventory, zone/client_process.cpp): probability 100, no level above 1, the
# warrior class bit, status 0 inside min/max_status, faction_required at the stock default -1100 or lower (any
# faction), no data bucket, no alternate currency, and no expansion or content flag rule
merchant_row() {
	local runtime=$1 r
	r=$(sql "SELECT n.id, z.zoneidnumber, s.x, s.y, s.z,
			(SELECT i.name FROM $(content)merchantlist m JOIN $(content)items i ON i.id = m.item
			 WHERE m.merchantid = n.merchant_id AND i.price > 0 AND i.nodrop <> 0 AND i.norent <> 0
			   AND m.probability >= 100 AND m.level_required <= 1 AND (m.classes_required & 1) <> 0
			   AND m.min_status <= 0 AND m.max_status >= 0 AND m.faction_required <= -1100
			   AND m.alt_currency_cost = 0 AND COALESCE(m.bucket_name, '') = ''
			   AND m.min_expansion <= 0 AND m.max_expansion = -1
			   AND COALESCE(m.content_flags, '') = '' AND COALESCE(m.content_flags_disabled, '') = ''
			 ORDER BY i.price, i.id LIMIT 1) AS cheapest
		FROM $(content)spawn2 s
		JOIN $(content)spawngroup sg ON sg.id = s.spawngroupID
		JOIN $(content)spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN $(content)npc_types n ON n.id = se.npcID
		JOIN $(content)zone z ON z.short_name = s.zone AND z.version = 0
		WHERE s.zone = $(sq "$LOAD_ZONE") AND s.version = 0 AND n.class = 41 AND n.merchant_id > 0 AND se.chance = 100
		  AND s.pathgrid = 0 AND s._condition = 0 AND se.min_time = 0 AND se.max_time = 0
		  AND sg.dist = 0 AND sg.min_x = 0 AND sg.max_x = 0 AND sg.min_y = 0 AND sg.max_y = 0
		  AND s.min_expansion <= 0 AND s.max_expansion = -1 AND se.min_expansion <= 0 AND se.max_expansion = -1
		  AND COALESCE(s.content_flags, '') = '' AND COALESCE(s.content_flags_disabled, '') = ''
		  AND COALESCE(se.content_flags, '') = '' AND COALESCE(se.content_flags_disabled, '') = ''
		  AND (SELECT COUNT(*) FROM $(content)spawnentry o WHERE o.spawngroupID = s.spawngroupID) = 1
		  AND NOT EXISTS (SELECT 1 FROM \`$runtime\`.spawn2_disabled d WHERE d.id = s.id AND d.disabled = 1)
		HAVING cheapest IS NOT NULL
		ORDER BY n.id LIMIT 1") || die "merchant query failed"
	[ -n "$r" ] || die "no merchant in $LOAD_ZONE that always stands at its spawn point and sells something (LOAD_ZONE)"
	echo "$r" | head -1
}

# the trade item: one of a kind (not stackable, no charges, no lore, no bag, no augment), tradeable, not food or drink
trade_item() {
	local r
	r=$(sql "SELECT id FROM $(content)items WHERE stackable = 0 AND maxcharges = 0 AND itemclass = 0 AND bagslots = 0
		AND augtype = 0 AND loregroup = 0 AND lore NOT LIKE '*%' AND nodrop <> 0 AND norent <> 0 AND price > 0
		AND itemtype NOT IN (14, 15)
		ORDER BY (name IN ('Rusty Dagger', 'Rusty Short Sword', 'Cloth Cap')) DESC, id LIMIT 1") || die "items query failed"
	[ -n "$r" ] || die "no one-of-a-kind tradeable item for the trades"
	echo "$r" | head -1
}
# food_item TYPE PREFERRED -> "id<TAB>charges<TAB>size" (a stack of up to 20)
food_item() {
	local r
	r=$(sql "SELECT id, LEAST(GREATEST(stacksize, 1), 20), size FROM $(content)items WHERE itemtype = $1 AND stackable = 1
		AND nodrop <> 0 AND norent <> 0 AND itemclass = 0 AND loregroup = 0
		ORDER BY (name = $(sq "$2")) DESC, id LIMIT 1") || die "items query failed"
	[ -n "$r" ] || die "no stackable item of type $1 (food 14, drink 15)"
	echo "$r" | head -1
}
# bag_item SIZE -> the id of a plain bag (small or large bag type, 2 slots or more, kept on camp) that holds items of
# SIZE: food and drink go into it, out of the general slots, because playprobe's --trade-with offers the first
# droppable non-bag item of the general slots (shop_probe.h pick_up) and its hunger eats from bags too
# (GameConnection::auto_consume). So a trade never moves food or drink, even a retried one after a trade whose commit
# went uncounted at the kill (then the giver has nothing left to offer but coin)
bag_item() {
	local r
	r=$(sql "SELECT id FROM $(content)items WHERE itemclass = 1 AND bagslots >= 2 AND bagsize >= $1 AND bagtype IN (0, 1)
		AND norent <> 0 AND loregroup = 0 AND lore NOT LIKE '*%' AND augtype = 0
		ORDER BY (name IN ('Backpack', 'Large Sack', 'Small Sack')) DESC, bagslots DESC, id LIMIT 1") || die "items query failed"
	[ -n "$r" ] || die "no bag that holds items of size $1"
	echo "$r" | head -1
}

prepare() {
	local ids gm_id runtime m trade food drink bag size text
	probes_running && die "a playprobe still plays one of the characters; they must be offline"
	settle
	runtime=$(load_runtime_db)
	ids=$(bot_ids)
	gm_id=$(val "SELECT id FROM account WHERE name = $(sq "$(gm_acct)")")
	[ -n "$gm_id" ] || die "no account $(gm_acct): run chars first"
	m=$(merchant_row "$runtime")
	trade=$(trade_item)
	food=$(food_item 14 'Iron Ration')
	drink=$(food_item 15 'Water Flask')
	size=$(echo "$food" | cut -f3)
	[ "$(echo "$drink" | cut -f3)" -le "$size" ] || size=$(echo "$drink" | cut -f3)
	bag=$(bag_item "$size")
	LOAD_SETUP_MERCHANT_NPC=$(echo "$m" | cut -f1)
	LOAD_SETUP_ZONE_ID=$(echo "$m" | cut -f2)
	LOAD_SETUP_TRADE_ITEM_ID=$trade
	LOAD_SETUP_FOOD_ITEM_ID=$(echo "$food" | cut -f1)
	LOAD_SETUP_DRINK_ITEM_ID=$(echo "$drink" | cut -f1)
	LOAD_SETUP_BAG_ITEM_ID=$bag
	# what the live scripts read: --shop any (the nearest merchant: the one the bots stand on), its cheapest item
	MERCHANT=any
	BUY_ITEM=$(echo "$m" | cut -f6)
	ZONE=$LOAD_ZONE
	text=$(render "$here/load_setup.sql" \
		GM_ACCOUNT_ID "$gm_id" BOT_IDS "$ids" ZONE_ID "$LOAD_SETUP_ZONE_ID" \
		X "$(echo "$m" | cut -f3)" Y "$(echo "$m" | cut -f4)" Z "$(echo "$m" | cut -f5)" \
		PLATINUM "${LOAD_PLATINUM:-100}" COPPER "${LOAD_COPPER:-50}" \
		TRADE_ITEM_ID "$trade" FOOD_ITEM_ID "$LOAD_SETUP_FOOD_ITEM_ID" FOOD_CHARGES "$(echo "$food" | cut -f2)" \
		DRINK_ITEM_ID "$LOAD_SETUP_DRINK_ITEM_ID" DRINK_CHARGES "$(echo "$drink" | cut -f2)" \
		BAG_SLOT "$LOAD_BAG_SLOT" BAG_ITEM_ID "$bag" FOOD_SLOT "$(bag_first "$LOAD_BAG_SLOT")" \
		DRINK_SLOT "$(($(bag_first "$LOAD_BAG_SLOT") + 1))")
	[ -z "$(echo "$text" | unfilled)" ] || die "load_setup.sql has unfilled values: $(echo "$text" | unfilled | tr '\n' ' ')"
	echo "$text" | db --batch >/dev/null || die "load_setup.sql failed (nothing was changed: it is one transaction)"
	save_env
	echo "prepared: $LOAD_COUNT bots in $LOAD_ZONE on merchant npc $LOAD_SETUP_MERCHANT_NPC (BUY_ITEM $BUY_ITEM)," \
		"trade item $trade in general1, bag $bag in general$((LOAD_BAG_SLOT - 22)) with food $LOAD_SETUP_FOOD_ITEM_ID and drink" \
		"$LOAD_SETUP_DRINK_ITEM_ID; GM $(gm_acct)"
}

# check: read only, waits for nothing. After a live run (W5-5b leaves its traders without their trade item, its
# fighters with loot or on corpses, food eaten) it reports what prepare must put back
check() {
	local missing=0 ids n left bag0
	m() { echo "$*"; missing=1; }
	[ -r "$bots_file" ] && [ "$(grep -c . "$bots_file")" -ge "$LOAD_COUNT" ] || { m "$bots_file lacks bots: run accounts"; return 1; }
	[ -n "${GM:-}" ] || { m "no GM in $env_file: run accounts"; return 1; }
	[ "$(spec_user "$GM")" = "$(gm_acct)" ] || { m "GM is account $(spec_user "$GM"), not $(gm_acct): run accounts"; return 1; }
	[ -n "${LOAD_SETUP_TRADE_ITEM_ID:-}" ] && [ -n "${BUY_ITEM:-}" ] || { m "not prepared: run prepare"; return 1; }
	ids=$(bot_ids)
	n=$(val "SELECT status FROM account WHERE name = $(sq "$(gm_acct)")")
	[ "${n:-0}" -ge 255 ] || m "the GM $(gm_acct) has status ${n:-?}, not 255: run prepare"
	n=$(val "SELECT COUNT(*) FROM character_data WHERE id IN ($ids) AND zone_id = $LOAD_SETUP_ZONE_ID")
	[ "$n" = "$LOAD_COUNT" ] || m "only $n of $LOAD_COUNT bots are in $LOAD_ZONE: run prepare"
	n=$(val "SELECT COUNT(*) FROM inventory WHERE character_id IN ($ids) AND slot_id = 23 AND item_id = $LOAD_SETUP_TRADE_ITEM_ID")
	[ "$n" = "$LOAD_COUNT" ] || m "only $n of $LOAD_COUNT bots have the trade item in general1: run prepare"
	[ -n "${LOAD_SETUP_BAG_ITEM_ID:-}" ] || { m "no bag in $env_file (prepared by an older load_setup.sh): run prepare"; return 1; }
	bag0=$(bag_first "$LOAD_BAG_SLOT")
	n=$(val "SELECT COUNT(*) FROM inventory WHERE character_id IN ($ids)
		AND ((slot_id = $LOAD_BAG_SLOT AND item_id = $LOAD_SETUP_BAG_ITEM_ID) OR (slot_id = $bag0 AND item_id = $LOAD_SETUP_FOOD_ITEM_ID)
		  OR (slot_id = $((bag0 + 1)) AND item_id = $LOAD_SETUP_DRINK_ITEM_ID))")
	[ "$n" = "$((3 * LOAD_COUNT))" ] || m "only $n of $((3 * LOAD_COUNT)) bag, food and drink rows in place (general$((LOAD_BAG_SLOT - 22))): run prepare"
	n=$(val "SELECT COUNT(*) FROM inventory WHERE character_id IN ($ids) AND (slot_id BETWEEN 23 AND 33 OR slot_id BETWEEN 4010 AND 6209)")
	[ "$n" = "$((4 * LOAD_COUNT))" ] || m "$n rows in the bots' general slots, bags and cursor, not $((4 * LOAD_COUNT)) (loot, buys or trades of a run): run prepare"
	n=$(val "SELECT COUNT(*) FROM character_currency WHERE id IN ($ids) AND copper + silver + gold + platinum > 0")
	[ "$n" = "$LOAD_COUNT" ] || m "only $n of $LOAD_COUNT bots have coin (a character_currency row): run prepare"
	n=$(val "SELECT COUNT(*) FROM hs_character_online WHERE character_id IN ($ids) AND state = 1")
	[ "${n:-0}" = 0 ] || m "$n bots hold a lease row (in game, or a crashed zone's): wait for them to go, or camp them"
	left=$(settle_remaining | cut -f1)
	[ "$left" = 0 ] || m "a probe ended less than Zone:ClientLinkdeadMS + ${LOAD_SETTLE_MARGIN:-60} s ago (a character may still be link-dead): run prepare, which waits $left s and writes the start state again"
	return $missing
}

show() {
	local i
	echo "secrets: $bots_file, $env_file"
	echo "host: $LOAD_HOST"
	echo "bots: $(bot_acct 0)..$(bot_acct $((LOAD_COUNT - 1))), characters $(bot_char 0)..$(bot_char $((LOAD_COUNT - 1)))"
	echo "GM: $(gm_acct), character $(gm_char)"
	echo "zone: $LOAD_ZONE (${LOAD_SETUP_ZONE_ID:-?}); merchant npc ${LOAD_SETUP_MERCHANT_NPC:-?}; BUY_ITEM ${BUY_ITEM:-?}"
	echo "items: trade ${LOAD_SETUP_TRADE_ITEM_ID:-?} (general1), bag ${LOAD_SETUP_BAG_ITEM_ID:-?} (general$((LOAD_BAG_SLOT - 22)))" \
		"holding food ${LOAD_SETUP_FOOD_ITEM_ID:-?} and drink ${LOAD_SETUP_DRINK_ITEM_ID:-?}"
	for ((i = 0; i < LOAD_COUNT && i < 20; i += 2)); do echo "  W5-5c pair $((i / 2)): $(bot_char "$i") and $(bot_char $((i + 1)))"; done
}

cleanup() {
	local dry=${1:-} names=() cids aids player runtime cols text suspects a
	probes_running && die "a playprobe still plays one of the characters; stop it first"
	[ "$dry" = --dry-run ] || settle
	for a in $(all_accts); do names+=("$a"); done
	aids=$(sql "SELECT id FROM account WHERE name IN ($(sq_list "${names[@]}"))") || die "account query failed"
	aids=$(csv "$aids")
	cids=
	if [ -n "$aids" ]; then
		cids=$(sql "SELECT id FROM character_data WHERE account_id IN ($aids)") || die "character query failed"
		cids=$(csv "$cids")
	fi
	player=$(val 'SELECT DATABASE()')
	runtime=$(load_runtime_db)
	cols=$(mktemp)
	# shellcheck disable=SC2064
	trap "rm -f '$cols'" RETURN
	sql "SELECT table_schema, table_name, column_name FROM information_schema.columns
		WHERE table_schema IN ($(sq_list "$player" "$runtime"))" >"$cols" || die "information_schema query failed"
	suspects=$(id_suspects "$cols" <({ char_tables "$root/common/database_schema.h"; extra_char_tables; }))
	[ -z "$suspects" ] || die "these tables of GetCharacterTables are deleted by id but have a character column, so their" \
		"id may not be the character's: $(echo "$suspects" | tr '\n' ' ')(map them in w5_0_setup.sh's char_tables)"
	text=$(cleanup_sql "$cols" "$player" "$runtime" "$cids" "$aids" "$(sq_list "${names[@]}")" "" "" "" "" 0 \
		"$root/common/database_schema.h")
	if [ -n "$cids" ]; then # the leases of the step 5 tables (W5-4a), if any are left
		q=$(resolve "$cols" hs_character_online character_id "$player") &&
			text=$(echo "$text" | sed "\$i DELETE FROM $q WHERE \`character_id\` IN ($cids);")
	fi
	if [ "$dry" = --dry-run ]; then
		echo "$text"
		return 0
	fi
	echo "$text" | db --batch >/dev/null || die "cleanup failed (nothing was changed: it is one transaction)"
	echo "removed: characters [${cids:-none}], accounts [${aids:-none}], ${#names[@]} login accounts"
	rm -f "$bots_file" "$env_file" && echo "deleted $bots_file and $env_file"
}

# ---------------------------------------------------------------------------------------------------------------

load_self_test() {
	local failed=0 i
	t() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: got '$2', want '$3'"; failed=1; fi; }
	t "bot account 0" "$(bot_acct 0)" w5load01
	t "bot account 29" "$(bot_acct 29)" w5load30
	t "bot character 0" "$(bot_char 0)" Wloadaa
	t "bot character 29" "$(bot_char 29)" Wloadbd
	t "GM account" "$(gm_acct)" w5loadgm
	for ((i = 0; i < 99; i++)); do
		valid_char_name "$(bot_char "$i")" && [[ $(bot_char "$i") =~ ^[A-Za-z]+$ ]] || { echo "FAIL $(bot_char "$i") is no valid name"; failed=1; }
	done
	echo "PASS 99 bot names are valid EQ names, letters only (W5-5c's check)"
	t "names differ" "$(for ((i = 0; i < 99; i++)); do bot_char "$i"; done | sort -u | wc -l)" 99
	valid_char_name "$(gm_char)" && echo "PASS GM name valid" || { echo "FAIL GM name"; failed=1; }
	t "spec pass" "$(spec_pass 'w5load01:Abc123:Wloadaa')" Abc123
	t "bots spec for" "$(printf 'w5load01:a:Wloadaa\nw5load02:b:Wloadab\n' | bots_spec_for w5load02)" w5load02:b:Wloadab
	t "bots spec for, none" "$(printf 'w5load01:a:Wloadaa\n' | bots_spec_for w5load011)" ""
	LOAD_COUNT=3
	t "all accounts" "$(all_accts | tr '\n' ' ')" "w5load01 w5load02 w5load03 w5loadgm "
	t "char for bot" "$(char_for w5load03)" Wloadac
	t "char for GM" "$(char_for w5loadgm)" Wldgm
	bash "$here/test/load_setup_mock.sh" || failed=1
	[ $failed = 0 ] && echo "self-test: all passed" || echo "self-test: FAILED"
	return $failed
}

case ${1:-} in
self-test) load_self_test; exit $? ;;
accounts | chars | prepare | check | all | show | cleanup) ;;
*) sed -n '2,48p' "$0"; exit 2 ;;
esac
trap 'exit 1' TERM
load_secrets_load
load_defaults
case $1 in
accounts) accounts ;;
chars) chars ;;
prepare) prepare ;;
check) if check; then echo "setup in place"; else exit 1; fi ;;
all) accounts && chars && prepare && { check && echo "setup in place"; } ;;
show) show ;;
cleanup) cleanup "${2:-}" ;;
esac
