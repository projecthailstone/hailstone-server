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

#include "common/repositories/base/base_spells_new_repository.h"

#include "common/content_feed.h"
#include "common/database.h"
#include "common/strings.h"

class SpellsNewRepository: public BaseSpellsNewRepository {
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
     * SpellsNewRepository::GetByZoneAndVersion(int zone_id, int zone_version)
     * SpellsNewRepository::GetWhereNeverExpires()
     * SpellsNewRepository::GetWhereXAndY()
     * SpellsNewRepository::DeleteWhereXAndY()
     *
     * Most of the above could be covered by base methods, but if you as a developer
     * find yourself re-using logic for other parts of the code, its best to just make a
     * method that can be re-used easily elsewhere especially if it can use a base repository
     * method and encapsulate filters there
     */

	// Custom extended repository methods here
	// Each spell's spells_us.txt line, by id. The line is joined here from the column values, a NULL column as an
	// empty field: CONCAT_WS in SQL drops a NULL and shifts every later field. client_files/export and the content
	// feed (common/content_feed.h) both take their lines from this.
	static std::vector<std::pair<int32_t, std::string>> GetSpellFileLinesById(Database& db, const std::string& where = "")
	{
		std::vector<std::pair<int32_t, std::string>> lines;
		ReadSpellFileLinesById(db, lines, where);
		return lines;
	}

	// As GetSpellFileLinesById, but false when the query failed (lines is then empty), so a failed read is not taken
	// for an empty table.
	static bool ReadSpellFileLinesById(
		Database& db, std::vector<std::pair<int32_t, std::string>>& lines, const std::string& where = "")
	{
		lines.clear();

		auto results = db.QueryDatabase(
			fmt::format(
				"SELECT {} FROM {} {} ORDER BY {} ASC",
				ColumnsRaw(),
				TableName(),
				where.empty() ? "" : "WHERE " + where,
				PrimaryKey()
			)
		);
		if (!results.Success()) {
			return false;
		}

		const int columns = static_cast<int>(Columns().size());

		for (auto row : results) {
			std::vector<const char*> fields(columns);
			for (int i = 0; i < columns; ++i) {
				fields[i] = row[i];
			}
			lines.emplace_back(row[0] ? Strings::ToInt(row[0]) : 0, hs::content::FileLine(fields));
		}

		return true;
	}

	static std::vector<std::string> GetSpellFileLines(Database& db)
	{
		std::vector<std::string> lines;

		for (auto& e : GetSpellFileLinesById(db)) {
			lines.emplace_back(std::move(e.second));
		}

		return lines;
	}
};
