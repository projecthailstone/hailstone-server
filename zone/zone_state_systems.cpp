#include "zone/zone_state_systems.h"

#include "zone/entity.h"
#include "zone/mob.h"

#include "zone/zone_globals.h"

namespace hs::zone_state {

Mob *ResolveMob(uint16 entity_id, uint64 uid)
{
	if (uid == 0) {
		return nullptr;
	}
	if (Mob *m = entity_id ? entity_list.GetMob(entity_id) : nullptr; m && m->GetUid() == uid) {
		return m;
	}
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (m && m->GetUid() == uid) {
			return m;
		}
	}
	return nullptr;
}

uint64 MobUid(uint16 entity_id)
{
	Mob *m = entity_id ? entity_list.GetMob(entity_id) : nullptr;
	return m ? m->GetUid() : 0;
}

void GatherSystems(SystemsState &out)
{
	out = SystemsState{};
	GatherHousing(out);
	GatherFellowships(out);
	GatherGuildWars(out);
	GatherGuildBanners(out);
	GatherMarketplace(out);
	GatherMercTransfers(out);
	GatherTrophyTribute(out);
}

void ApplySystems(const SystemsState &in, Notes &notes)
{
	ApplyHousing(in, notes);
	ApplyFellowships(in, notes);
	ApplyGuildWars(in, notes);
	ApplyGuildBanners(in, notes);
	ApplyMarketplace(in, notes);
	ApplyMercTransfers(in, notes);
	ApplyTrophyTribute(in, notes);
}

} // namespace hs::zone_state
