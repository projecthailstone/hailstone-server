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
#include "zone/quest_data.h"

#include "common/content_feed.h"
#include "zone/zone.h"
#include "zone/zone_content_feed.h"
#include "zone/zone_content_registry.h"
#include "zone/zonedb.h"

#include "zone/zone_globals.h"

namespace hs::quests::data {

void InitZone()
{
	auto& q = ZoneQuests::Instance();
	q.SetSource(MakeSqlPublishedSource(content_db));
	q.SetZoneName([] { return zone ? std::string(zone->GetShortName()) : std::string(); });
	q.SetServed([] { return std::pair<uint64, uint32>{ZoneContentFeed::SetId(), ZoneContentFeed::Version()}; });

	// quest tables change in the same tick as items and spells (quest-data.md 4.3); a version that names no domains
	// rereads every loaded name
	hs::content::zone::OnPrepareSwap(
		hs::content::DomainBit(hs::content::kDomainQuests),
		[](std::string& error) {
			const auto& n = ZoneContentRegistry::Pending();
			return ZoneQuests::Instance().Prepare(n.set_id, n.version, n.domains == 0, error);
		},
		[] { ZoneQuests::Instance().Swap(); },
		[] { ZoneQuests::Instance().Drop(); }
	);
}

} // namespace hs::quests::data
