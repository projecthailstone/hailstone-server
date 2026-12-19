-- Step 5 slice LOAD (docs/server/world-ha.md 6.11): puts the throwaway load characters of W5-5b's 30-bot hour
-- and W5-5c's 1,000 trades in place. Run by `load_setup.sh prepare` on the player database, which first fills in
-- every at-sign placeholder from its lookups (nothing here is typed by hand). The characters must be offline: a
-- zone that still holds one saves over these rows when it camps. Running it again sets the same state again.
START TRANSACTION;

-- the GM that sets the rules (#rules setdb, #reload rules global) is status 255; it is no bot
UPDATE `account` SET `status` = 255 WHERE `id` = @GM_ACCOUNT_ID@;

-- every bot in one zone, on the merchant's spawn point, spread over a 9 x 9 square (2 units apart) so the trade
-- pairs stand next to each other and --shop any finds that merchant first
UPDATE `character_data` SET `zone_id` = @ZONE_ID@, `zone_instance` = 0,
	`x` = @X@ + (`id` MOD 5) * 2 - 4, `y` = @Y@ + ((`id` DIV 5) MOD 5) * 2 - 4, `z` = @Z@, `heading` = 0
WHERE `id` IN (@BOT_IDS@);

-- coin for the merchant bots' buys (W5-5b) and the 1-copper trade offers (W5-5c); character creation makes the
-- row, the INSERT only covers a character whose row is missing
INSERT IGNORE INTO `character_currency` (`id`) SELECT `id` FROM `character_data` WHERE `id` IN (@BOT_IDS@);
UPDATE `character_currency` SET `platinum` = @PLATINUM@, `gold` = 0, `silver` = 0, `copper` = @COPPER@
WHERE `id` IN (@BOT_IDS@);

-- general slots, their bags, the cursor and its bag emptied; then general1 holds the trade item (non-stackable, not
-- food or drink, so a received item never merges into a stack) and general8 a bag with a food stack in its first slot
-- and a drink stack in its second. playprobe's --trade-with offers the first droppable non-bag item of the general
-- slots and never what is inside a bag, so no trade moves food or drink, not even a retry after a trade whose commit
-- went uncounted; playprobe's hunger eats from the bag (the W5-5c item check allows food and drink to fall)
DELETE FROM `inventory` WHERE `character_id` IN (@BOT_IDS@)
	AND (`slot_id` BETWEEN 23 AND 33 OR `slot_id` BETWEEN 4010 AND 6209);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
SELECT `id`, 23, @TRADE_ITEM_ID@, 1, 0, 0, '', 0 FROM `character_data` WHERE `id` IN (@BOT_IDS@);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
SELECT `id`, @BAG_SLOT@, @BAG_ITEM_ID@, 1, 0, 0, '', 0 FROM `character_data` WHERE `id` IN (@BOT_IDS@);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
SELECT `id`, @FOOD_SLOT@, @FOOD_ITEM_ID@, @FOOD_CHARGES@, 0, 0, '', 0 FROM `character_data` WHERE `id` IN (@BOT_IDS@);
INSERT INTO `inventory` (`character_id`, `slot_id`, `item_id`, `charges`, `color`, `instnodrop`, `custom_data`, `guid`)
SELECT `id`, @DRINK_SLOT@, @DRINK_ITEM_ID@, @DRINK_CHARGES@, 0, 0, '', 0 FROM `character_data` WHERE `id` IN (@BOT_IDS@);

COMMIT;
