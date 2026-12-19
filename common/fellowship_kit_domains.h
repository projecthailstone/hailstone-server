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

// Fellowship kits as content (docs/server/hailstone-native.md section 5): the domain handlers of fed domain 7
// (hs_fellowship_kit_categories) and server-only domain 23 (hs_fellowship_kits), and the zone's checked read of the
// kits. The row format and the checks are pure, in common/hailstone/fellowship_kits.h.

#include "common/content_feed.h"
#include "common/hailstone/fellowship_kits.h"
#include "common/types.h"

#include <string>
#include <vector>

class Database;

namespace hs::content {

// Registers the handlers of domains 7 and 23 (read, validate, status). Call once at startup, before the first
// apply, in the process that applies (world).
bool RegisterFellowshipKitDomains(std::string* error = nullptr);

// The rows of each domain as the handlers read them (for the zone and the tests of the read's SQL shape).
bool ReadKitCategoryRows(Database& db, Rows& rows, std::string& error);
bool ReadKitRows(Database& db, Rows& rows, std::string& error);

// A zone's kits: hs_fellowship_kits and the journal's domains 23 and 7 (hs_content_feed) as the zone reads them,
// resolved by hailstone::fellowship::ResolveZoneKits (the rules are there and unit-tested). told_version is the
// version world told the zone (0: any).
hailstone::fellowship::ZoneLoadResult LoadZoneKits(Database& db, uint32 told_version, hailstone::fellowship::ZoneLoadMode mode);

} // namespace hs::content
