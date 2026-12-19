#!/usr/bin/env bash
# Runs w5_0_setup.sh's accounts, prepare, check and cleanup against a fake docker and a fake database (no container,
# no DB) and checks what they would change. Called by `w5_0_setup.sh self-test`; exits 1 on a failure.
#
# The fake database answers each lookup by the text of the query (accounts 801-808, characters 9001-9008 in role
# order) and keeps every statement sent on stdin, which is what prepare and cleanup write.
set -u
here=$(cd "$(dirname "$0")" && pwd)
script="$here/../w5_0_setup.sh"
fake=$(mktemp -d)
trap 'rm -rf "$fake"' EXIT
mkdir -p "$fake/bin" "$fake/state" "$fake/logs" "$fake/probes" "$fake/setup_logs"
: >"$fake/state/logins"
failed=0
pass() { echo "PASS mock: $*"; }
fail() { echo "FAIL mock: $*"; failed=1; }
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
*pgrep*zone*) cat "$fake/state/zone_logs" 2>/dev/null ;;
*) exit 1 ;;
esac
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
idx() { echo " leader member trader seller guild newa newb clock " | tr ' ' '\n' | grep -n -x "$1" | cut -d: -f1 | head -1; }
case $q in
*"FROM login_accounts WHERE account_name = '"*)
	u=${q#*account_name = \'}; u=${u%%\'*}; grep -qx "$u" "$fake/state/logins" && echo 1 || echo 0 ;;
*"SELECT c.id FROM character_data c JOIN account a"*)
	n=${q#*a.name = \'w50}; n=${n%%\'*}; echo $((9000 + $(idx "$n") - 1)) ;;
*"SELECT id FROM account WHERE name = 'w50"*)
	n=${q#*name = \'w50}; n=${n%%\'*}; echo $((800 + $(idx "$n") - 1)) ;;
*"SELECT status FROM account"*) echo 255 ;;
*"FROM zone WHERE short_name = 'qeytoqrg'"*) printf '4\t1.5\t2.5\t3.5\n' ;;
*"FROM zone WHERE short_name = 'qeynos'"*) printf '1\t10\t20\t30\n' ;;
*"FROM zone WHERE short_name = 'bazaar'"*) printf '151\t-5\t-6\t-7\n' ;;
*"JOIN doors d ON d.zone = z.short_name"*"opentype IN (153, 155)"*) printf '151\t-104.5\t-348.5\t1.77\n' ;;
*"FROM zone WHERE short_name = 'qrg'"*) printf '3\t0\t0\t0\n' ;;
*"WHERE bagtype = 51 AND bagslots >= 3"*) printf '17899\t8\n' ;;
*"stackable = 1 ORDER BY"*) printf '13073\t20\n13005\t20\n' ;;
*"WHERE name = 'Bone Chips'"*) echo 13073 ;;
*"n.class = 41"*) printf '1234\t2\t100\t200\t-3\n' ;;
*"SELECT MIN(id) FROM guilds"*) echo 1 ;;
*"FROM rule_values WHERE rule_name = 'Zone:ClientLinkdeadMS'"*) echo 30000 ;;
*"merchantlist_temp WHERE itemid = 13073 AND zone_id = 2"*)
	# a player sold 4 to npc 1234 before the run; the test sale (state/sold) adds one there and a row at npc 1240
	if [ -e "$fake/state/sold" ]; then printf '1234\t3\t2\t0\t5\n1240\t1\t2\t0\t1\n'; else printf '1234\t3\t2\t0\t4\n'; fi ;;
*"COUNT(DISTINCT zone_id)"*) echo 2 ;;
*"SELECT COUNT(*)"*) echo 1 ;;
*"SELECT id FROM account WHERE name IN"*) seq 801 808 ;;
*"SELECT id FROM character_data WHERE account_id IN (801,802,803,804,805,806,807,808)"*) seq 9001 9008 ;;
*"SELECT DATABASE()"*) echo peq ;;
*"information_schema.columns"*)
	for t in character_data:id inventory:character_id trader:char_id guild_members:char_id guild_members:guild_id \
		group_id:character_id group_leaders:gid account:id account_ip:accid login_accounts:account_name \
		data_buckets:character_id data_buckets:account_id character_corpses:id character_corpses:charid \
		character_corpse_items:corpse_id character_parcels:id character_parcels:char_id character_parcels_containers:id \
		character_parcels_containers:parcels_id ${FAKE_EXTRA_COLS:-}; do
		printf 'peq\t%s\t%s\n' "${t%%:*}" "${t#*:}"
	done
	printf 'peq_runtime\tmerchantlist_temp\tnpcid\npeq_runtime\tinstance_list_player\tid\npeq_runtime\tinstance_list_player\tcharid\n' ;;
*) echo "fakedb: no answer for: $q" >&2; exit 1 ;;
esac
EOF
chmod +x "$fake/bin/docker" "$fake/bin/fakedb"

export PATH="$fake/bin:$PATH" MARIADB="$fake/bin/fakedb" W50_SECRETS="$fake/secrets/w50.env" W50_PROBES="$fake/probes" \
	W50_SETUP_LOGS="$fake/setup_logs"
unset W50_HOST W50_SELL_ITEM W50_CLOCK_ZONE W50_LEADER W50_MEMBER W50_TRADER W50_SELLER W50_GUILD W50_NEW_A W50_NEW_B \
	W50_CLOCK W50_GUILD_ID W50_RUNTIME_DB W50_CONTENT_DB W50_ACCOUNT_PREFIX W50_CHAR_PREFIX W50_SETTLE_MARGIN W50_SETTLE_MAX \
	FAKE_EXTRA_COLS 2>/dev/null

# accounts: eight login accounts, passwords only in the secrets file (mode 600)
out=$(bash "$script" accounts 2>&1)
echo "$out" >"$fake/logs/accounts.log"
[ "$(wc -l <"$fake/state/logins")" = 8 ] && pass "eight login accounts made" || fail "login accounts: $(cat "$fake/state/logins" | tr '\n' ' ')"
has "$fake/state/logins" w50newa "account names"
[ "$(stat -c %a "$W50_SECRETS")" = 600 ] && pass "secrets file is mode 600" || fail "secrets file mode $(stat -c %a "$W50_SECRETS")"
has "$W50_SECRETS" "W50_LEADER=w50leader:" "leader spec saved"
has "$W50_SECRETS" "W50_HOST=127.0.0.1:5999" "host saved with the Hailstorm login port"
leaked=0
while read -r p; do grep -qF "$p" "$fake/logs/accounts.log" && leaked=1; done <"$fake/state/passwords"
[ $leaked = 0 ] && pass "no password printed" || fail "a password was printed"
first=$(head -1 "$fake/state/passwords")
grep -qF "W50_LEADER=w50leader:$first:Wfzleader" "$W50_SECRETS" && pass "the saved password is the one the login account got" ||
	fail "saved password differs from the created one"
# a second run makes nothing new
bash "$script" accounts >/dev/null 2>&1
[ "$(wc -l <"$fake/state/logins")" = 8 ] && pass "accounts again: nothing new" || fail "accounts again made more"

# prepare and cleanup wait out the link-dead window after the last probe: a probe log just written (Zone:ClientLinkdeadMS
# 30 s here, plus the 60 s margin) is refused when the wait is longer than W50_SETTLE_MAX
w="$fake/state/written.sql"
echo x >"$fake/probes/leader.log"
W50_SETTLE_MAX=0 bash "$script" prepare >"$fake/logs/prepare0.log" 2>&1 && fail "prepare ran right after a probe" ||
	has "$fake/logs/prepare0.log" "may still be link-dead in a zone: wait" "prepare refuses within the link-dead window"
[ -s "$w" ] && fail "prepare wrote within the link-dead window" || pass "nothing written within the link-dead window"
W50_SETTLE_MAX=0 bash "$script" cleanup >"$fake/logs/cleanup0.log" 2>&1 && fail "cleanup ran right after a probe" ||
	has "$fake/logs/cleanup0.log" "may still be link-dead in a zone: wait" "cleanup refuses within the link-dead window"
W50_SETTLE_MAX=0 bash "$script" cleanup --dry-run >/dev/null 2>&1 && pass "a dry run does not wait" || fail "a dry run waited"
: >"$w"
touch -d '-91 seconds' "$fake/probes/leader.log"

# prepare: one transaction with every value filled in
bash "$script" prepare >"$fake/logs/prepare.log" 2>&1 || { fail "prepare failed"; cat "$fake/logs/prepare.log"; }
w="$fake/state/written.sql"
has "$w" 'UPDATE `account` SET `status` = 255 WHERE `id` IN (801,802,808);' "GM status for leader, member, clock"
has "$w" '`zone_id` = 4, `zone_instance` = 0,' "leader in qeytoqrg"
has "$w" '`x` = 1.5, `y` = 2.5, `z` = 3.5, `heading` = 0 WHERE `id` = 9001;' "leader at the safe point"
has "$w" '`zone_id` = 1, `zone_instance` = 0,' "member in qeynos"
has "$w" '`zone_id` = 151, `zone_instance` = 0,' "trader in the bazaar"
has "$w" '`x` = -104.5, `y` = -348.5, `z` = 1.77, `heading` = 0 WHERE `id` = 9003;' "trader on a stall, not the safe point"
has "$w" 'AND (`slot_id` = 32 OR `slot_id` BETWEEN 5810 AND 5817);' "satchel slot and its 8 bag slots cleared first"
has "$w" 'VALUES (9003, 32, 17899, 1, 0, 0, '"''"', 0),' "satchel in general10"
has "$w" '(9003, 5810, 13073, 20, 0, 0, '"''"', 0),' "first item in the satchel"
has "$w" '(9003, 5811, 13005, 20, 0, 0, '"''"', 0);' "second item in the satchel"
has "$w" '`x` = 100, `y` = 200, `z` = -3, `heading` = 0 WHERE `id` = 9004;' "seller on the merchant's spawn point"
has "$w" 'VALUES (9004, 32, 13073, 1, 0, 0, '"''"', 0);' "seller has the item"
has "$w" 'VALUES (9005, 1, 5, 0, 0, 0, 0, '"''"', 0, 0);' "guild member of guild 1"
has "$w" 'COMMIT;' "one transaction"
grep -q '@[A-Z_]*@' "$w" && fail "placeholders left" || pass "no placeholders left"
has "$W50_SECRETS" "W50_SETUP_MERCHANT_NPC=1234" "merchant npc saved for cleanup"
has "$W50_SECRETS" "W50_SETUP_SELL_ITEM_ID=13073" "sold item saved for cleanup"
has "$W50_SECRETS" "W50_SETUP_GUILD_CREATED=0" "an existing guild is not cleaned up"
has "$W50_SECRETS" "W50_SETUP_MERCHANT_BEFORE=1234/3/2/0/4" "merchantlist_temp snapshot saved"
mq=$(grep 'n.class = 41' "$fake/state/queries" | head -1)
for x in 's.pathgrid = 0' 's._condition = 0' 'sg.dist = 0' 'se.max_expansion = -1' "COALESCE(s.content_flags, '') = ''" \
	'WHERE o.spawngroupID = s.spawngroupID) = 1' '`peq_runtime`.spawn2_disabled d WHERE d.id = s.id AND d.disabled = 1'; do
	case $mq in *"$x"*) pass "merchant query: $x" ;; *) fail "merchant query lacks: $x" ;; esac
done
has "$W50_SECRETS" "W50_SETUP_SELL_ZONE_ID=2" "sell zone saved"
# a second prepare (after the sale) keeps the first snapshot
touch "$fake/state/sold"
bash "$script" prepare >/dev/null 2>&1 || fail "second prepare failed"
has "$W50_SECRETS" "W50_SETUP_MERCHANT_BEFORE=1234/3/2/0/4" "a second prepare keeps the first snapshot"

# check: ready, then the clock zone running
bash "$script" check >"$fake/logs/check.log" 2>&1 && has "$fake/logs/check.log" "setup in place" "check passes" ||
	{ fail "check failed"; cat "$fake/logs/check.log"; }
echo "qrg_version_0_inst_id_0_port_7003_300.log" >"$fake/state/zone_logs"
bash "$script" check >"$fake/logs/check2.log" 2>&1 && fail "check passed with the clock zone running" ||
	has "$fake/logs/check2.log" "W50_CLOCK_ZONE qrg is running" "check sees the clock zone running"
rm -f "$fake/state/zone_logs"
W50_CLOCK_ZONE=bazaar bash "$script" check >"$fake/logs/check3.log" 2>&1 && fail "a clock zone used by a role was taken" ||
	has "$fake/logs/check3.log" "also a role's zone" "clock zone must be no role's zone"

# cleanup --dry-run, then for real
: >"$w"
bash "$script" cleanup --dry-run >"$fake/logs/dry.sql" 2>&1 || { fail "cleanup --dry-run failed"; cat "$fake/logs/dry.sql"; }
[ -s "$w" ] && fail "dry run wrote to the database" || pass "dry run writes nothing"
d="$fake/logs/dry.sql"
ids=9001,9002,9003,9004,9005,9006,9007,9008
has "$d" "DELETE FROM \`peq\`.\`group_leaders\` WHERE \`gid\` IN (SELECT \`group_id\` FROM \`peq\`.\`group_id\` WHERE \`character_id\` IN ($ids));" "group leaders first"
has "$d" "DELETE FROM \`peq\`.\`inventory\` WHERE \`character_id\` IN ($ids);" "inventory"
has "$d" "DELETE FROM \`peq\`.\`trader\` WHERE \`char_id\` IN ($ids);" "trader rows"
has "$d" "DELETE FROM \`peq\`.\`guild_members\` WHERE \`char_id\` IN ($ids);" "guild membership"
has "$d" "DELETE FROM \`peq\`.\`character_data\` WHERE \`id\` IN ($ids);" "characters"
has "$d" "DELETE FROM \`peq_runtime\`.\`instance_list_player\` WHERE \`charid\` IN ($ids);" "a runtime table by its schema, by charid"
hasnt "$d" "\`instance_list_player\` WHERE \`id\`" "instance_list_player never by its instance id"
has "$d" "DELETE FROM \`peq\`.\`character_corpses\` WHERE \`charid\` IN ($ids);" "corpses by charid"
hasnt "$d" "\`character_corpses\` WHERE \`id\`" "corpses never by the corpse id"
has "$d" "DELETE FROM \`peq\`.\`character_corpse_items\` WHERE \`corpse_id\` IN (SELECT \`id\` FROM \`peq\`.\`character_corpses\` WHERE \`charid\` IN ($ids));" "corpse items by their corpse"
has "$d" "DELETE FROM \`peq\`.\`character_parcels_containers\` WHERE \`parcels_id\` IN (SELECT \`id\` FROM \`peq\`.\`character_parcels\` WHERE \`char_id\` IN ($ids));" "parcel containers by their parcel"
hasnt "$d" "\`character_parcels_containers\` WHERE \`id\`" "parcel containers never by their own id"
[ "$(grep -n 'character_corpse_items' "$d" | cut -d: -f1)" -lt "$(grep -n '^DELETE FROM `peq`.`character_corpses` WHERE' "$d" | cut -d: -f1)" ] &&
	pass "corpse items before their corpses" || fail "corpse items after their corpses"
has "$d" "DELETE FROM \`peq\`.\`data_buckets\` WHERE \`account_id\` IN (801,802,803,804,805,806,807,808);" "account buckets"
has "$d" "DELETE FROM \`peq\`.\`account\` WHERE \`id\` IN (801,802,803,804,805,806,807,808);" "accounts"
has "$d" "DELETE FROM \`peq\`.\`login_accounts\` WHERE \`account_name\` IN ('w50leader','w50member','w50trader','w50seller','w50guild','w50newa','w50newb','w50clock') AND \`source_loginserver\` = 'local';" "login accounts"
has "$d" "UPDATE \`peq_runtime\`.\`merchantlist_temp\` SET \`charges\` = 4 WHERE \`npcid\` = 1234 AND \`slot\` = 3 AND \`zone_id\` = 2 AND \`instance_id\` = 0 AND \`itemid\` = 13073;" "a player's earlier stock is set back, not deleted"
has "$d" "DELETE FROM \`peq_runtime\`.\`merchantlist_temp\` WHERE \`npcid\` = 1240 AND \`slot\` = 1 AND \`zone_id\` = 2 AND \`instance_id\` = 0 AND \`itemid\` = 13073;" "the sale's new row at another merchant goes"
hasnt "$d" "\`merchantlist_temp\` WHERE \`npcid\` = 1234 AND \`itemid\`" "no delete of a merchant's whole item stock"
hasnt "$d" "keyring" "a table the database lacks is skipped"
hasnt "$d" "\`guilds\`" "an existing guild is kept"
hasnt "$d" "\`guild_id\` =" "an existing guild's members are kept"
[ "$(grep -c '^DELETE' "$d")" -ge 12 ] && pass "$(grep -c '^DELETE' "$d") delete statements" || fail "few delete statements"
FAKE_EXTRA_COLS=character_auras:charid bash "$script" cleanup --dry-run >"$fake/logs/dry_suspect.log" 2>&1 &&
	fail "cleanup ran with a table whose id may not be the character's" ||
	has "$fake/logs/dry_suspect.log" "character_auras" "cleanup refuses a table deleted by id that has a character column"
bash "$script" cleanup >"$fake/logs/cleanup.log" 2>&1 || { fail "cleanup failed"; cat "$fake/logs/cleanup.log"; }
cmp -s <(cat "$d") "$w" && pass "cleanup runs the statements of its dry run" || fail "cleanup ran other statements"
[ -e "$W50_SECRETS" ] && fail "secrets file kept" || pass "secrets file deleted"

# a guild the script made goes too
mkdir -p "$fake/secrets"
printf 'W50_SETUP_GUILD_ID=77\nW50_SETUP_GUILD_CREATED=1\n' >"$W50_SECRETS"
bash "$script" cleanup --dry-run >"$fake/logs/dry2.sql" 2>&1
has "$fake/logs/dry2.sql" "DELETE FROM \`peq\`.\`guild_members\` WHERE \`guild_id\` = 77;" "the made guild's members go"

exit $failed
