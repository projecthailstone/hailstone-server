#pragma once

// World containers' last user by character (docs/server/zone-state.md 16.13, step 5 wave 7 slice WC; owner's
// answer 2026-12-14 in step5-plan.md section 4).
//
// A world tradeskill container (a forge, an oven: an `object` row of a tradeskill type with no item) keeps what a
// player left in it, in `object_contents` (player DB). Stock EQEmu clears its no-drop and no-rent items when a
// different player opens it (Object::HandleClick, ItemInstance::ClearByFlags), and tells players apart by their
// Client pointer: after a zone restart, a move or a takeover every Client is new, so even the same player found the
// container cleared. Hailstorm remembers the last user by character id instead:
//
//   - in memory (Object::m_last_user_id), set where stock set its pointer (Object::Close, the user leaving the zone);
//   - in the player DB: `object_contents.hs_last_user` (custom migration below), stamped on every row of the
//     container by ZoneDatabase::SaveWorldContainer in the same unit that writes the rows, and read back by
//     LoadWorldContainer, so a zone that boots after a crash (kill -9, no state saved) knows it;
//   - in the zone state: section 11 kind 3 `world_container` (zone_records.h), so a load in place, a planned move and
//     a takeover carry it with the rest of the zone.
//
// The same character reopening keeps the items; any other character (or any character when the last user is not
// known: 0) clears them as stock does, and Hailstorm writes the cleared container back, so the cleared items do not
// come back at the next boot.

#include "common/types.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace EQ { class ItemInstance; }

namespace hs::world_container {

// Custom migration (common/database/database_update_manifest_custom.h): the column, added when it is missing.
extern const char *const kMigrationCheck;
extern const char *const kMigrationSql;

// Whether opening the container clears its no-drop and no-rent items for `opener` (both character ids). Stock's rule,
// by character: a character other than the last user clears; an unknown last user (0) counts as another character.
constexpr bool ClearsOnOpen(uint32 last_user, uint32 opener) { return last_user == 0 || opener != last_user; }

// The character a container answers to now: the one using it, else the last one (0: none). The zone state's record
// and the DB stamp both carry this one: the user of an open container becomes its last user when it closes it or
// leaves.
constexpr uint32 Effective(uint32 user, uint32 last_user) { return user ? user : last_user; }

// Stamps every row of the container with the character (run right after the rows are written).
std::string StampSql(uint32 zone_id, uint32 parent_id, uint32 character_id);
// The container's stamp: one row, one column (0 or NULL: unknown).
std::string LastUserSql(uint32 parent_id);
// The stamps of the containers that have rows: one row per container with rows (parentid, stamp). An empty list
// gives an empty string (nothing to ask).
std::string LastUsersSql(const std::vector<uint32> &parent_ids);

// Object::Close's hand-back (review fix): pops every item of `container` and gives it to `give` (the user's
// inventory: true when the inventory write saved). An item whose write was refused (false: a poisoned character, a
// session retired by a ghost hand-over, W5-5d) goes back into its slot with the charges it still has, so the container
// keeps it. Returns true when the container's contents changed (an item left, or part of a stack did), the only case
// in which the caller writes the container back to object_contents: a refused hand-back must leave the rows as they
// are, else the item would be in neither table.
bool ReturnItems(EQ::ItemInstance &container, const std::function<bool(EQ::ItemInstance *)> &give);

} // namespace hs::world_container
