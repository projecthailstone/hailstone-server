-- Step 5 slice W5-0 (docs/server/world-ha.md 1.8): puts the throwaway characters of the world-restart measurement
-- in place. Run by `w5_0_setup.sh prepare` on the player database, which first fills in every at-sign placeholder
-- from its lookups (nothing here is typed by hand). The characters must be offline: a zone that still holds one
-- saves over these rows when it camps. Running it again sets the same state again.
START TRANSACTION;

-- leader, member and clock are GMs (#zone and #time; w5_0_scenario.sh's header)
UPDATE `account` SET `status` = 255 WHERE `id` IN (@GM_ACCOUNT_IDS@);

-- leader and member in two different zones, so the group invite crosses zones through world
UPDATE `character_data` SET `zone_id` = @LEADER_ZONE_ID@, `zone_instance` = 0,
	`x` = @LEADER_X@, `y` = @LEADER_Y@, `z` = @LEADER_Z@, `heading` = 0 WHERE `id` = @LEADER_ID@;
UPDATE `character_data` SET `zone_id` = @MEMBER_ZONE_ID@, `zone_instance` = 0,
	`x` = @MEMBER_X@, `y` = @MEMBER_Y@, `z` = @MEMBER_Z@, `heading` = 0 WHERE `id` = @MEMBER_ID@;

-- the trader in the bazaar, with a Trader's Satchel in its last general slot and priced-later items in it
-- (playprobe --trader prices every satchel item and starts trader mode)
UPDATE `character_data` SET `zone_id` = @BAZAAR_ZONE_ID@, `zone_instance` = 0,
	`x` = @BAZAAR_X@, `y` = @BAZAAR_Y@, `z` = @BAZAAR_Z@, `heading` = 0 WHERE `id` = @TRADER_ID@;
DELETE FROM `inventory` WHERE `character_id` = @TRADER_ID@
	AND (`slot_id` = @BAG_SLOT@ OR `slot_id` BETWEEN @BAG_FIRST@ AND @BAG_LAST@);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
VALUES (@TRADER_ID@, @BAG_SLOT@, @SATCHEL_ID@, 1, 0, 0, '', 0)@TRADER_ITEM_ROWS@;

-- the seller on a merchant's spawn point, with one item the merchant does not stock (so the sale writes a
-- merchantlist_temp row)
UPDATE `character_data` SET `zone_id` = @SELL_ZONE_ID@, `zone_instance` = 0,
	`x` = @SELL_X@, `y` = @SELL_Y@, `z` = @SELL_Z@, `heading` = 0 WHERE `id` = @SELLER_ID@;
DELETE FROM `inventory` WHERE `character_id` = @SELLER_ID@
	AND (`slot_id` = @BAG_SLOT@ OR `slot_id` BETWEEN @BAG_FIRST@ AND @BAG_LAST@);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
VALUES (@SELLER_ID@, @BAG_SLOT@, @SELL_ITEM_ID@, @SELL_CHARGES@, 0, 0, '', 0);
-- the merchant's primary faction ally for the seller (empty when the merchant has none), so it deals
@SELLER_FACTION_SQL@

-- the guild member (rank 5, member)
REPLACE INTO `guild_members` (`char_id`, `guild_id`, `rank`, `tribute_enable`, `total_tribute`, `last_tribute`,
	`banker`, `public_note`, `alt`, `online`)
VALUES (@GUILD_CHAR_ID@, @GUILD_ID@, 5, 0, 0, 0, 0, '', 0, 0);

COMMIT;
