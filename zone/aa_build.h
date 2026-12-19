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

// A zone's AA maps from the registry's AA rows (docs/server/content-registry.md 9.3, slice R5). This was
// ZoneDatabase::LoadAlternateAdvancementAbilities (the table reads) and the linking of Zone::LoadAlternateAdvancement;
// the rows now come from the AA file of the version the zone plays by (hs::content::Now().Aa()), so a zone reads no AA
// table and a content apply can swap the maps between ticks. Nothing here needs a zone, so the unit tests build maps
// from rows of their own.

#include "zone/aa_ability.h"

#include <memory>
#include <string>
#include <unordered_map>

namespace hs::content {
struct AaData;
}

namespace AA {

using AbilityMap = std::unordered_map<int, std::unique_ptr<Ability>>;
using RankMap    = std::unordered_map<int, std::unique_ptr<Rank>>;

// The maps from the rows, as the old loader built them from the tables: enabled abilities only (the classes shifted
// left by one bit, as the client has them), every rank, effects of slot 1 and up, prerequisites with an aa_id and
// points above 0; then linked (Link). False, with the maps emptied and the reason, when the enabled abilities, the
// ranks, the effects or the prerequisites are empty (the old loader refused those too).
bool BuildAlternateAdvancement(
	const hs::content::AaData& rows, AbilityMap& abilities, RankMap& ranks, std::string* error = nullptr);

// The links Zone::LoadAlternateAdvancement made: each ability's first rank, and along its chain each rank's prev and
// next, base ability, current value, total cost and the prerequisites inherited from the ranks before it.
void LinkAlternateAdvancement(AbilityMap& abilities, RankMap& ranks);

} // namespace AA
