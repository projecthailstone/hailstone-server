/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

#include "common/database/database_update.h"
#include "common/hailstone/fellowship_kits.h"
#include "common/hs_counters.h"
#include "common/hs_ground_items.h"
#include "common/hs_zone_effects.h"
#include "common/hs_zone_owner.h"
#include "common/hs_process_events.h"
#include "common/hs_placement.h"
#include "common/hs_content_hold.h"
#include "common/hs_reload_generation.h"
#include "common/hs_lease.h"
#include "common/hs_save_policy.h"
#include "common/hs_world_container.h"

#include <vector>

std::vector<ManifestEntry> manifest_entries_custom = {
	// Player housing (zone/housing.cpp), ported from The Second Calling community release (GPL-3).
	// Tables only; neighborhoods, plots, definitions and prices are seeded by the server's own script.
	ManifestEntry{
		.version = 1,
		.description = "2026_12_08_house_tables",
		.check = "SHOW TABLES LIKE 'house_id_seq'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `house_definition` (
  `id` int(10) unsigned NOT NULL,
  `name` varchar(64) NOT NULL DEFAULT '',
  `capacity` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'wire f04: items the estate holds',
  `vault_capacity` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'wire f05',
  `pet_capacity` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'wire f12',
  `f01` int(10) unsigned NOT NULL DEFAULT 0,
  `f02` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'price cost set',
  `f03` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'upkeep cost set',
  `f06` int(10) unsigned NOT NULL DEFAULT 0,
  `f07` int(10) unsigned NOT NULL DEFAULT 0,
  `f08` int(10) unsigned NOT NULL DEFAULT 0,
  `f09` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'type: 4 plot, 5 neighborhood, 8 guild plot',
  `f10` int(10) unsigned NOT NULL DEFAULT 0,
  `f11` int(10) unsigned NOT NULL DEFAULT 0,
  `f13` int(10) unsigned NOT NULL DEFAULT 0,
  `f14` int(10) unsigned NOT NULL DEFAULT 0,
  `f15` int(10) unsigned NOT NULL DEFAULT 0,
  `f16` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_cost` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT COMMENT 'the entry key the client sends back on purchase',
  `cost_set_id` int(10) unsigned NOT NULL DEFAULT 0,
  `sort_order` int(10) unsigned NOT NULL DEFAULT 0,
  `display_currency` int(10) unsigned NOT NULL DEFAULT 0,
  `display_b` int(10) unsigned NOT NULL DEFAULT 0,
  `display_amount` bigint(20) unsigned NOT NULL DEFAULT 0,
  `charge_currency` int(10) unsigned NOT NULL DEFAULT 0 COMMENT '0 coin, else alternate currency id',
  `charge_amount` bigint(20) unsigned NOT NULL DEFAULT 0 COMMENT 'copper when charge_currency is 0',
  `period_days` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'upkeep period, 0 for a price',
  PRIMARY KEY (`id`),
  KEY `idx_set` (`cost_set_id`, `sort_order`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_neighborhood` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `name` varchar(64) NOT NULL DEFAULT '',
  `zone` varchar(32) NOT NULL DEFAULT 'neighborhood',
  `instance_id` int(10) unsigned NOT NULL DEFAULT 0,
  `owner_type` tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT '0 public, 8 guild',
  `owner_id` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  KEY `idx_zone_instance` (`zone`, `instance_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_plot` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `parent_id` int(10) unsigned NOT NULL DEFAULT 0,
  `neighborhood_id` int(10) unsigned NOT NULL DEFAULT 0,
  `zone` varchar(32) NOT NULL DEFAULT 'neighborhood',
  `door_id` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'doors.doorid of the lot square',
  `definition_id` int(10) unsigned NOT NULL DEFAULT 0,
  `address` varchar(64) NOT NULL DEFAULT '',
  `x` float NOT NULL DEFAULT 0,
  `y` float NOT NULL DEFAULT 0,
  `z` float NOT NULL DEFAULT 0,
  `heading` float NOT NULL DEFAULT 0,
  `icon` int(10) unsigned NOT NULL DEFAULT 3337,
  `owner_type` tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT '0 vacant, 4 player, 8 guild',
  `owner_id` int(10) unsigned NOT NULL DEFAULT 0,
  `owner_name` varchar(64) NOT NULL DEFAULT '',
  `purchased_at` datetime DEFAULT NULL,
  `upkeep_paid_until` datetime DEFAULT NULL COMMENT 'when the escrow was last charged',
  `expired_since` datetime DEFAULT NULL,
  `last_visit` datetime DEFAULT NULL,
  `escrow_balance` bigint(20) unsigned NOT NULL DEFAULT 0 COMMENT 'copper',
  PRIMARY KEY (`id`),
  KEY `idx_neighborhood` (`neighborhood_id`),
  KEY `idx_owner` (`owner_type`, `owner_id`),
  KEY `idx_zone_door` (`zone`, `door_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_object` (
  `id` int(10) unsigned NOT NULL COMMENT 'from house_id_seq; the object key on the wire',
  `real_estate_id` int(10) unsigned NOT NULL DEFAULT 0,
  `item_id` int(10) unsigned NOT NULL DEFAULT 0,
  `charges` int(11) NOT NULL DEFAULT 1,
  `actor_tag` varchar(64) NOT NULL DEFAULT '',
  `x` float NOT NULL DEFAULT 0 COMMENT 'client actor order: server y',
  `y` float NOT NULL DEFAULT 0 COMMENT 'client actor order: server x',
  `z` float NOT NULL DEFAULT 0,
  `heading` float NOT NULL DEFAULT 0,
  `pitch` float NOT NULL DEFAULT 0,
  `roll` float NOT NULL DEFAULT 0,
  `scale` float NOT NULL DEFAULT 1,
  `is_npc` tinyint(3) unsigned NOT NULL DEFAULT 0,
  `aug_1` int(10) unsigned NOT NULL DEFAULT 0,
  `aug_2` int(10) unsigned NOT NULL DEFAULT 0,
  `aug_3` int(10) unsigned NOT NULL DEFAULT 0,
  `aug_4` int(10) unsigned NOT NULL DEFAULT 0,
  `aug_5` int(10) unsigned NOT NULL DEFAULT 0,
  `aug_6` int(10) unsigned NOT NULL DEFAULT 0,
  `color` int(10) unsigned NOT NULL DEFAULT 0,
  `attuned` tinyint(1) NOT NULL DEFAULT 0,
  `custom_data` text DEFAULT NULL,
  `ornament_icon` int(10) unsigned NOT NULL DEFAULT 0,
  `ornament_idfile` int(10) unsigned NOT NULL DEFAULT 0,
  `ornament_hero_model` int(11) NOT NULL DEFAULT 0,
  `placed_by` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'character id',
  `placed_at` datetime NOT NULL DEFAULT current_timestamp(),
  `stored_in` tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT '0 placed, 3 the yard storage',
  PRIMARY KEY (`id`),
  KEY `idx_real_estate` (`real_estate_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_access` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `real_estate_id` int(10) unsigned NOT NULL,
  `character_id` int(10) unsigned NOT NULL,
  `character_name` varchar(64) NOT NULL DEFAULT '',
  `group_index` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  UNIQUE KEY `plot_char` (`real_estate_id`, `character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_group_access` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `real_estate_id` int(10) unsigned NOT NULL,
  `group_index` int(10) unsigned NOT NULL,
  `granted` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  UNIQUE KEY `plot_group` (`real_estate_id`, `group_index`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_club_access` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `real_estate_id` int(10) unsigned NOT NULL,
  `club_token` varchar(64) NOT NULL,
  `group_index` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  UNIQUE KEY `plot_club` (`real_estate_id`, `club_token`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `house_id_seq` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB AUTO_INCREMENT=1000000 DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// Fellowships (zone/fellowship.cpp) and the marketplace (zone/marketplace.cpp), ported from The Second
	// Calling community release (GPL-3). Tables only; the marketplace catalog is seeded by the server's own
	// script. A fellowship's roster names, levels, classes and zones are read from character_data.
	ManifestEntry{
		.version = 2,
		.description = "2026_12_08_fellowship_and_marketplace_tables",
		.check = "SHOW TABLES LIKE 'market_purchase_log'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `fellowship` (
  `id` int(10) unsigned NOT NULL AUTO_INCREMENT,
  `motd` varchar(1024) NOT NULL DEFAULT '',
  `campsite_zone_id` int(10) unsigned NOT NULL DEFAULT 0,
  `campsite_instance_id` int(10) unsigned NOT NULL DEFAULT 0,
  `campsite_x` float NOT NULL DEFAULT 0,
  `campsite_y` float NOT NULL DEFAULT 0,
  `campsite_z` float NOT NULL DEFAULT 0,
  `campsite_heading` float NOT NULL DEFAULT 0,
  `campsite_kit_id` int(10) unsigned NOT NULL DEFAULT 0,
  `campsite_owner_id` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'the character who built the camp; only they may destroy it',
  `campsite_expires` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'unix time, 0 never',
  `created` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `fellowship_member` (
  `character_id` int(10) unsigned NOT NULL,
  `fellowship_id` int(10) unsigned NOT NULL,
  `sort_order` tinyint(3) unsigned NOT NULL DEFAULT 0 COMMENT '0 is the leader',
  `xp_sharing` tinyint(3) unsigned NOT NULL DEFAULT 0,
  `xp_capped` tinyint(3) unsigned NOT NULL DEFAULT 0,
  `joined` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`character_id`),
  KEY `fellowship_id` (`fellowship_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `market_category` (
  `id` int(10) unsigned NOT NULL,
  `path` varchar(128) NOT NULL COMMENT 'slash-separated; the client builds its category tree from it',
  `sort_order` int(11) NOT NULL DEFAULT 0,
  `enabled` tinyint(4) NOT NULL DEFAULT 1,
  PRIMARY KEY (`id`),
  UNIQUE KEY `path` (`path`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `market_item` (
  `id` int(10) unsigned NOT NULL COMMENT 'the entry id on the wire; never the item id',
  `category_id` int(10) unsigned NOT NULL,
  `name` varchar(127) NOT NULL,
  `description` varchar(1023) NOT NULL DEFAULT '',
  `icon` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'items.icon; 0 uses the item''s own',
  `price` int(10) unsigned NOT NULL,
  `price_was` int(10) unsigned NOT NULL DEFAULT 0,
  `item_id` int(10) unsigned NOT NULL,
  `max_qty` int(10) unsigned NOT NULL DEFAULT 0,
  `is_new` tinyint(4) NOT NULL DEFAULT 0,
  `is_featured` tinyint(4) NOT NULL DEFAULT 0,
  `is_item_of_week` tinyint(4) NOT NULL DEFAULT 0,
  `item_of_week_rank` int(10) unsigned NOT NULL DEFAULT 0,
  `enabled` tinyint(4) NOT NULL DEFAULT 1,
  PRIMARY KEY (`id`),
  KEY `category_id` (`category_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `market_purchase_log` (
  `id` bigint(20) unsigned NOT NULL AUTO_INCREMENT,
  `character_id` int(10) unsigned NOT NULL,
  `market_id` int(10) unsigned NOT NULL,
  `item_id` int(10) unsigned NOT NULL,
  `quantity` int(10) unsigned NOT NULL DEFAULT 1,
  `price_paid` int(10) unsigned NOT NULL,
  `purchased_at` datetime NOT NULL DEFAULT current_timestamp(),
  PRIMARY KEY (`id`),
  KEY `character_id` (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// Housing opt-out (zone/housing.cpp): the client's RealEstateOptOut toggle (0x6573)
	// sets a per-plot flag the owner controls. Stored on house_plot, sent in the record's
	// trailing opt_out byte.
	ManifestEntry{
		.version = 3,
		.description = "2026_12_09_house_plot_opt_out",
		// ALGORITHM=INSTANT added by D5-3b (migration_lint.py, online-alter: an ALTER of a player table must not copy
		// it under a lock). A database that already ran the entry is unchanged.
		.check = "SHOW COLUMNS FROM `house_plot` LIKE 'opt_out'",
		.condition = "empty",
		.match = "",
		.sql = R"(
ALTER TABLE `house_plot`
ADD COLUMN IF NOT EXISTS `opt_out` tinyint(1) NOT NULL DEFAULT 0, ALGORITHM=INSTANT;
)",
		.phase = MigrationPhase::Expand,
	},
	// Per-feature sections for the Hailstone parity work. small-a, small-b and race-change shipped without
	// migrations, so their reserved versions (9-11) were released and reused below for the zonecore-2 moves.
	// zonecore-4: every .check names the last object its entry creates (or the entry is ordered so that it
	// does), and every statement can run again safely, so a partly applied entry is finished on the next boot.

	// [parity:trophy-tribute] begin (custom version 4)
	// Trophy tribute (zone/trophy_tribute.cpp, world/trophy_tribute.cpp). trophy_tribute_benefits lists which
	// tributes (`tributes`.`id`; personal or guild by `tributes`.`isguild`) are trophy benefits; it ships empty.
	ManifestEntry{
		.version = 4,
		.description = "2026_12_09_trophy_tribute",
		.check = "SHOW TABLES LIKE 'guild_trophy_tribute'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `trophy_tribute_benefits` (
  `tribute_id` int(10) unsigned NOT NULL,
  PRIMARY KEY (`tribute_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_trophy_tribute` (
  `character_id` int(10) unsigned NOT NULL,
  `active` tinyint(1) unsigned NOT NULL DEFAULT 0,
  `time_remaining` int(10) unsigned NOT NULL DEFAULT 0,
  `guild_opt_in` tinyint(1) unsigned NOT NULL DEFAULT 1,
  PRIMARY KEY (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_trophy_tribute_slots` (
  `character_id` int(10) unsigned NOT NULL,
  `slot` tinyint(3) unsigned NOT NULL,
  `tribute_id` int(10) unsigned NOT NULL,
  `tier` int(10) unsigned NOT NULL DEFAULT 0,
  `max_tier` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`character_id`, `slot`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `guild_trophy_tribute` (
  `guild_id` int(10) unsigned NOT NULL,
  `tribute_id_1` int(10) unsigned NOT NULL DEFAULT 4294967295,
  `tribute_id_2` int(10) unsigned NOT NULL DEFAULT 4294967295,
  `tribute_id_3` int(10) unsigned NOT NULL DEFAULT 4294967295,
  `tribute_id_4` int(10) unsigned NOT NULL DEFAULT 4294967295,
  `tier_1` int(10) unsigned NOT NULL DEFAULT 0,
  `tier_2` int(10) unsigned NOT NULL DEFAULT 0,
  `tier_3` int(10) unsigned NOT NULL DEFAULT 0,
  `tier_4` int(10) unsigned NOT NULL DEFAULT 0,
  `enabled` tinyint(1) unsigned NOT NULL DEFAULT 0,
  `time_remaining` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`guild_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [parity:trophy-tribute] end

	// [parity:merc-fellowship] begin (custom version 5)
	// Fellowship vitality per character (RoF2 0x2cc6, zone/fellowship_vitality.cpp). Empty until scripts set it.
	ManifestEntry{
		.version = 5,
		.description = "2026_12_09_character_fellowship_vitality",
		.check = "SHOW TABLES LIKE 'character_fellowship_vitality'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `character_fellowship_vitality` (
  `character_id` int(10) unsigned NOT NULL,
  `normal` bigint(20) unsigned NOT NULL DEFAULT 0 COMMENT 'experience vitality',
  `aa` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'AA vitality',
  PRIMARY KEY (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [parity:merc-fellowship] end

	// [parity:find-misc] begin (custom version 6)
	// Find window locations (zone/find_locations.cpp) and first-use hints (zone/first_use.cpp).
	// Content tables, created empty: see docs/hailstone-parity.md for how to fill them.
	ManifestEntry{
		.version = 6,
		.description = "2026_12_09_find_locations_first_use",
		.check = "SHOW TABLES LIKE 'first_use_alerts'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `find_locations` (
  `zone` varchar(32) NOT NULL,
  `version` int(11) NOT NULL DEFAULT -1 COMMENT '-1 = every version of the zone',
  `id` int(10) unsigned NOT NULL COMMENT '1..65535, unique within the zone; the client sends it back',
  `sort_order` int(11) NOT NULL DEFAULT 0,
  `name` varchar(255) NOT NULL DEFAULT '' COMMENT 'Find window: Location column',
  `description` varchar(255) NOT NULL DEFAULT '' COMMENT 'Find window: Type column',
  `x` float NOT NULL DEFAULT 0,
  `y` float NOT NULL DEFAULT 0,
  `z` float NOT NULL DEFAULT 0,
  `min_expansion` tinyint(4) NOT NULL DEFAULT -1,
  `max_expansion` tinyint(4) NOT NULL DEFAULT -1,
  `content_flags` varchar(100) DEFAULT NULL,
  `content_flags_disabled` varchar(100) DEFAULT NULL,
  PRIMARY KEY (`zone`, `version`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `first_use_alerts` (
  `id` int(10) unsigned NOT NULL COMMENT 'the id quest scripts pass to SendFirstUseHint',
  `key_name` varchar(199) NOT NULL DEFAULT '',
  `text` varchar(201) NOT NULL DEFAULT '' COMMENT 'shown when string_id is -1 or the client has no such string',
  `string_id` int(11) NOT NULL DEFAULT -1 COMMENT 'eqstr id in the client''s category 33, -1 none',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// [parity:find-misc] end

	// [parity:housing-guild] begin (custom version 7)
	// Guild war duration on guild_relations (expires_at, UNIX time; 0 never), housing NPC items
	// (a placeable item that spawns an npc_types row when placed) and guild neighborhood writs (an item
	// whose click creates a guild-exclusive copy of a template neighborhood). The last two ship empty.
	ManifestEntry{
		.version = 7,
		.description = "2026_12_09_housing_guild_parity",
		// ALGORITHM=INSTANT added by D5-3b (migration_lint.py, online-alter: an ALTER of a player table must not copy
		// it under a lock). A database that already ran the entry is unchanged.
		.check = "SHOW COLUMNS FROM `guild_relations` LIKE 'expires_at'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `house_npc_item` (
  `item_id` int(10) unsigned NOT NULL COMMENT 'items.id of the placeable item',
  `npc_type_id` int(10) unsigned NOT NULL COMMENT 'npc_types.id spawned where it is placed',
  PRIMARY KEY (`item_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
CREATE TABLE IF NOT EXISTS `house_neighborhood_writ` (
  `item_id` int(10) unsigned NOT NULL COMMENT 'items.id of the writ',
  `template_neighborhood_id` int(10) unsigned NOT NULL COMMENT 'house_neighborhood.id whose plots are copied',
  PRIMARY KEY (`item_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
ALTER TABLE `guild_relations`
ADD COLUMN IF NOT EXISTS `expires_at` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'UNIX time the relation ends, 0 never',
ALGORITHM=INSTANT;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [parity:housing-guild] end

	// [parity:shrouds] begin (custom version 8)
	// Spirit Shrouds, the Shroud Bank and Monster Missions (zone/shroud.cpp). Tables only: templates,
	// progressions and mission roles are content and are not seeded. The feature is off by rule (Shrouds:*).
	ManifestEntry{
		.version = 8,
		.description = "2026_12_09_spirit_shrouds",
		.check = "SHOW TABLES LIKE 'shared_task_monster_locks'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `shroud_progressions` (
  `id` int(10) unsigned NOT NULL COMMENT 'PROGRESSION record id',
  `name` varchar(64) NOT NULL DEFAULT '',
  `description` text NOT NULL DEFAULT '',
  `sort_order` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shroud_branches` (
  `id` int(10) unsigned NOT NULL COMMENT 'BRANCH record id',
  `progression_id` int(10) unsigned NOT NULL,
  `name` varchar(64) NOT NULL DEFAULT '',
  `description` text NOT NULL DEFAULT '',
  `sort_order` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  KEY `progression_id` (`progression_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shroud_templates` (
  `id` int(10) unsigned NOT NULL COMMENT 'selection id the client sends back; nonzero',
  `branch_id` int(10) unsigned NOT NULL DEFAULT 0 COMMENT '0: not listed by shroudkeepers (mission roles only)',
  `name` varchar(64) NOT NULL DEFAULT '',
  `description` text NOT NULL DEFAULT '',
  `race` int(10) unsigned NOT NULL DEFAULT 1,
  `class` tinyint(3) unsigned NOT NULL DEFAULT 1,
  `gender` tinyint(3) unsigned NOT NULL DEFAULT 255 COMMENT '255 keeps the character''s gender',
  `level` tinyint(3) unsigned NOT NULL DEFAULT 1,
  `hp` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'shown in the stats window only',
  `mana` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'shown in the stats window only',
  `endurance` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'shown in the stats window only',
  `str` int(11) NOT NULL DEFAULT 75,
  `sta` int(11) NOT NULL DEFAULT 75,
  `cha` int(11) NOT NULL DEFAULT 75,
  `dex` int(11) NOT NULL DEFAULT 75,
  `int` int(11) NOT NULL DEFAULT 75,
  `agi` int(11) NOT NULL DEFAULT 75,
  `wis` int(11) NOT NULL DEFAULT 75,
  `unlocked_by_default` tinyint(1) unsigned NOT NULL DEFAULT 0,
  `sort_order` int(10) unsigned NOT NULL DEFAULT 0,
  `enabled` tinyint(1) unsigned NOT NULL DEFAULT 1,
  PRIMARY KEY (`id`),
  KEY `branch_id` (`branch_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shroud_template_abilities` (
  `template_id` int(10) unsigned NOT NULL,
  `rank_id` int(10) unsigned NOT NULL COMMENT 'aa_ranks.id, granted while shrouded',
  `rank_value` int(10) unsigned NOT NULL DEFAULT 0 COMMENT 'second value of the stats window pair',
  PRIMARY KEY (`template_id`, `rank_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shroud_template_items` (
  `template_id` int(10) unsigned NOT NULL,
  `slot_id` mediumint(7) unsigned NOT NULL COMMENT 'possessions slot (0-32) the item starts in',
  `item_id` int(10) unsigned NOT NULL,
  `charges` smallint(5) NOT NULL DEFAULT 0 COMMENT '0: the item default',
  PRIMARY KEY (`template_id`, `slot_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_shroud_unlocks` (
  `character_id` int(10) unsigned NOT NULL,
  `template_id` int(10) unsigned NOT NULL,
  `unlocked_at` datetime NOT NULL DEFAULT current_timestamp(),
  PRIMARY KEY (`character_id`, `template_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_shroud_state` (
  `character_id` int(10) unsigned NOT NULL,
  `template_id` int(10) unsigned NOT NULL,
  `shroud_type` tinyint(3) unsigned NOT NULL DEFAULT 1 COMMENT '1 Spirit Shroud, 2 Monster Mission',
  `shared_task_id` bigint(20) NOT NULL DEFAULT 0,
  `race` int(10) unsigned NOT NULL,
  `class` tinyint(3) unsigned NOT NULL,
  `gender` tinyint(3) unsigned NOT NULL,
  `level` tinyint(3) unsigned NOT NULL,
  `exp` int(10) unsigned NOT NULL,
  `aa_exp` int(10) unsigned NOT NULL,
  `aa_points` int(10) unsigned NOT NULL,
  `aa_points_spent` int(10) unsigned NOT NULL,
  `cur_hp` int(10) unsigned NOT NULL,
  `mana` int(10) unsigned NOT NULL,
  `endurance` int(10) unsigned NOT NULL,
  `str` int(10) unsigned NOT NULL,
  `sta` int(10) unsigned NOT NULL,
  `cha` int(10) unsigned NOT NULL,
  `dex` int(10) unsigned NOT NULL,
  `int` int(10) unsigned NOT NULL,
  `agi` int(10) unsigned NOT NULL,
  `wis` int(10) unsigned NOT NULL,
  `platinum` int(10) unsigned NOT NULL,
  `gold` int(10) unsigned NOT NULL,
  `silver` int(10) unsigned NOT NULL,
  `copper` int(10) unsigned NOT NULL,
  `created_at` datetime NOT NULL DEFAULT current_timestamp(),
  PRIMARY KEY (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_shroud_stash_inventory` (
  `character_id` int(11) unsigned NOT NULL DEFAULT 0,
  `slot_id` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `item_id` int(11) unsigned DEFAULT 0,
  `charges` smallint(3) unsigned DEFAULT 0,
  `color` int(11) unsigned NOT NULL DEFAULT 0,
  `augment_one` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_two` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_three` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_four` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_five` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_six` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `instnodrop` tinyint(1) unsigned NOT NULL DEFAULT 0,
  `custom_data` text DEFAULT NULL,
  `ornament_icon` int(11) unsigned NOT NULL DEFAULT 0,
  `ornament_idfile` int(11) unsigned NOT NULL DEFAULT 0,
  `ornament_hero_model` int(11) NOT NULL DEFAULT 0,
  `guid` bigint(20) unsigned DEFAULT 0,
  PRIMARY KEY (`character_id`, `slot_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `character_shroud_stash_skills` (
  `character_id` int(10) unsigned NOT NULL,
  `skill_id` smallint(5) unsigned NOT NULL,
  `value` smallint(5) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`character_id`, `skill_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `character_shroud_stash_aa` (
  `character_id` int(10) unsigned NOT NULL,
  `aa_id` smallint(5) unsigned NOT NULL,
  `aa_value` smallint(5) unsigned NOT NULL DEFAULT 0,
  `charges` smallint(5) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`character_id`, `aa_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `character_shroud_bank` (
  `id` bigint(20) unsigned NOT NULL AUTO_INCREMENT COMMENT 'the storage key the client sends back',
  `character_id` int(10) unsigned NOT NULL,
  `item_id` int(10) unsigned NOT NULL,
  `charges` smallint(5) unsigned NOT NULL DEFAULT 0,
  `color` int(10) unsigned NOT NULL DEFAULT 0,
  `augment_one` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_two` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_three` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_four` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_five` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `augment_six` mediumint(7) unsigned NOT NULL DEFAULT 0,
  `instnodrop` tinyint(1) unsigned NOT NULL DEFAULT 0,
  `custom_data` text DEFAULT NULL,
  `ornament_icon` int(10) unsigned NOT NULL DEFAULT 0,
  `ornament_idfile` int(10) unsigned NOT NULL DEFAULT 0,
  `ornament_hero_model` int(11) NOT NULL DEFAULT 0,
  `stored_at` datetime NOT NULL DEFAULT current_timestamp(),
  PRIMARY KEY (`id`),
  KEY `character_id` (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `shroud_task_templates` (
  `task_id` int(10) unsigned NOT NULL COMMENT 'tasks.id of a shared task',
  `template_id` int(10) unsigned NOT NULL COMMENT 'shroud_templates.id: the role',
  `min_players` int(11) NOT NULL DEFAULT 0 COMMENT 'above 0: a required role',
  `max_players` int(11) NOT NULL DEFAULT 0 COMMENT '0 or less: unlimited',
  `sort_order` int(10) unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`task_id`, `template_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shared_task_monster_assignments` (
  `shared_task_id` bigint(20) NOT NULL,
  `character_id` int(10) unsigned NOT NULL,
  `template_id` int(10) unsigned NOT NULL,
  PRIMARY KEY (`shared_task_id`, `character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `shared_task_monster_locks` (
  `shared_task_id` bigint(20) NOT NULL,
  `locked` tinyint(1) unsigned NOT NULL DEFAULT 1,
  PRIMARY KEY (`shared_task_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [parity:shrouds] end

	// [hailstorm:server-track-moves] begin (custom versions 9-13)
	// zonecore-2: fork tables that first shipped on upstream's server version track (9331-9335). They live on the
	// custom track so upstream's own 9331+ migrations still run. Every statement is CREATE TABLE IF NOT EXISTS.
	// Achievement definitions and selectable reward metadata (zone/client_achievements.cpp,
	// zone/reward_selection.cpp). Content tables. Was server version 9331 before zonecore-2.
	// The check names the last table the entry creates, so a partly applied entry is finished on the next boot.
	ManifestEntry{
		.version = 9,
		.description = "2026_07_28_achievement_content.sql",
		.check = "SHOW TABLES LIKE 'reward_source_entries'",
		.condition = "empty",
		.match = "",
		.sql = R"SQL(
-- Achievement definitions and selectable reward metadata.

CREATE TABLE IF NOT EXISTS `achievement_categories` (
	`id` INT(10) UNSIGNED NOT NULL,
	`parent_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`name` VARCHAR(255) NOT NULL DEFAULT '',
	`description` TEXT NOT NULL,
	`icon` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `achievements` (
	`id` INT(10) UNSIGNED NOT NULL,
	`name` VARCHAR(255) NOT NULL DEFAULT '',
	`description` TEXT NOT NULL,
	`icon_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`points` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`has_reward` TINYINT(1) UNSIGNED NOT NULL DEFAULT 0,
	`client_flag` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`version` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`reset_on_version_change` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `achievement_category_associations` (
	`category_id` INT(10) UNSIGNED NOT NULL,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`display_text` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`category_id`, `achievement_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `achievement_components` (
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`component_type` TINYINT(3) UNSIGNED NOT NULL,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`component_id` INT(10) UNSIGNED NOT NULL,
	`name` TEXT NOT NULL,
	`description` TEXT NOT NULL,
	PRIMARY KEY (`achievement_id`, `component_type`, `component_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `achievement_associations` (
	`component_id` INT(10) UNSIGNED NOT NULL,
	`required_count` INT(10) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`component_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Server-authored event bindings. Numeric enum values are defined in
-- common/achievements.h and are intentionally not constrained by SQL ENUMs.
CREATE TABLE IF NOT EXISTS `achievement_criteria` (
	`id` BIGINT(20) UNSIGNED NOT NULL AUTO_INCREMENT,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`component_type` TINYINT(3) UNSIGNED NOT NULL,
	`component_sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`component_id` INT(10) UNSIGNED NOT NULL,
	`event_type` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`progress_mode` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`behavior` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`target_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`target_id2` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`target_value` BIGINT(20) NOT NULL DEFAULT 0,
	`required_count` INT(10) UNSIGNED NOT NULL DEFAULT 1,
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`id`),
	UNIQUE KEY `achievement_criteria_definition` (`achievement_id`, `component_type`, `component_id`, `event_type`, `target_id`, `target_id2`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- All rows for one restriction_id must pass.
CREATE TABLE IF NOT EXISTS `achievement_cast_requirements` (
	`restriction_id` INT(10) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`requires_completed` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`restriction_id`, `achievement_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Reward definitions are provider-independent. reward_sources links a
-- selectable set to an achievement, task, or future source. Automatic rewards
-- use reward_source_entries instead.
CREATE TABLE IF NOT EXISTS `reward_sets` (
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`title` VARCHAR(255) NOT NULL DEFAULT '',
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`reward_set_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `reward_options` (
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`option_id` INT(10) UNSIGNED NOT NULL,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`label` VARCHAR(255) NOT NULL DEFAULT '',
	`common_to_all` TINYINT(1) UNSIGNED NOT NULL DEFAULT 0,
	`flags` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`reward_set_id`, `option_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `rewards` (
	`reward_id` INT(10) UNSIGNED NOT NULL AUTO_INCREMENT,
	`reward_type` TINYINT(3) UNSIGNED NOT NULL,
	`reward_data_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`amount` BIGINT(20) UNSIGNED NOT NULL DEFAULT 1,
	`description` VARCHAR(255) NOT NULL DEFAULT '',
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`reward_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `reward_option_entries` (
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`option_id` INT(10) UNSIGNED NOT NULL,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`reward_id` INT(10) UNSIGNED NOT NULL,
	PRIMARY KEY (`reward_set_id`, `option_id`, `reward_id`),
	UNIQUE KEY `reward_option_entries_set_reward` (`reward_set_id`, `reward_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `reward_sources` (
	`source_type` TINYINT(3) UNSIGNED NOT NULL,
	`source_id` BIGINT(20) UNSIGNED NOT NULL,
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`enabled` TINYINT(1) UNSIGNED NOT NULL DEFAULT 1,
	PRIMARY KEY (`source_type`, `source_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `reward_source_entries` (
	`source_type` TINYINT(3) UNSIGNED NOT NULL,
	`source_id` BIGINT(20) UNSIGNED NOT NULL,
	`sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`reward_id` INT(10) UNSIGNED NOT NULL,
	PRIMARY KEY (`source_type`, `source_id`, `reward_id`),
	UNIQUE KEY `reward_source_entries_source_sequence` (`source_type`, `source_id`, `sequence`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)SQL",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// Character achievement state, reward delivery ledgers and queued cross-zone state updates.
	// Was server version 9332 before zonecore-2.
	// The check names the last table the entry creates, so a partly applied entry is finished on the next boot.
	ManifestEntry{
		.version = 10,
		.description = "2026_07_28_achievement_state.sql",
		.check = "SHOW TABLES LIKE 'character_achievement_pending_updates'",
		.condition = "empty",
		.match = "",
		.sql = R"SQL(
-- Character achievement state, reward delivery state, and queued state updates.

CREATE TABLE IF NOT EXISTS `character_achievements` (
	`character_id` INT(10) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`version` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`completed_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	PRIMARY KEY (`character_id`, `achievement_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_achievement_progress` (
	`character_id` INT(10) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`component_type` TINYINT(3) UNSIGNED NOT NULL,
	`component_sequence` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`component_id` INT(10) UNSIGNED NOT NULL,
	`current_count` BIGINT(20) UNSIGNED NOT NULL DEFAULT 0,
	`completed` TINYINT(1) UNSIGNED NOT NULL DEFAULT 0,
	`version` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`updated_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	PRIMARY KEY (`character_id`, `achievement_id`, `component_type`, `component_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- status: 0=claimed/in-flight, 1=granted, 2=explicit delivery failure.
CREATE TABLE IF NOT EXISTS `character_achievement_rewards` (
	`character_id` INT(10) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`reward_id` BIGINT(20) UNSIGNED NOT NULL,
	`status` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`attempt_count` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`granted_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_attempt_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_error` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`character_id`, `achievement_id`, `reward_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- status: 0=pending/in progress, 1=fully granted, 2=retryable failure,
-- 3=ambiguous delivery.
CREATE TABLE IF NOT EXISTS `character_achievement_reward_selections` (
	`character_id` INT(10) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`selected_option_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`status` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`attempt_count` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`claimed_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_attempt_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_error` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`character_id`, `achievement_id`, `reward_set_id`),
	KEY `character_achievement_reward_selections_status` (`status`, `character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_task_reward_instances` (
	`occurrence_id` BIGINT(20) UNSIGNED NOT NULL AUTO_INCREMENT,
	`character_id` INT(10) UNSIGNED NOT NULL,
	`task_id` INT(10) UNSIGNED NOT NULL,
	`accepted_time` INT(10) UNSIGNED NOT NULL,
	PRIMARY KEY (`occurrence_id`),
	UNIQUE KEY `character_task_reward_instances_source` (`character_id`, `task_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- status: 0=pending/in progress, 1=fully granted, 2=retryable failure,
-- 3=ambiguous delivery.
CREATE TABLE IF NOT EXISTS `character_task_reward_selections` (
	`pending_reward_id` INT(10) UNSIGNED NOT NULL AUTO_INCREMENT,
	`character_id` INT(10) UNSIGNED NOT NULL,
	`task_id` INT(10) UNSIGNED NOT NULL,
	`accepted_time` INT(10) UNSIGNED NOT NULL,
	`source_instance_id` BIGINT(20) UNSIGNED NOT NULL,
	`reward_set_id` INT(10) UNSIGNED NOT NULL,
	`selected_option_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`status` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`attempt_count` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`claimed_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_attempt_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_error` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`pending_reward_id`),
	UNIQUE KEY `character_task_reward_selections_source` (`character_id`, `source_instance_id`),
	KEY `character_task_reward_selections_status` (`status`, `character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_task_rewards` (
	`character_id` INT(10) UNSIGNED NOT NULL,
	`pending_reward_id` INT(10) UNSIGNED NOT NULL,
	`reward_id` BIGINT(20) UNSIGNED NOT NULL,
	`status` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`attempt_count` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`granted_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_attempt_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_error` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`pending_reward_id`, `reward_id`),
	KEY `character_task_rewards_character` (`character_id`, `pending_reward_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- status: 0=pending, 1=blocked, 2=processing under a bounded lease.
CREATE TABLE IF NOT EXISTS `character_achievement_pending_updates` (
	`update_id` BIGINT(20) UNSIGNED NOT NULL AUTO_INCREMENT,
	`character_id` INT(10) UNSIGNED NOT NULL,
	`source_target_type` TINYINT(3) UNSIGNED NOT NULL,
	`source_target_id` BIGINT(20) UNSIGNED NOT NULL,
	`operation` TINYINT(3) UNSIGNED NOT NULL,
	`achievement_id` INT(10) UNSIGNED NOT NULL,
	`component_type` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`component_id` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`requested_value` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`version` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`status` TINYINT(3) UNSIGNED NOT NULL DEFAULT 0,
	`attempt_count` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`created_at` INT(10) UNSIGNED NOT NULL,
	`last_attempt_at` INT(10) UNSIGNED NOT NULL DEFAULT 0,
	`last_error` VARCHAR(255) NOT NULL DEFAULT '',
	PRIMARY KEY (`update_id`),
	KEY `character_achievement_updates_character` (`character_id`, `status`, `update_id`),
	KEY `character_achievement_updates_status` (`status`, `character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)SQL",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// Soulmarks (GM notes on an account). Was server version 9333 before zonecore-2.
	// The check names the last table the entry creates, so a partly applied entry is finished on the next boot.
	ManifestEntry{
		.version = 11,
		.description = "2026_11_25_account_soulmarks.sql",
		.check = "SHOW TABLES LIKE 'account_soulmarks'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `account_soulmarks` (
    `id` bigint unsigned NOT NULL AUTO_INCREMENT,
    `account_id` int NOT NULL,
    `character_id` int unsigned NOT NULL,
    `character_name` varchar(64) NOT NULL,
    `gm_account_id` int NOT NULL,
    `gm_character_id` int unsigned NOT NULL,
    `gm_character_name` varchar(64) NOT NULL,
    `type` tinyint unsigned NOT NULL,
    `text` varchar(255) NOT NULL,
    `created_at` datetime NOT NULL,
    `updated_at` datetime DEFAULT NULL,
    `deleted_at` datetime DEFAULT NULL,
    `revision` int unsigned NOT NULL DEFAULT 1,
    PRIMARY KEY (`id`),
    KEY `idx_account_active` (`account_id`, `deleted_at`, `created_at`),
    KEY `idx_character_id` (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1
  COLLATE=latin1_swedish_ci;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// Neighborhood polls. Was server version 9334 before zonecore-2.
	// The check names the last table the entry creates, so a partly applied entry is finished on the next boot.
	ManifestEntry{
		.version = 12,
		.description = "2026_12_09_neighborhood_polls.sql",
		.check = "SHOW TABLES LIKE 'neighborhood_poll_vote'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `neighborhood_poll` (
    `id` int unsigned NOT NULL AUTO_INCREMENT,
    `neighborhood_id` int unsigned NOT NULL DEFAULT 0 COMMENT '0 = every neighborhood',
    `poll_type` int unsigned NOT NULL DEFAULT 0,
    `sort_order` int unsigned NOT NULL DEFAULT 0,
    `question` varchar(512) NOT NULL DEFAULT '',
    `start_time` int unsigned NOT NULL DEFAULT 0 COMMENT 'unix time, 0 = no start',
    `end_time` int unsigned NOT NULL DEFAULT 0 COMMENT 'unix time, 0 = no end',
    `status` tinyint unsigned NOT NULL DEFAULT 0 COMMENT '0 initialized, 1 upcoming, 2 open, 3 closed, 4 archived',
    `answer_limit` int unsigned NOT NULL DEFAULT 1,
    `location` varchar(128) NOT NULL DEFAULT '',
    `hide_results` tinyint unsigned NOT NULL DEFAULT 0,
    `listed` tinyint unsigned NOT NULL DEFAULT 1,
    PRIMARY KEY (`id`),
    KEY `idx_neighborhood` (`neighborhood_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `neighborhood_poll_choice` (
    `id` int unsigned NOT NULL AUTO_INCREMENT,
    `poll_id` int unsigned NOT NULL,
    `sort_order` int unsigned NOT NULL DEFAULT 0,
    `text` varchar(256) NOT NULL DEFAULT '',
    PRIMARY KEY (`id`),
    KEY `idx_poll` (`poll_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;

CREATE TABLE IF NOT EXISTS `neighborhood_poll_vote` (
    `poll_id` int unsigned NOT NULL,
    `choice_id` int unsigned NOT NULL,
    `character_id` int unsigned NOT NULL,
    `voted_at` datetime NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`poll_id`, `choice_id`, `character_id`),
    KEY `idx_character` (`character_id`)
) ENGINE=InnoDB DEFAULT CHARSET=latin1;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// Guild banners. Was server version 9335 before zonecore-2.
	// The check names the last table the entry creates, so a partly applied entry is finished on the next boot.
	ManifestEntry{
		.version = 13,
		.description = "2026_12_09_guild_banners.sql",
		.check = "SHOW TABLES LIKE 'guild_banner_planted'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `guild_banner_settings` (
    `guild_id` int unsigned NOT NULL,
    `kit_id` int unsigned NOT NULL DEFAULT 0,
    `background` int unsigned NOT NULL DEFAULT 0,
    `emblem` int unsigned NOT NULL DEFAULT 0,
    `background_color` int unsigned NOT NULL DEFAULT 16777215,
    `emblem_color` int unsigned NOT NULL DEFAULT 16777215,
    `updated_at` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (`guild_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `guild_banner_planted` (
    `guild_id` int unsigned NOT NULL,
    `kit_id` int unsigned NOT NULL,
    `zone_id` int unsigned NOT NULL,
    `instance_id` int unsigned NOT NULL DEFAULT 0,
    `x` float NOT NULL DEFAULT 0,
    `y` float NOT NULL DEFAULT 0,
    `z` float NOT NULL DEFAULT 0,
    `heading` float NOT NULL DEFAULT 0,
    `planted_by` int unsigned NOT NULL DEFAULT 0,
    `planted_at` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`guild_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:server-track-moves] end
	// Fellowship campsite kits and their categories as content (docs/server/hailstone-native.md section 5, slice
	// N7a): the 54 kits zone/fellowship.cpp had built in, on RoF2's category ids 1/6/7. The SQL text is
	// hailstone::fellowship::kSeedSql, which the zone also plays until world first journals the kits, and which the
	// unit tests read. The check names the last table the entry creates, so a partly applied entry is finished on
	// the next boot (CREATE TABLE IF NOT EXISTS, INSERT IGNORE).
	ManifestEntry{
		.version = 14,
		.description = "2026_12_12_fellowship_kit_tables.sql",
		.check = "SHOW TABLES LIKE 'hs_fellowship_kits'",
		.condition = "empty",
		.match = "",
		.sql = hailstone::fellowship::kSeedSql,
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},

	// [hailstorm:client-policy] begin (custom version 15; 14 is the Fellowship kit tables, N7a)
	// The Hailstone client policy, one row per key (docs/server/hailstone-native.md section 1, slice N8a): what
	// client_files/hailstone.cfg held, fed to Hailstone clients as content domain 6 after #content apply. Created
	// empty: no rows is no policy, as a server without hailstone.cfg. world policy:import FILE.cfg fills it.
	ManifestEntry{
		.version = 15,
		.description = "2026_12_12_hs_client_policy",
		.check = "SHOW TABLES LIKE 'hs_client_policy'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_client_policy` (
  `section` varchar(32) NOT NULL COMMENT 'lower case, e.g. qol',
  `name` varchar(48) NOT NULL COMMENT 'lower case, e.g. npc_level',
  `value` text NOT NULL COMMENT 'at most 8192 bytes, one line',
  `note` varchar(255) NOT NULL DEFAULT '' COMMENT 'for admins; not sent, not hashed',
  `updated_at` timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  `updated_by` varchar(64) NOT NULL DEFAULT '',
  PRIMARY KEY (`section`, `name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
)",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:client-policy] end

	// [hailstorm:hs-holders] begin (custom version 16, step 5 slice W5-1a; fixed at the wave 1 merge)
	// One row per world or zone host process (docs/server/world-ha.md 5.1, slice W5-1a): its epoch, heartbeat and
	// the leader's connection ids. Step 5 makes every new table a custom migration (step5-plan.md 1.6), so it exists
	// before any process of the release starts and is never made by zone code (a CREATE inside an open unit would
	// commit it). Player DB: it guards items and commits with the character writes it fences. W5-1b writes the world
	// rows, W5-4a the zone rows. proc_start is field 22 of /proc/<pid>/stat, so a reused pid is never mistaken for
	// the process that wrote the row (world-ha.md 11.2). Every time in it is the DB server's NOW(3).
	ManifestEntry{
		.version = 16,
		.description = "2026_12_13_hs_holders",
		.check = "SHOW TABLES LIKE 'hs_holders'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_holders` (
  `holder_id` varchar(64) NOT NULL COMMENT 'stable name from config, e.g. zonehost-a, world-b',
  `kind` tinyint unsigned NOT NULL COMMENT '1 world, 2 zone host',
  `epoch` bigint unsigned NOT NULL COMMENT 'new at each process start, from hs_counters holder_epoch',
  `role` tinyint unsigned NOT NULL DEFAULT 0 COMMENT 'world: 1 leader, 2 standby',
  `lock_conn_id` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'world leader: its lock connection, for KILL CONNECTION',
  `main_conn_id` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'world leader: its main connection, for KILL CONNECTION',
  `machine` varchar(64) NOT NULL,
  `pid` int unsigned NOT NULL,
  `proc_start` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'field 22 of /proc/self/stat',
  `build` varchar(64) NOT NULL,
  `started_at` datetime(3) NOT NULL,
  `heartbeat_at` datetime(3) NOT NULL,
  PRIMARY KEY (`holder_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:hs-holders] end
	// [hailstorm:hs-counters] begin (custom version 17, step 5 slice W5-2; fixed at the wave 1 merge, after W5-1a's 16)
	// Named counters in the player DB (docs/server/world-ha.md 2.2, 4.4 step 2): group and raid ids come from
	// group_id, so a restarted (or a second) world never hands out a range again; world_epoch and holder_epoch for
	// W5-1b. group_id is seeded one past the highest id in group_id, group_leaders, raid_members and raid_details.
	// The SQL text is hs::counters::kCreateSql; world also runs the seed at every start (hs::counters::Store::Seed),
	// so a partly applied entry is finished at the next boot.
	ManifestEntry{
		.version = 17,
		.description = "2026_12_13_hs_counters",
		.check = "SHOW TABLES LIKE 'hs_counters'",
		.condition = "empty",
		.match = "",
		.sql = hs::counters::kCreateSql,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:hs-counters] end
	// [hailstorm:character-online] begin (custom version 18, step 5 slice W5-4a; the number is fixed at the wave 2 merge)
	// The character online lease (docs/server/world-ha.md 5.2): one row per character a process has loaded (held)
	// or that is zoning (transit). Player DB, beside hs_holders, for the same reason (it fences the character writes it
	// commits with). The SQL text is hs::lease::kCreateSql.
	ManifestEntry{
		.version = 18,
		.description = "2026_12_13_hs_character_online",
		.check = "SHOW TABLES LIKE 'hs_character_online'",
		.condition = "empty",
		.match = "",
		.sql = hs::lease::kCreateSql,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:character-online] end
	// [hailstorm:ground-items] begin (custom version 19, step 5 slice S5-11, numbered at the wave 4 merge)
	// Dropped items that survive a zone restart (docs/server/zone-state.md 10.2): one row per item a player dropped,
	// written in the drop's unit and deleted in the pickup's, or at decay. Player DB: it moves items with the inventory
	// writes it commits with. Only used with ZoneState:PersistGroundItems on. The SQL text is hs::ground_items::kCreateSql.
	ManifestEntry{
		.version = 19,
		.description = "2026_12_13_hs_ground_items",
		.check = "SHOW TABLES LIKE 'hs_ground_items'",
		.condition = "empty",
		.match = "",
		.sql = hs::ground_items::kCreateSql,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:ground-items] end
	// [hailstorm:deploys] begin (custom version 20, step 5 slice D5-6a, numbered at the wave 4 merge)
	// The deploy engine's records (docs/server/hot-patch-ops.md 7.2 and 13.3), player DB: the releases hs-control
	// knows, one row per deploy (a dry run too) and every step of one. hs_deploys.active is 1 while a deploy is not
	// finished and NULL after: its unique key allows one running deploy cluster-wide (a row, not a GET_LOCK, so an
	// hs-control restart keeps it). Times are the DB server's NOW(3). A release is named by its folder (the 40-hex sha,
	// or "<sha>-dev-<stamp>" for a dev release), hence 80 characters.
	ManifestEntry{
		.version = 20,
		.description = "2026_12_13_hs_deploys",
		.check = "SHOW TABLES LIKE 'hs_deploy_steps'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_releases` (
  `sha` varchar(80) NOT NULL COMMENT 'the release folder name',
  `manifest` longtext NOT NULL COMMENT 'its release.json',
  `added_at` datetime(3) NOT NULL,
  `verified_at` datetime(3) NULL DEFAULT NULL COMMENT 'the last verify or stage that every supervisor passed',
  `verify_detail` longtext NULL DEFAULT NULL COMMENT 'that check per node, JSON',
  `state` varchar(16) NOT NULL DEFAULT 'present' COMMENT 'present, current, rollback, pruned',
  PRIMARY KEY (`sha`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
CREATE TABLE IF NOT EXISTS `hs_deploys` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `from_sha` varchar(80) NOT NULL,
  `to_sha` varchar(80) NOT NULL,
  `state` varchar(16) NOT NULL COMMENT 'planned, running, paused, rolling_back, observing, committed, rolled_back, failed',
  `active` tinyint unsigned NULL DEFAULT NULL COMMENT '1 while not finished, else NULL: one running deploy',
  `dry_run` tinyint unsigned NOT NULL DEFAULT 0,
  `options` longtext NOT NULL COMMENT 'JSON: zones_only, one_way, cold_ok, drop_caps, canary',
  `started_by` varchar(64) NOT NULL DEFAULT '',
  `source` varchar(16) NOT NULL DEFAULT '' COMMENT 'web, cli, ingame, system',
  `started_at` datetime(3) NOT NULL,
  `ended_at` datetime(3) NULL DEFAULT NULL,
  `gtid_before_expand` varchar(255) NULL DEFAULT NULL,
  `gtid_after_expand` varchar(255) NULL DEFAULT NULL,
  PRIMARY KEY (`id`),
  UNIQUE KEY `active` (`active`),
  KEY `started_at` (`started_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
CREATE TABLE IF NOT EXISTS `hs_deploy_steps` (
  `deploy_id` bigint unsigned NOT NULL,
  `seq` int unsigned NOT NULL,
  `phase` varchar(16) NOT NULL COMMENT 'plan, stage, expand, control, segments, canary, roll, world, observe, commit',
  `target` varchar(128) NOT NULL DEFAULT '' COMMENT 'a node, host or zone, or empty for the whole phase',
  `state` varchar(16) NOT NULL COMMENT 'running, done, failed, skipped',
  `started_at` datetime(3) NOT NULL,
  `ended_at` datetime(3) NULL DEFAULT NULL,
  `detail` longtext NULL DEFAULT NULL COMMENT 'JSON',
  PRIMARY KEY (`deploy_id`, `seq`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:deploys] end
	// [hailstorm:keyless-tables] begin (custom versions 21-26, step 5 slice D5-9, numbered at the wave 4 merge)
	// A primary key for the six tables that have no key at all (docs/server/hot-patch-ops.md 5.5): row-based
	// replication applies an UPDATE or DELETE on a keyless table by scanning it on the replica once per row. The key is
	// an INVISIBLE auto-increment column added at the end: SELECT * and INSERTs without a column list (eqtime's seed,
	// the old build's) never see it, and REPLACE INTO raid_leaders / profanity_list stays a plain insert, as today
	// (they have no unique key), with the column filled by AUTO_INCREMENT. The tables with only a UNIQUE key on NOT NULL
	// columns (account_ip, account_rewards, gm_ips, spawn_condition_values, items, veteran_reward_templates) need
	// nothing: InnoDB uses that key. Adding an AUTO_INCREMENT column cannot run with LOCK=NONE on MariaDB ("Adding an
	// auto-increment column requires a lock"), so the rebuild holds a shared lock (reads go on, writes wait); the six
	// are small (eqtime and db_version one row each). One entry per table, each with its own check (the table is there
	// and has no PRIMARY index): a table that already has a key, or is gone, is skipped and never fails the others. No
	// ALGORITHM clause: InnoDB takes INPLACE, and a MyISAM table (the stock migration made eqtime MyISAM) the COPY it
	// needs, both under LOCK=SHARED.
	ManifestEntry{
		.version = 21,
		.description = "2026_12_13_keyless_tables_primary_key_trader_audit",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'trader_audit' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `trader_audit` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 22,
		.description = "2026_12_13_keyless_tables_primary_key_raid_leaders",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'raid_leaders' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `raid_leaders` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 23,
		.description = "2026_12_13_keyless_tables_primary_key_db_version",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'db_version' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `db_version` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 24,
		.description = "2026_12_13_keyless_tables_primary_key_eqtime",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'eqtime' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `eqtime` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 25,
		.description = "2026_12_13_keyless_tables_primary_key_profanity_list",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'profanity_list' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `profanity_list` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 26,
		.description = "2026_12_13_keyless_tables_primary_key_inventory_versions",
		.check = "SELECT t.TABLE_NAME FROM information_schema.TABLES t WHERE t.TABLE_SCHEMA = DATABASE() AND t.TABLE_NAME = 'inventory_versions' AND NOT EXISTS (SELECT 1 FROM information_schema.STATISTICS s WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.INDEX_NAME = 'PRIMARY')",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
ALTER TABLE IF EXISTS `inventory_versions` ADD COLUMN IF NOT EXISTS `hs_row_id` bigint unsigned NOT NULL AUTO_INCREMENT INVISIBLE PRIMARY KEY, LOCK=SHARED;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:keyless-tables] end
	// [hailstorm:backup-runs] begin (custom version 27, step 5 slice D5-10; renumbered at the wave 5 merge if needed)
	// The backup container's runs (docs/server/hot-patch-ops.md 12.3.1 and 13.3): the binary log stream (one row per
	// stream, its heartbeat in updated_at), the nightly and requested dumps, the LAN copies (scheduled ones coalesced to
	// a row an hour) and, with D5-11, the restore tests. hs-control's POST backups/run inserts a "requested" row that the
	// container claims. `pending` is the kind while a run is requested or running and NULL after: its unique key allows
	// one run of each kind at a time (as hs_deploys.active does). Times are the DB server's NOW(3).
	ManifestEntry{
		.version = 27,
		.description = "2026_12_14_hs_backup_runs",
		.check = "SHOW TABLES LIKE 'hs_backup_runs'",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_backup_runs` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `kind` varchar(16) NOT NULL COMMENT 'stream, dump, archive, restore_test',
  `state` varchar(16) NOT NULL COMMENT 'requested, running, done',
  `pending` varchar(16) NULL DEFAULT NULL COMMENT 'the kind while requested or running, else NULL: one at a time per kind',
  `requested_by` varchar(64) NOT NULL DEFAULT '' COMMENT 'an admin name, or system (the schedule)',
  `requested_at` datetime(3) NOT NULL,
  `started_at` datetime(3) NULL DEFAULT NULL,
  `ended_at` datetime(3) NULL DEFAULT NULL,
  `updated_at` datetime(3) NULL DEFAULT NULL COMMENT 'the last progress: the stream heartbeat, a coalesced copy',
  `ok` tinyint unsigned NULL DEFAULT NULL COMMENT 'NULL until done',
  `detail` longtext NULL DEFAULT NULL COMMENT 'JSON: a dump manifest, a copy summary, the stream position, or the error',
  PRIMARY KEY (`id`),
  UNIQUE KEY `pending` (`pending`),
  KEY `kind_id` (`kind`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:backup-runs] end
	// [hailstorm:event-summaries] begin (custom versions 28-29, step 5 slice D5-14; renumbered at the wave 5 merge)
	// Player event summaries (docs/server/hot-patch-ops.md 12.6 and 12.10): one row per day, character and event
	// type (counts, coin in copper and item stacks in and out, as hs::events::MeasureEvent reads the detail), plus one
	// marker row a day (character 0, type 0, the day's totals). A logs table: kLogs in db_roles.cpp names it, so this
	// statement and every query on it are qualified with the logs schema on a split server; the check is too (SHOW
	// CREATE TABLE of a bare name), where SHOW TABLES LIKE would look in the player schema. The game user's grant on
	// it was made by D5-9 before it existed (db_grants.cpp ReservedLogsTables); run utils/db/d5_9_grants.sh again all
	// the same (world logs a missing grant at boot, WorldBoot::CheckLogsGrants).
	ManifestEntry{
		.version = 28,
		.description = "2026_12_14_hs_event_summaries",
		.check = "SHOW CREATE TABLE `hs_event_summaries`",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_event_summaries` (
  `day` date NOT NULL,
  `character_id` bigint NOT NULL DEFAULT 0 COMMENT '0 with event_type_id 0: the day marker (totals)',
  `event_type_id` int NOT NULL DEFAULT 0 COMMENT 'PlayerEvent::EventType',
  `events` bigint unsigned NOT NULL DEFAULT 0,
  `coin_in` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'copper',
  `coin_out` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'copper',
  `items_in` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'item stacks',
  `items_out` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'item stacks',
  `summarised_at` datetime NOT NULL DEFAULT current_timestamp(),
  PRIMARY KEY (`day`, `character_id`, `event_type_id`),
  KEY `character_day` (`character_id`, `day`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// The 90-day default for the events that move items or money (hs::events::DetailedEventTypes; hot-patch-ops.md
	// 12.6): a settings row still at the stock 7 days goes to 90. A row an operator changed keeps its value. Both
	// builds read retention_days the same way; only the value changes (rule-1: derived: the old build keeps reading
	// the one column, and the new one writes nothing else). The id list is checked against DetailedEventTypes by
	// tests/event_summary_test.h.
	ManifestEntry{
		.version = 29,
		.description = "2026_12_14_event_retention_90_days",
		.check = "SELECT `id` FROM `player_event_log_settings` WHERE `retention_days` = 7 AND `id` IN (5, 7, 9, 14, 15, 16, 21, 22, 27, 34, 35, 38, 39, 47, 48, 49, 50, 51, 52, 53, 56, 57)",
		.condition = "not_empty",
		.match = "",
		.sql = R"(
UPDATE `player_event_log_settings` SET `retention_days` = 90 WHERE `retention_days` = 7 AND `id` IN (5, 7, 9, 14, 15, 16, 21, 22, 27, 34, 35, 38, 39, 47, 48, 49, 50, 51, 52, 53, 56, 57);
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Data,
	},
	// [hailstorm:event-summaries] end
	// [hailstorm:zone-effects] begin (custom version 30, step 5 slice S5-12; renumbered at the wave 6 merge if needed)
	// What a committed unit did to zone state (docs/server/zone-state.md 10.1): loot taken, objects picked up and
	// dropped, NPC deaths with their corpse's loot, merchant stock and world container changes, and quest rewards given
	// outside a client packet. Written in the unit of the action, read by a load from a copy (takeover, rollback) for
	// the rows above its snapshot's seq. Player DB: it commits with the item writes it describes (world-ha.md R-W1).
	// The SQL text is hs::zone_effects::kCreateSql.
	ManifestEntry{
		.version = 30,
		.description = "2026_12_14_hs_zone_effects",
		.check = "SHOW TABLES LIKE 'hs_zone_effects'",
		.condition = "empty",
		.match = "",
		.sql = hs::zone_effects::kCreateSql,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:zone-effects] end
	// [hailstorm:save-policy] begin (custom version 31, slice W5-6, docs/server/world-ha.md 7; renumbered from 30 at the wave 6 merge)
	// Autosave every 45 s instead of 300: a server whose rule_values has the row at the stock 300 would keep it (world
	// loads rule_values at boot and the rows win over ruletypes.h), so rows still at 300 go to 45. A row an operator
	// changed keeps its value. Both builds read the rule the same way; only the value changes. The SQL text is
	// hs::save::kAutosaveMigrationSql (tests/save_policy_test.h).
	// rule-1: derived (hot-patch-ops.md 5.1; noted in wave 16 for migration_lint.py's data-comment rule, the entry is
	// unchanged): there is one representation, the rule_values row, and both builds read it as it is. Until the pass
	// runs, a row still at 300 autosaves every 300 s on either build, as before.
	ManifestEntry{
		.version = 31,
		.description = "2026_12_14_autosave_interval_45s",
		.check = hs::save::kAutosaveMigrationCheck,
		.condition = "not_empty",
		.match = "",
		.sql = hs::save::kAutosaveMigrationSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Data,
	},
	// [hailstorm:save-policy] end
	// [hailstorm:world-container-last-user] begin (custom version 32, step 5 wave 7 slice WC; renumbered at the wave 7 merge if needed)
	// A world container's last user by character id (docs/server/zone-state.md 16.13): stamped on its object_contents
	// rows in the unit that writes them, read at boot, so the same character keeps its no-drop and no-rent items across
	// a zone restart and any other character still clears them. Expand: an older build neither reads nor writes it (its
	// rows take the default 0, unknown: the next opener clears, as stock). The SQL text is
	// hs::world_container::kMigrationSql. ALGORITHM=INSTANT added in wave 16 (migration_lint.py's online-alter rule):
	// a defaulted column at the end is instant on InnoDB, and on a database that already has the column (the check
	// skips the entry; ADD COLUMN IF NOT EXISTS is a no-op) nothing changes. The replaced-table finding is excused in
	// utils/scripts/migration_lint_allow.txt.
	ManifestEntry{
		.version = 32,
		.description = "2026_12_14_object_contents_hs_last_user",
		.check = hs::world_container::kMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::world_container::kMigrationSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:world-container-last-user] end
	// [hailstorm:zone-owner] begin (custom version 33, step 5 wave 9 slice S5-13; renumbered at the wave 9 merge if needed)
	// Zone ownership (docs/server/zone-state.md 9.2, 14): one row per zone and instance with the owner's epoch, host,
	// the zone's uid era and its lease on the DB clock. A zone takes its row at every boot; the unit fence checks the
	// epoch of a unit that wrote a zone-owned table. Player DB: it must share a transaction with the items. Expand: an
	// older build neither reads nor writes it. The SQL text is hs::zone_owner::kCreateSql.
	ManifestEntry{
		.version = 33,
		.description = "2026_12_15_hs_zone_owner",
		.check = hs::zone_owner::kMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::zone_owner::kCreateSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:zone-owner] end
	// [hailstorm:process-events] begin (custom version 34, step 5 wave 12 slice H5-6; renumbered at the merge if needed)
	// Every start and exit of a process hs-node runs (docs/server/zone-hosts.md 6.4, hot-patch-ops.md 6.3), written by
	// hs-control from the node link's proc.started and proc.exit events: kind start, restart, exit, crash or give_up
	// (the crash-loop stop), the exit status or signal, the zone a zone host's crash record or tick page names, and the
	// event as JSON. A logs table: kLogs in db_roles.cpp names it, so this statement and every query on it go to the
	// logs schema on a split server; the check is SHOW CREATE TABLE of the bare name, as for hs_event_summaries. The game
	// user's grant on it was made by D5-9 before it existed (db_grants.cpp ReservedLogsTables). Expand: an older build
	// neither reads nor writes it. The SQL text is hs::process_events::kCreateSql.
	ManifestEntry{
		.version = 34,
		.description = "2026_12_16_hs_process_events",
		.check = hs::process_events::kMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::process_events::kCreateSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:process-events] end
	// [hailstorm:placement] begin (custom versions 35 and 36, step 5 wave 14 slice H5-7; renumbered at the merge if needed)
	// Placement (docs/server/zone-hosts.md 6.3, 6.4): hs_zone_hosts (each zone host's capacity, block, state, isolation
	// flag and drain deadline) and hs_zone_placement (each zone's primary and backup host, pinned, static, weight,
	// moved_at, isolated). Runtime tables: kRuntime in db_roles.cpp names them, so these statements and every query on
	// them go to the runtime schema on a split server (losing them only resets placement, rebuilt from the hosts'
	// hellos); the checks are SHOW CREATE TABLE of the bare names. hs-control writes both. Expand: an older build neither
	// reads nor writes them. The SQL texts are hs::placement::kCreateHostsSql and kCreatePlacementSql.
	ManifestEntry{
		.version = 35,
		.description = "2026_12_16_hs_zone_hosts",
		.check = hs::placement::kHostsMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::placement::kCreateHostsSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	ManifestEntry{
		.version = 36,
		.description = "2026_12_16_hs_zone_placement",
		.check = hs::placement::kPlacementMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::placement::kCreatePlacementSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:placement] end
	// [hailstorm:reload-generations] begin (custom version 37, step 5 wave 15 slice D5-8; renumbered at the merge if needed)
	// The reload history (docs/server/hot-patch-ops.md 9.2): world numbers every global reload and writes its row
	// here before it sends it; a zone that loads a state, gets a new world link or sees a gap reads the rows above its
	// generation and runs what it missed. A runtime table: kRuntime in db_roles.cpp names it, so this statement and every
	// query on it go to the runtime schema on a split server (losing it only makes zones skip a catch-up); the check is
	// SHOW CREATE TABLE of the bare name. Expand: an older build neither reads nor writes it. The SQL text is
	// hs::reload_gen::kCreateSql.
	ManifestEntry{
		.version = 37,
		.description = "2026_12_16_hs_reload_generations",
		.check = hs::reload_gen::kMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::reload_gen::kCreateSql,
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:reload-generations] end
	// [hailstorm:content-holds] begin (custom version 38, step 5 wave 16 slice D5-6b; renumbered at the merge if needed)
	// The content publish hold (docs/server/hot-patch-ops.md 4.5 point 6, 13.2): a row per hold, `deploy` while a
	// deploy runs two releases whose content layouts differ. A content table (content_schema_update): every writer that
	// makes a registry version reads it under the publish lock, on its content connection. Expand: an older build
	// neither reads nor writes it (a publish by an older build is not held; the deploy runs T's build next to R's, both
	// with D5-6b). The SQL text is hs::content_hold::kCreateSql.
	ManifestEntry{
		.version = 38,
		.description = "2026_12_17_hs_content_holds",
		.check = hs::content_hold::kMigrationCheck,
		.condition = "empty",
		.match = "",
		.sql = hs::content_hold::kCreateSql,
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// [hailstorm:content-holds] end

	// Crash-loop history (S5-21). The logs schema grant was reserved in D5-9.
	ManifestEntry{
		.version = 39,
		.description = "2026_12_17_hs_zone_incidents",
		.check = "SHOW CREATE TABLE `hs_zone_incidents`",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_zone_incidents` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `zone_id` int unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL,
  `at` datetime(3) NOT NULL,
  `host` varchar(64) NOT NULL,
  `kind` varchar(16) NOT NULL,
  `seq` bigint unsigned NOT NULL DEFAULT 0,
  `signal` int NOT NULL DEFAULT 0,
  `thread` varchar(16) NOT NULL DEFAULT '',
  `build_sha` varchar(64) NOT NULL DEFAULT '',
  `note` text NOT NULL,
  PRIMARY KEY (`id`),
  KEY `zone_window` (`zone_id`, `instance_id`, `at`),
  KEY `at` (`at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},

	// Internal triage only. No foreign key to petitions, which may be on
	// the logs schema and can be cleared in game while the history is kept.
	ManifestEntry{
		.version = 40,
		.description = "2026_12_19_hs_support_actions",
		.check = "SHOW CREATE TABLE `hs_support_actions`",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_support_actions` (
  `dib` int unsigned NOT NULL,
  `petid` int unsigned NOT NULL,
  `senttime` bigint NOT NULL,
  `charname` varbinary(256) NOT NULL,
  `revision` int unsigned NOT NULL,
  `actor_id` int unsigned NOT NULL,
  `actor` varchar(64) NOT NULL,
  `action` varchar(16) NOT NULL,
  `reason` varchar(200) NOT NULL,
  `at` datetime NOT NULL,
  `owner_id` int unsigned NOT NULL,
  `owner` varchar(64) NOT NULL,
  `state` varchar(16) NOT NULL,
  `category` varchar(16) NOT NULL,
  PRIMARY KEY (`dib`, `petid`, `senttime`, `charname`, `revision`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},

	// Append-only triage history stays on Player when process events reside on Logs.
	// Event retention and resolution are independent of the zone crash ladder.
	ManifestEntry{
		.version = 41,
		.description = "2026_12_20_hs_crash_actions",
		.check = "SHOW CREATE TABLE `hs_crash_actions`",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_crash_actions` (
  `event_id` bigint unsigned NOT NULL,
  `revision` int unsigned NOT NULL,
  `actor_id` int unsigned NOT NULL,
  `actor` varchar(64) NOT NULL,
  `reason` varchar(200) NOT NULL,
  `state` varchar(16) NOT NULL,
  `at` bigint unsigned NOT NULL,
  PRIMARY KEY (`event_id`, `revision`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},

	// Queued adjustments and their durable delivery receipts belong to Player.
	ManifestEntry{
		.version = 42,
		.description = "2026_12_20_hs_currency_adjustments",
		.check = "SHOW CREATE TABLE `hs_currency_adjustments`",
		.condition = "empty",
		.match = "",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `hs_currency_adjustments` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `actor_id` int unsigned NOT NULL,
  `actor` varchar(64) NOT NULL,
  `request_id` char(36) NOT NULL,
  `character_id` int unsigned NOT NULL,
  `character_name` varchar(64) NOT NULL,
  `account_id` int unsigned NOT NULL,
  `currency_id` int unsigned NOT NULL,
  `item_id` int unsigned NOT NULL,
  `operation` varchar(8) NOT NULL,
  `amount` int unsigned NOT NULL,
  `expected` int unsigned NOT NULL,
  `desired` int unsigned NOT NULL,
  `reason` varchar(240) NOT NULL,
  `state` varchar(16) NOT NULL,
  `at` bigint unsigned NOT NULL,
  `expires` bigint unsigned NOT NULL,
  `finished` bigint unsigned DEFAULT NULL,
  PRIMARY KEY (`id`),
  UNIQUE KEY `request_key` (`request_id`),
  KEY `delivery` (`character_id`,`state`,`currency_id`),
  KEY `history` (`currency_id`,`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},

	ManifestEntry{
		.version = 43,
		.description = "2026_12_21_hs_crash_archive",
		.check = "SHOW CREATE TABLE `hs_crash_archive`",
		.condition = "empty",
		.match = "",
		.sql = R"(
	CREATE TABLE IF NOT EXISTS `hs_crash_archive` (
	  `id` bigint unsigned NOT NULL,
	  `server_version` varchar(50) NOT NULL,
	  `fingerprint` char(32) NOT NULL,
	  `created_at` datetime NOT NULL,
	  `source_resolved` tinyint unsigned NOT NULL,
	  `resolved` tinyint unsigned NOT NULL,
	  `revision` int unsigned NOT NULL DEFAULT 0,
	  PRIMARY KEY (`id`),
	  INDEX `fingerprint_id` (`fingerprint`, `id`)
	) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;
	)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},

// Used for testing
//	ManifestEntry{
//		.version = 9229,
//		.description = "new_database_check_test",
//		.check = "SHOW TABLES LIKE 'new_table'",
//		.condition = "empty",
//		.match = "",
//		.sql = R"(
//CREATE TABLE `new_table`  (
//  `id` int NOT NULL AUTO_INCREMENT,
//  PRIMARY KEY (`id`)
//);
//CREATE TABLE `new_table1`  (
//  `id` int NOT NULL AUTO_INCREMENT,
//  PRIMARY KEY (`id`)
//);
//CREATE TABLE `new_table2`  (
//  `id` int NOT NULL AUTO_INCREMENT,
//  PRIMARY KEY (`id`)
//);
//CREATE TABLE `new_table3`  (
//  `id` int NOT NULL AUTO_INCREMENT,
//  PRIMARY KEY (`id`)
//);
//)",
//	}

};

// see struct definitions for what each field does
// struct ManifestEntry {
// 	int         version{};     // database version of the migration
// 	std::string description{}; // description of the migration ex: "add_new_table" or "add_index_to_table"
// 	std::string check{};       // query that checks against the condition
// 	std::string condition{};   // condition or "match_type" - Possible values [contains|match|missing|empty|not_empty]
// 	std::string match{};       // match field that is not always used, but works in conjunction with "condition" values [missing|match|contains]
// 	std::string sql{};         // the SQL DDL that gets ran when the condition is true
// };
