#!/usr/bin/env bash
# Runs load_setup.sh's accounts, chars, prepare, check and cleanup against a fake docker, database and playprobe (no
# container, no DB, no client) and checks what they would change. Called by `load_setup.sh self-test`; exits 1 on a
# failure. LOAD_COUNT is 4 here: bots w5load01-04 (accounts 801-804, characters 9001-9004), the GM w5loadgm (899, 9099).
set -u
here=$(cd "$(dirname "$0")" && pwd)
script="$here/../load_setup.sh"
fake=$(mktemp -d)
trap 'rm -rf "$fake"' EXIT
mkdir -p "$fake/bin" "$fake/state" "$fake/logs" "$fake/probes" "$fake/setup_logs"
: >"$fake/state/logins"
: >"$fake/state/chars"
failed=0
pass() { echo "PASS load mock: $*"; }
fail() { echo "FAIL load mock: $*"; failed=1; }
has() { grep -qF -- "$2" "$1" && pass "$3" || { fail "$3 (no '$2' in ${1##*/})"; sed 's/^/    /' "$1" | head -60; }; }
hasnt() { grep -qF -- "$2" "$1" && fail "$3 ('$2' in ${1##*/})" || pass "$3"; }

cat >"$fake/bin/docker" <<EOF
#!/usr/bin/env bash
fake=$fake
EOF
cat >>"$fake/bin/docker" <<'EOF'
[ "$1" = exec ] || exit 1
shift
while [ "${1#-}" != "$1" ]; do shift; done
shift # the container
case "$*" in
*login-user:create*) echo "$5" >>"$fake/state/logins"; echo "$6" >>"$fake/state/passwords" ;;
*hailstorm.json*) echo '{ "database": { "runtime_schema": "peq_runtime" } }' ;;
*eqemu_config.json*) echo '{}' ;;
*) exit 1 ;;
esac
EOF

# playprobe HOST USER PASS --create NAME --char NAME --seconds N: makes the character
cat >"$fake/bin/playprobe" <<EOF
#!/usr/bin/env bash
fake=$fake
EOF
cat >>"$fake/bin/playprobe" <<'EOF'
echo "$2 $3" >>"$fake/state/probe_logins"
[ "$4" = --create ] && echo "$5" >>"$fake/state/chars"
echo "  in qeynos2 (North Qeynos): 100 spawns"
EOF

cat >"$fake/bin/fakedb" <<EOF
#!/usr/bin/env bash
fake=$fake
EOF
cat >>"$fake/bin/fakedb" <<'EOF'
q=
while [ $# -gt 0 ]; do [ "$1" = -e ] && { q=$2; shift; }; shift; done
if [ -z "$q" ]; then cat >>"$fake/state/written.sql"; exit 0; fi
q=$(echo "$q" | tr -s '\n\t' '  ')
echo "$q" >>"$fake/state/queries"
char_made() { grep -qx "$1" "$fake/state/chars"; }
case $q in
*"FROM login_accounts WHERE account_name = '"*)
	u=${q#*account_name = \'}; u=${u%%\'*}; grep -qx "$u" "$fake/state/logins" && echo 1 || echo 0 ;;
*"SELECT COUNT(*) FROM character_data c JOIN account a"*|*"SELECT COUNT(*) FROM character_data WHERE name = '"*)
	n=${q#*name = \'}; n=${n%%\'*}; char_made "$n" && echo 1 || echo 0 ;;
*"SELECT c.id FROM character_data c JOIN account a"*)
	n=${q#*a.name = \'w5load}; n=${n%%\'*}; char_made "$(echo "$q" | sed "s/.*c.name = '\([A-Za-z]*\)'.*/\1/")" && echo $((9000 + 10#$n)) ;;
*"SELECT id FROM account WHERE name = 'w5loadgm'"*) echo 899 ;;
*"SELECT status FROM account"*) echo 255 ;;
*"FROM rule_values WHERE rule_name = 'Zone:ClientLinkdeadMS'"*) echo 30000 ;;
*"n.class = 41"*) printf '1234\t2\t100\t200\t-3\tRoasted Mutton\n' ;;
*"stackable = 0 AND maxcharges = 0"*) echo 5013 ;;
*"itemtype = 14 AND stackable = 1"*) printf '13008\t20\t1\n' ;;
*"itemtype = 15 AND stackable = 1"*) printf '13006\t20\t2\n' ;;
*"itemclass = 1 AND bagslots >= 2 AND bagsize >= 2 "*) echo 17005 ;;
*"FROM inventory WHERE character_id IN"*"slot_id = 23 AND item_id"*) echo 4 ;;
*"FROM inventory WHERE character_id IN"*"slot_id = 30 AND item_id"*) echo 12 ;;
*"FROM inventory WHERE character_id IN"*"slot_id BETWEEN 23 AND 33"*) cat "$fake/state/inv_rows" 2>/dev/null || echo 16 ;;
*"FROM hs_character_online"*) echo 0 ;;
*"SELECT COUNT(*) FROM character_data WHERE id IN"*|*"SELECT COUNT(*) FROM character_currency"*) echo 4 ;;
*"SELECT id FROM account WHERE name IN"*) printf '801\n802\n803\n804\n899\n' ;;
*"SELECT id FROM character_data WHERE account_id IN (801,802,803,804,899)"*) printf '9001\n9002\n9003\n9004\n9099\n' ;;
*"SELECT DATABASE()"*) echo peq ;;
*"information_schema.columns"*)
	for t in character_data:id inventory:character_id trader:char_id guild_members:char_id group_id:character_id \
		group_leaders:gid account:id account_ip:accid login_accounts:account_name data_buckets:character_id \
		data_buckets:account_id character_corpses:id character_corpses:charid character_corpse_items:corpse_id \
		hs_character_online:character_id; do
		printf 'peq\t%s\t%s\n' "${t%%:*}" "${t#*:}"
	done ;;
*) echo "fakedb: no answer for: $q" >&2; exit 1 ;;
esac
EOF
chmod +x "$fake/bin/docker" "$fake/bin/fakedb" "$fake/bin/playprobe"

export PATH="$fake/bin:$PATH" MARIADB="$fake/bin/fakedb" LOAD_DIR="$fake/secrets" LOAD_COUNT=4 LOAD_OFFLINE_WAIT=0 \
	LOAD_LOGIN_GAP=0 LOAD_SETUP_LOGS="$fake/setup_logs" LOAD_PROBE_LOGS="$fake/probes" EQ_GAME_DIR="$fake" PLAYPROBE=playprobe
unset LOAD_HOST LOAD_ZONE LOAD_CONTENT_DB LOAD_RUNTIME_DB LOAD_ACCOUNT_PREFIX LOAD_CHAR_PREFIX LOAD_GM_CHAR GM MERCHANT \
	BUY_ITEM ZONE BOTS_FILE LOAD_SETTLE_MARGIN LOAD_SETTLE_MAX 2>/dev/null
bots="$LOAD_DIR/bots.txt" env="$LOAD_DIR/load.env"

# accounts: four bots and a GM, passwords only in the two secrets files (mode 600). A GM spec of another run (W5-0's)
# left in the environment is ignored, not made the GM's password or a line of bots.txt
GM=w50leader:Oldpass1:Wfzleader bash "$script" accounts >"$fake/logs/accounts.log" 2>&1 || { fail "accounts failed"; cat "$fake/logs/accounts.log"; }
[ "$(wc -l <"$fake/state/logins")" = 5 ] && pass "five login accounts made" || fail "login accounts: $(tr '\n' ' ' <"$fake/state/logins")"
has "$fake/state/logins" w5loadgm "the GM's login account"
[ "$(stat -c %a "$bots")" = 600 ] && [ "$(stat -c %a "$env")" = 600 ] && pass "secrets files are mode 600" ||
	fail "secrets file modes $(stat -c %a "$bots") $(stat -c %a "$env")"
[ "$(stat -c %a "$LOAD_DIR")" = 700 ] && pass "secrets directory is mode 700" || fail "secrets directory mode $(stat -c %a "$LOAD_DIR")"
[ "$(wc -l <"$bots")" = 4 ] && pass "bots.txt has the four bots, not the GM" || fail "bots.txt has $(wc -l <"$bots") lines"
grep -qE '^w5load01:[A-Za-z0-9]{20}:Wloadaa$' "$bots" && grep -qE '^w5load04:[A-Za-z0-9]{20}:Wloadad$' "$bots" &&
	pass "bots.txt lines are account:password:Character, in order" || fail "bots.txt format"
[ "$(head -1 "$bots" | cut -d: -f1)" = w5load01 ] && pass "bots.txt starts with bot 1" || fail "bots.txt order"
has "$env" "GM=w5loadgm:" "the GM's spec in load.env"
hasnt "$env" "w50leader" "another run's GM from the environment is not saved"
hasnt "$bots" "w50leader" "another run's GM from the environment is not in bots.txt"
hasnt "$fake/state/passwords" "Oldpass1" "another run's GM password is not given to the GM's login account"
has "$fake/logs/accounts.log" "ignoring GM of account w50leader" "the foreign GM is reported"
has "$env" "BOTS_FILE=$bots" "BOTS_FILE in load.env"
has "$env" "LOAD_HOST=127.0.0.1:5999" "host saved with the Hailstorm login port"
leaked=0
while read -r p; do grep -qF "$p" "$fake/logs/accounts.log" && leaked=1; done <"$fake/state/passwords"
[ $leaked = 0 ] && pass "no password printed" || fail "a password was printed"
first=$(head -1 "$fake/state/passwords")
grep -qxF "w5load01:$first:Wloadaa" "$bots" && pass "the saved password is the one the login account got" ||
	fail "saved password differs from the created one"
bash "$script" accounts >/dev/null 2>&1
[ "$(wc -l <"$fake/state/logins")" = 5 ] && pass "accounts again: nothing new" || fail "accounts again made more"
[ "$(wc -l <"$bots")" = 4 ] && pass "accounts again keeps bots.txt" || fail "accounts again changed bots.txt"
# a login account with no password in the secrets files is refused, not overwritten
echo w5load05 >>"$fake/state/logins"
LOAD_COUNT=5 bash "$script" accounts >"$fake/logs/accounts5.log" 2>&1 && fail "an unknown login account was taken" ||
	has "$fake/logs/accounts5.log" "exists but the secrets files have no password" "a foreign login account is refused"
sed -i '$d' "$fake/state/logins"

# chars: one playprobe --create login each, the GM included
bash "$script" chars >"$fake/logs/chars.log" 2>&1 || { fail "chars failed"; cat "$fake/logs/chars.log"; }
[ "$(wc -l <"$fake/state/chars")" = 5 ] && pass "five characters made" || fail "characters: $(tr '\n' ' ' <"$fake/state/chars")"
has "$fake/state/chars" Wldgm "the GM's character"
grep -qxF "w5load01 $first" "$fake/state/probe_logins" && pass "playprobe logs in with the saved password" || fail "playprobe password"
leaked=0
while read -r p; do grep -qF "$p" "$fake/logs/chars.log" && leaked=1; done <"$fake/state/passwords"
[ $leaked = 0 ] && pass "chars prints no password" || fail "chars printed a password"
: >"$fake/state/probe_logins"
bash "$script" chars >/dev/null 2>&1
[ -s "$fake/state/probe_logins" ] && fail "chars again logged in" || pass "chars again: nothing new"

# prepare waits out the link-dead window after the last probe
w="$fake/state/written.sql"
echo x >"$fake/probes/bot0.1.log"
LOAD_SETTLE_MAX=0 bash "$script" prepare >"$fake/logs/prepare0.log" 2>&1 && fail "prepare ran right after a probe" ||
	has "$fake/logs/prepare0.log" "may still be link-dead in a zone: wait" "prepare refuses within the link-dead window"
[ -s "$w" ] && fail "prepare wrote within the link-dead window" || pass "nothing written within the link-dead window"
touch -d '-200 seconds' "$fake/probes/bot0.1.log" "$fake/setup_logs"/*.log

# prepare: one transaction with every value filled in
bash "$script" prepare >"$fake/logs/prepare.log" 2>&1 || { fail "prepare failed"; cat "$fake/logs/prepare.log"; }
ids=9001,9002,9003,9004
has "$w" 'UPDATE `account` SET `status` = 255 WHERE `id` = 899;' "GM status for the GM only"
has "$w" '`zone_id` = 2, `zone_instance` = 0,' "bots in the merchant's zone"
has "$w" '`x` = 100 + (`id` MOD 5) * 2 - 4, `y` = 200 + ((`id` DIV 5) MOD 5) * 2 - 4, `z` = -3' "bots around the merchant's spawn point"
has "$w" "WHERE \`id\` IN ($ids);" "the four bots, not the GM"
has "$w" '`platinum` = 100, `gold` = 0, `silver` = 0, `copper` = 50' "coin"
has "$w" "INSERT IGNORE INTO \`character_currency\` (\`id\`) SELECT \`id\` FROM \`character_data\` WHERE \`id\` IN ($ids);" "a missing currency row is made"
has "$w" 'AND (`slot_id` BETWEEN 23 AND 33 OR `slot_id` BETWEEN 4010 AND 6209);' "general slots, bags and cursor cleared first"
has "$w" "SELECT \`id\`, 23, 5013, 1, 0, 0, '', 0" "the trade item in general1"
has "$w" "SELECT \`id\`, 30, 17005, 1, 0, 0, '', 0" "a bag in general8"
has "$w" "SELECT \`id\`, 5410, 13008, 20, 0, 0, '', 0" "food in the bag's first slot (not a general slot playprobe trades from)"
has "$w" "SELECT \`id\`, 5411, 13006, 20, 0, 0, '', 0" "drink in the bag's second slot"
hasnt "$w" "SELECT \`id\`, 24," "nothing else in the general slots"
has "$env" "LOAD_SETUP_BAG_ITEM_ID=17005" "bag saved"
bq=$(grep 'itemclass = 1 AND bagslots' "$fake/state/queries" | head -1)
for x in 'bagsize >= 2 ' 'bagtype IN (0, 1)' 'norent <> 0'; do
	case $bq in *"$x"*) pass "bag query: $x (the larger of food and drink sizes)" ;; *) fail "bag query lacks: $x" ;; esac
done
has "$w" 'COMMIT;' "one transaction"
hasnt "$w" "9099" "the GM's character is not moved or changed"
grep -q '@[A-Z_]*@' "$w" && fail "placeholders left" || pass "no placeholders left"
has "$env" "MERCHANT=any" "MERCHANT for w5_5b_units.sh"
has "$env" "BUY_ITEM=Roasted\\ Mutton" "BUY_ITEM: the merchant's cheapest item"
has "$env" "ZONE=qeynos2" "ZONE"
has "$env" "LOAD_SETUP_TRADE_ITEM_ID=5013" "trade item saved"
tq=$(grep 'stackable = 0 AND maxcharges = 0' "$fake/state/queries" | head -1)
for x in 'itemtype NOT IN (14, 15)' 'loregroup = 0' "lore NOT LIKE '*%'" 'nodrop <> 0' 'bagslots = 0' 'augtype = 0'; do
	case $tq in *"$x"*) pass "trade item query: $x" ;; *) fail "trade item query lacks: $x" ;; esac
done
mq=$(grep 'n.class = 41' "$fake/state/queries" | head -1)
for x in 's.pathgrid = 0' 'sg.dist = 0' 'WHERE o.spawngroupID = s.spawngroupID) = 1' '`peq_runtime`.spawn2_disabled d' \
	'HAVING cheapest IS NOT NULL' 'm.probability >= 100' 'm.level_required <= 1' '(m.classes_required & 1) <> 0' \
	'm.min_status <= 0 AND m.max_status >= 0' 'm.faction_required <= -1100' 'm.alt_currency_cost = 0' \
	"COALESCE(m.bucket_name, '') = ''" 'm.min_expansion <= 0 AND m.max_expansion = -1' "COALESCE(m.content_flags, '') = ''"; do
	case $mq in *"$x"*) pass "merchant query: $x" ;; *) fail "merchant query lacks: $x" ;; esac
done

# check (with a foreign GM in the environment: load.env's is used)
GM=w50leader:Oldpass1:Wfzleader bash "$script" check >"$fake/logs/check.log" 2>&1 &&
	has "$fake/logs/check.log" "setup in place" "check passes" || { fail "check failed"; cat "$fake/logs/check.log"; }
# a GM of another account in load.env itself is no GM: check says so
cp "$env" "$fake/env.saved"
sed -i 's/^GM=w5loadgm:/GM=w50leader:/' "$env"
bash "$script" check >"$fake/logs/check_gm.log" 2>&1 && fail "check passed with another account's GM" ||
	has "$fake/logs/check_gm.log" "no GM in" "check refuses another account's GM in load.env"
cp "$fake/env.saved" "$env"
# after a live run: loot in the general slots and a probe that just ended. check reports both and waits for nothing
echo 19 >"$fake/state/inv_rows"
echo x >"$fake/probes/bot3.1.log"
s0=$(date +%s)
bash "$script" check >"$fake/logs/check_run.log" 2>&1 && fail "check passed after a run" || {
	has "$fake/logs/check_run.log" "19 rows in the bots' general slots, bags and cursor, not 16" "check catches loot left from a run"
	has "$fake/logs/check_run.log" "run prepare, which waits" "check reports the link-dead window and sends to prepare"
}
[ $(($(date +%s) - s0)) -lt 5 ] && pass "check does not wait" || fail "check waited"
rm -f "$fake/state/inv_rows"
touch -d '-200 seconds' "$fake/probes/bot3.1.log"

# cleanup --dry-run, then for real
: >"$w"
bash "$script" cleanup --dry-run >"$fake/logs/dry.sql" 2>&1 || { fail "cleanup --dry-run failed"; cat "$fake/logs/dry.sql"; }
[ -s "$w" ] && fail "dry run wrote to the database" || pass "dry run writes nothing"
d="$fake/logs/dry.sql"
cids=9001,9002,9003,9004,9099
has "$d" "DELETE FROM \`peq\`.\`inventory\` WHERE \`character_id\` IN ($cids);" "inventory"
has "$d" "DELETE FROM \`peq\`.\`character_data\` WHERE \`id\` IN ($cids);" "characters, the GM's included"
has "$d" "DELETE FROM \`peq\`.\`character_corpses\` WHERE \`charid\` IN ($cids);" "the fighters' corpses"
has "$d" "DELETE FROM \`peq\`.\`hs_character_online\` WHERE \`character_id\` IN ($cids);" "lease rows"
has "$d" "DELETE FROM \`peq\`.\`account\` WHERE \`id\` IN (801,802,803,804,899);" "accounts"
has "$d" "DELETE FROM \`peq\`.\`login_accounts\` WHERE \`account_name\` IN ('w5load01','w5load02','w5load03','w5load04','w5loadgm') AND \`source_loginserver\` = 'local';" "login accounts"
[ "$(head -1 "$d")" = "START TRANSACTION;" ] && [ "$(tail -1 "$d")" = "COMMIT;" ] && pass "one transaction" || fail "not one transaction"
hasnt "$d" "merchantlist_temp" "no merchant stock touched"
hasnt "$d" "\`guilds\`" "no guild touched"
bash "$script" cleanup >"$fake/logs/cleanup.log" 2>&1 || { fail "cleanup failed"; cat "$fake/logs/cleanup.log"; }
cmp -s "$d" "$w" && pass "cleanup runs the statements of its dry run" || fail "cleanup ran other statements"
[ -e "$bots" ] || [ -e "$env" ] && fail "secrets files kept" || pass "secrets files deleted"

exit $failed
