#pragma once
#include "common/zone_state/npc_ai_records.h"

namespace hs::zone_state {

// A cold restart has no continuing play sessions. Preserve AI schedules and
// buffs, but never resume an attack or a pending spell against an old id.
inline void PrepareColdCombat(NpcCombatState& state)
{
	state.hate.clear();
	for (auto& [uid, ai] : state.ai) {
		ai.cast.reset();
		ai.timers.erase(kAiTimerSpellEnd);
		ai.target = {};
		ai.delay_timer = ai.combat_event = ai.primary_aggro = ai.assist_aggro = false;
		ai.assist_cap = 0;
	}
}

} // namespace hs::zone_state
