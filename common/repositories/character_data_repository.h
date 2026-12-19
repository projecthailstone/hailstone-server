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

#include "common/repositories/base/base_character_data_repository.h"

#include "common/database.h"
#include "common/strings.h"



class CharacterDataRepository: public BaseCharacterDataRepository {
public:

    /**
     * This file was auto generated and can be modified and extended upon
     *
     * Base repository methods are automatically
     * generated in the "base" version of this repository. The base repository
     * is immutable and to be left untouched, while methods in this class
     * are used as extension methods for more specific persistence-layer
     * accessors or mutators.
     *
     * Base Methods (Subject to be expanded upon in time)
     *
     * Note: Not all tables are designed appropriately to fit functionality with all base methods
     *
     * InsertOne
     * UpdateOne
     * DeleteOne
     * FindOne
     * GetWhere(std::string where_filter)
     * DeleteWhere(std::string where_filter)
     * InsertMany
     * All
     *
     * Example custom methods in a repository
     *
     * CharacterDataRepository::GetByZoneAndVersion(int zone_id, int zone_version)
     * CharacterDataRepository::GetWhereNeverExpires()
     * CharacterDataRepository::GetWhereXAndY()
     * CharacterDataRepository::DeleteWhereXAndY()
     *
     * Most of the above could be covered by base methods, but if you as a developer
     * find yourself re-using logic for other parts of the code, its best to just make a
     * method that can be re-used easily elsewhere especially if it can use a base repository
     * method and encapsulate filters there
     */

	// Custom extended repository methods here
	static uint32 GetSecondsSinceLastLogin(Database &db, const std::string& name)
	{
		auto results = db.QueryDatabase(
			fmt::format(
				"SELECT (UNIX_TIMESTAMP(NOW()) - last_login) FROM {} WHERE name = '{}'",
				TableName(),
				Strings::Escape(name)
			)
		);

		if (!results.RowCount() || !results.Success()) {
			return 0;
		}

		auto row = results.begin();

		return Strings::ToUnsignedInt(row[0]);
	}

	static CharacterData FindByName(
		Database& db,
		const std::string& character_name
	)
	{
		auto l = CharacterDataRepository::GetWhere(
			db,
			fmt::format(
				"`name` = '{}' LIMIT 1",
				Strings::Escape(character_name)
			)
		);

		return l.empty() ? CharacterDataRepository::NewEntity() : l.front();
	}

	struct InstancePlayerCount {
		int32_t instance_id;
		uint32_t zone_id;
		uint32_t player_count;
	};

	static std::vector<InstancePlayerCount> GetInstanceZonePlayerCounts(Database& db, int zone_id) {
		std::vector<InstancePlayerCount> zone_player_counts;

		uint64_t shard_instance_duration = 3155760000;

		auto query = fmt::format(SQL(
			SELECT
				zone_id,
				0 AS instance_id,
				COUNT(id) AS player_count
				FROM
				character_data
			WHERE
				zone_instance = 0
				AND zone_id = {}
				AND last_login >= UNIX_TIMESTAMP(NOW()) - 600
			GROUP BY
				zone_id
			ORDER BY
				zone_id, player_count DESC
		), zone_id);

		auto results = db.QueryDatabase(query);
		for (auto row = results.begin(); row != results.end(); ++row) {
			InstancePlayerCount e{};
			e.zone_id      = std::stoi(row[0]);
			e.instance_id  = 0;
			e.player_count = std::stoi(row[2]);
			zone_player_counts.push_back(e);
		}

		if (zone_player_counts.empty()) {
			InstancePlayerCount e{};
			e.zone_id      = zone_id;
			e.instance_id  = 0;
			e.player_count = 0;
			zone_player_counts.push_back(e);
		}

		// duration 3155760000 is for shards explicitly
		query = fmt::format(
			SQL(
				SELECT
				i.id AS instance_id,
				i.zone AS zone_id,
				COUNT(c.id) AS player_count
				FROM
				instance_list  i
				LEFT           JOIN
				character_data c
				ON
				i.zone = c.zone_id
				AND i.id = c.zone_instance
				AND c.last_login >= UNIX_TIMESTAMP(NOW()) - 600
				AND (i.start_time + i.duration >= UNIX_TIMESTAMP(NOW()) OR i.never_expires = 0)
				AND i.duration = {}
				WHERE
				i.zone IS NOT NULL AND i.zone = {}
				GROUP BY
				i.id, i.zone, i.version
				ORDER BY
				i.id ASC;
			), shard_instance_duration, zone_id
		);

		results = db.QueryDatabase(query);
		if (!results.Success() || results.RowCount() == 0) {
			return zone_player_counts;
		}

		for (auto row = results.begin(); row != results.end(); ++row) {
			InstancePlayerCount e{};
			e.instance_id  = std::stoi(row[0]);
			e.zone_id      = std::stoi(row[1]);
			e.player_count = std::stoi(row[2]);
			zone_player_counts.push_back(e);
		}

		return zone_player_counts;
	}

	static std::vector<uint32_t> GetCharacterIDsByAccountID(
		Database& db,
		uint32_t  account_id
	)
	{
		std::vector<uint32_t> character_ids;

		auto query = fmt::format(
			"SELECT id FROM character_data WHERE account_id = {} AND deleted_at IS NULL",
			account_id
		);

		auto results = db.QueryDatabase(query);
		if (results.Success()) {
			for (auto row : results) {
				if (row[0]) {
					character_ids.push_back(static_cast<uint32_t>(std::stoul(row[0])));
				}
			}
		}

		return character_ids;
	}

	static uint32_t GetTotalTimePlayed(Database& db, uint32_t account_id)
	{
		auto query = fmt::format(
			"SELECT SUM(time_played) FROM `character_data` WHERE `account_id` = {}",
			account_id
		);

		auto results = db.QueryDatabase(query);
		if (!results.Success()) {
			return 0;
		}

		auto row = results.begin();
		return Strings::ToUnsignedInt(row[0]);
	}

	// hailstorm (W5-4b, docs/server/world-ha.md 5.6): the zone's whole-row save, without the chat mail key. World
	// writes `mailkey` at every OP_EnterWorld; a session's last save that still held the old key wrote it back and broke
	// the new session's chat login. An insert of a new row still writes the key it has. The values are ReplaceOne's;
	// a table with columns this list does not have is saved with ReplaceOne (and logged by the caller).
	static bool SaveKeepingMailKey(Database& db, const CharacterData &e)
	{
		std::vector<std::string> v;

		v.push_back(std::to_string(e.id));
		v.push_back(std::to_string(e.account_id));
		v.push_back("'" + Strings::Escape(e.name) + "'");
		v.push_back("'" + Strings::Escape(e.last_name) + "'");
		v.push_back("'" + Strings::Escape(e.title) + "'");
		v.push_back("'" + Strings::Escape(e.suffix) + "'");
		v.push_back(std::to_string(e.zone_id));
		v.push_back(std::to_string(e.zone_instance));
		v.push_back(std::to_string(e.y));
		v.push_back(std::to_string(e.x));
		v.push_back(std::to_string(e.z));
		v.push_back(std::to_string(e.heading));
		v.push_back(std::to_string(e.gender));
		v.push_back(std::to_string(e.race));
		v.push_back(std::to_string(e.class_));
		v.push_back(std::to_string(e.level));
		v.push_back(std::to_string(e.deity));
		v.push_back(std::to_string(e.birthday));
		v.push_back(std::to_string(e.last_login));
		v.push_back(std::to_string(e.time_played));
		v.push_back(std::to_string(e.level2));
		v.push_back(std::to_string(e.anon));
		v.push_back(std::to_string(e.gm));
		v.push_back(std::to_string(e.face));
		v.push_back(std::to_string(e.hair_color));
		v.push_back(std::to_string(e.hair_style));
		v.push_back(std::to_string(e.beard));
		v.push_back(std::to_string(e.beard_color));
		v.push_back(std::to_string(e.eye_color_1));
		v.push_back(std::to_string(e.eye_color_2));
		v.push_back(std::to_string(e.drakkin_heritage));
		v.push_back(std::to_string(e.drakkin_tattoo));
		v.push_back(std::to_string(e.drakkin_details));
		v.push_back(std::to_string(e.ability_time_seconds));
		v.push_back(std::to_string(e.ability_number));
		v.push_back(std::to_string(e.ability_time_minutes));
		v.push_back(std::to_string(e.ability_time_hours));
		v.push_back(std::to_string(e.exp));
		v.push_back(std::to_string(e.exp_enabled));
		v.push_back(std::to_string(e.aa_points_spent));
		v.push_back(std::to_string(e.aa_exp));
		v.push_back(std::to_string(e.aa_points));
		v.push_back(std::to_string(e.group_leadership_exp));
		v.push_back(std::to_string(e.raid_leadership_exp));
		v.push_back(std::to_string(e.group_leadership_points));
		v.push_back(std::to_string(e.raid_leadership_points));
		v.push_back(std::to_string(e.points));
		v.push_back(std::to_string(e.cur_hp));
		v.push_back(std::to_string(e.mana));
		v.push_back(std::to_string(e.endurance));
		v.push_back(std::to_string(e.intoxication));
		v.push_back(std::to_string(e.str));
		v.push_back(std::to_string(e.sta));
		v.push_back(std::to_string(e.cha));
		v.push_back(std::to_string(e.dex));
		v.push_back(std::to_string(e.int_));
		v.push_back(std::to_string(e.agi));
		v.push_back(std::to_string(e.wis));
		v.push_back(std::to_string(e.extra_haste));
		v.push_back(std::to_string(e.zone_change_count));
		v.push_back(std::to_string(e.toxicity));
		v.push_back(std::to_string(e.hunger_level));
		v.push_back(std::to_string(e.thirst_level));
		v.push_back(std::to_string(e.ability_up));
		v.push_back(std::to_string(e.ldon_points_guk));
		v.push_back(std::to_string(e.ldon_points_mir));
		v.push_back(std::to_string(e.ldon_points_mmc));
		v.push_back(std::to_string(e.ldon_points_ruj));
		v.push_back(std::to_string(e.ldon_points_tak));
		v.push_back(std::to_string(e.ldon_points_available));
		v.push_back(std::to_string(e.tribute_time_remaining));
		v.push_back(std::to_string(e.career_tribute_points));
		v.push_back(std::to_string(e.tribute_points));
		v.push_back(std::to_string(e.tribute_active));
		v.push_back(std::to_string(e.pvp_status));
		v.push_back(std::to_string(e.pvp_kills));
		v.push_back(std::to_string(e.pvp_deaths));
		v.push_back(std::to_string(e.pvp_current_points));
		v.push_back(std::to_string(e.pvp_career_points));
		v.push_back(std::to_string(e.pvp_best_kill_streak));
		v.push_back(std::to_string(e.pvp_worst_death_streak));
		v.push_back(std::to_string(e.pvp_current_kill_streak));
		v.push_back(std::to_string(e.pvp2));
		v.push_back(std::to_string(e.pvp_type));
		v.push_back(std::to_string(e.show_helm));
		v.push_back(std::to_string(e.group_auto_consent));
		v.push_back(std::to_string(e.raid_auto_consent));
		v.push_back(std::to_string(e.guild_auto_consent));
		v.push_back(std::to_string(e.leadership_exp_on));
		v.push_back(std::to_string(e.RestTimer));
		v.push_back(std::to_string(e.air_remaining));
		v.push_back(std::to_string(e.autosplit_enabled));
		v.push_back(std::to_string(e.lfp));
		v.push_back(std::to_string(e.lfg));
		v.push_back("'" + Strings::Escape(e.mailkey) + "'");
		v.push_back(std::to_string(e.xtargets));
		v.push_back(std::to_string(e.first_login));
		v.push_back(std::to_string(e.ingame));
		v.push_back(std::to_string(e.e_aa_effects));
		v.push_back(std::to_string(e.e_percent_to_aa));
		v.push_back(std::to_string(e.e_expended_aa_spent));
		v.push_back(std::to_string(e.aa_points_spent_old));
		v.push_back(std::to_string(e.aa_points_old));
		v.push_back(std::to_string(e.e_last_invsnapshot));
		v.push_back("FROM_UNIXTIME(" + (e.deleted_at > 0 ? std::to_string(e.deleted_at) : "null") + ")");
		v.push_back(std::to_string(e.illusion_block));

		const auto columns = Columns();
		if (v.size() != columns.size()) {
			return ReplaceOne(db, e) > 0;
		}
		std::vector<std::string> update;
		for (const auto& c : columns) {
			if (c != "id" && c != "mailkey") {
				update.push_back(fmt::format("{0} = VALUES({0})", c));
			}
		}
		auto results = db.QueryDatabase(
			fmt::format(
				"INSERT INTO {} ({}) VALUES ({}) ON DUPLICATE KEY UPDATE {}",
				TableName(),
				ColumnsRaw(),
				Strings::Implode(",", v),
				Strings::Implode(", ", update)
			)
		);
		return results.Success();
	}
};
