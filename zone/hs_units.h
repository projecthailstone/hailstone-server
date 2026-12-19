#pragma once

// Units in the zone (docs/server/world-ha.md 6.2, slice W5-5b): the dispatch points open one with HS_UNIT, each
// on the zone's player connection. Hailstorm:UnitMode 0 makes every scope a no-op. common/hs_db_unit.h has the
// mechanics.

#include "common/hs_db_unit.h"
#include "common/hs_save_policy.h"
#include "common/rulesys.h"
#include "zone/zonedb.h" // database: the zone thread's own connection (H5-3c)

namespace hs {
inline bool UnitsOn() { return RuleI(Hailstorm, UnitMode) >= 1; }
} // namespace hs

// A final save's unit (W5-6: hs::save::FinalScope): no save batching inside it, so a MarkSaveNow there saves at once,
// inside this unit, even when the site runs inside an action's batch (a death inside a packet, the zone shutdown
// inside a world message, the ghost save inside OP_ZoneEntry).
#define HS_UNIT(var, label, character_id) \
	hs::save::FinalScope var(database, (label), (character_id), hs::UnitsOn())

// An action's unit with its save batch (W5-6, world-ha.md 7; common/hs_save_policy.h): Client::MarkSaveNow's full Save
// runs once at the end, before the unit commits. For the actions that can give a reward or buy an AA: a client packet,
// a world message, a quest event, the client's tick. The final saves (~Client, OnDisconnect, zone shutdown, ghost save),
// death and bot or merc saves keep HS_UNIT: a request there saves at once, inside that unit (FinalScope).
#define HS_ACTION_UNIT(var, label, character_id) \
	hs::save::ActionScope var(database, (label), (character_id), hs::UnitsOn())
