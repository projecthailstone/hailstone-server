#pragma once

// The phase-one systems in the zone state (docs/server/zone-state.md 2.5, slice S5-10). Each system keeps its
// per-zone state in file-scope maps of its own .cpp; it reads them into a SystemsState (common/zone_state/
// system_records.h) and puts them back through the two functions declared for it here, which it defines at the end of
// its own file (so the maps stay private to it). GatherSystems and ApplySystems call them all.
//
// Apply puts the saved entries in place of the system's own, quietly (no packet, no message): a load runs at a tick
// boundary and the systems read these maps only when a player acts or a timer fires.

#include "common/types.h"
#include "common/zone_state/system_records.h"

#include <string>
#include <vector>

class Mob;

namespace hs::zone_state {

using Notes = std::vector<std::string>;

// The NPC a saved reference names: the mob at `entity_id` when its uid is `uid`, else the mob with that uid (an
// entity moved to another id by the load). nullptr when uid is 0 or no mob has it.
Mob *ResolveMob(uint16 entity_id, uint64 uid);
// The uid of the mob at `entity_id`, 0 when there is none.
uint64 MobUid(uint16 entity_id);

void GatherSystems(SystemsState &out);
void ApplySystems(const SystemsState &in, Notes &notes);

// zone/housing.cpp: kinds 1, 65-70.
void GatherHousing(SystemsState &out);
void ApplyHousing(const SystemsState &in, Notes &notes);
// zone/fellowship.cpp: kinds 2, 64.
void GatherFellowships(SystemsState &out);
void ApplyFellowships(const SystemsState &in, Notes &notes);
// zone/guild_war.cpp: kind 71.
void GatherGuildWars(SystemsState &out);
void ApplyGuildWars(const SystemsState &in, Notes &notes);
// zone/guild_banner.cpp: kind 72.
void GatherGuildBanners(SystemsState &out);
void ApplyGuildBanners(const SystemsState &in, Notes &notes);
// zone/marketplace.cpp: kind 73.
void GatherMarketplace(SystemsState &out);
void ApplyMarketplace(const SystemsState &in, Notes &notes);
// zone/merc_transfer.cpp: kinds 74, 75.
void GatherMercTransfers(SystemsState &out);
void ApplyMercTransfers(const SystemsState &in, Notes &notes);
// zone/trophy_tribute.cpp: kind 76.
void GatherTrophyTribute(SystemsState &out);
void ApplyTrophyTribute(const SystemsState &in, Notes &notes);

} // namespace hs::zone_state
