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

#include "common/repositories/base/base_guild_relations_repository.h"

#include "common/database.h"
#include "common/strings.h"

#include <algorithm>

class GuildRelationsRepository: public BaseGuildRelationsRepository {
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
     * GuildRelationsRepository::GetByZoneAndVersion(int zone_id, int zone_version)
     * GuildRelationsRepository::GetWhereNeverExpires()
     * GuildRelationsRepository::GetWhereXAndY()
     * GuildRelationsRepository::DeleteWhereXAndY()
     *
     * Most of the above could be covered by base methods, but if you as a developer
     * find yourself re-using logic for other parts of the code, its best to just make a
     * method that can be re-used easily elsewhere especially if it can use a base repository
     * method and encapsulate filters there
     */

	// Custom extended repository methods here

	// [parity:housing-guild] Guild war (zone/guild_war.cpp). One row per pair, the lower guild id in
	// guild1. `expires_at` (custom migration 7) is not in the generated base columns, so it is written
	// and filtered with plain SQL here. Peace deletes the row.
	static constexpr int8_t RelationWar = 1;

	static std::string PairFilter(uint32_t a, uint32_t b)
	{
		return fmt::format("`guild1` = {} AND `guild2` = {}", std::min(a, b), std::max(a, b));
	}

	static int DeleteExpired(Database& db)
	{
		return DeleteWhere(db, "`expires_at` <> 0 AND `expires_at` <= UNIX_TIMESTAMP()");
	}

	static bool IsAtWar(Database& db, uint32_t a, uint32_t b)
	{
		if (!a || !b || a == b) {
			return false;
		}
		return !GetWhere(
			db,
			fmt::format(
				"{} AND `relation` = {} AND (`expires_at` = 0 OR `expires_at` > UNIX_TIMESTAMP())",
				PairFilter(a, b),
				RelationWar
			)
		).empty();
	}

	static bool SetWar(Database& db, uint32_t a, uint32_t b, uint32_t expires_at)
	{
		DeleteWhere(db, PairFilter(a, b));
		auto results = db.QueryDatabase(
			fmt::format(
				"INSERT INTO `guild_relations` (`guild1`, `guild2`, `relation`, `expires_at`) VALUES ({}, {}, {}, {})",
				std::min(a, b),
				std::max(a, b),
				RelationWar,
				expires_at
			)
		);
		return results.Success();
	}

	static int ClearPair(Database& db, uint32_t a, uint32_t b)
	{
		return DeleteWhere(db, PairFilter(a, b));
	}

};
