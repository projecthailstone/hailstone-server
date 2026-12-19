#pragma once

// The zone's side of hs_zone_effects (docs/server/zone-state.md 10.1 and 10.3, slice S5-12; the table, its SQL and
// the restore plan are common/hs_zone_effects.h). Writers are called where the action happens, inside its unit (on the
// zone's own connection, world-ha.md R-W1): loot taken from an NPC corpse, an object picked up or dropped, an NPC's
// death, a temporary merchant list changed, a world container's contents written, and a quest's grant outside a client
// packet. A load from a copy (S5-20's takeover; #zonestate load <file> effects on a test server) applies the rows above
// its snapshot's seq with Restore.
//
// Grants (kind 6): the quest event dispatch (zone/quest_parser_collection.cpp) opens a SourceScope with the event's
// source and key; Client::HandlePacket opens a PacketScope. A grant (SummonItem, AddMoneyToPP, a quest's AddEXP or
// SetEXP) made inside a SourceScope and outside any PacketScope writes a kind 6 row, or, when a reward credit armed by
// Restore matches it, is skipped (the player already has it).
//
// State is per zone thread (class Z, thread_local): the credits and the scope stacks.

#include "common/types.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class Client;
class DBcore;
class Corpse;
class NPC;
class Object;

namespace hs::zone_effects {
struct RestorePlan;
}

namespace hs::effects {

// Client::HandlePacket: grants inside are a packet's (no kind 6 row; the client does not send the packet again).
class PacketScope {
public:
	PacketScope();
	~PacketScope();
	PacketScope(const PacketScope &)            = delete;
	PacketScope &operator=(const PacketScope &) = delete;
};

// A quest or add-on event (the quest event dispatch): its source's uid (the NPC, bot or merc whose event runs; 0 for
// the zone, a player, an item or an encounter) and its event key (hs::zone_effects::EventKey: the timer's or signal's
// name for EVENT_TIMER and EVENT_SIGNAL, else the event id alone). The innermost scope is the grant's source.
class SourceScope {
public:
	SourceScope(uint64 source_uid, uint32 event_id, std::string_view data);
	~SourceScope();
	SourceScope(const SourceScope &)            = delete;
	SourceScope &operator=(const SourceScope &) = delete;

private:
	uint64 prev_uid_ = 0;
	uint32 prev_key_ = 0;
	bool   prev_on_  = false;
};

// The grants. Each returns false when the grant must be skipped (a reward credit matched it, logged); otherwise it
// wrote a kind 6 row when the grant is one (inside a SourceScope, outside a PacketScope) and returns true.
bool GrantItem(Client *c, uint32 item_id, int32 charges);
bool GrantCoin(Client *c, int64 copper);
bool GrantExp(Client *c, int64 exp, int64 aa_exp);
// Inside Client::AddEXP: its SetEXP is part of the same grant, not one of its own.
class ExpGrantScope {
public:
	ExpGrantScope();
	~ExpGrantScope();
	static bool Active();
};

// The writers (each one row; a failed insert is logged and the action goes on as before).
void CorpseItemTaken(Corpse *corpse, Client *looter, uint32 item_id, int16 equip_slot, int32 charges);
void CorpseCoinTaken(Corpse *corpse, Client *looter, int64 copper);
void ObjectTaken(Object *object, uint32 character_id);
void ObjectDropped(Object *object, uint32 character_id);
// An NPC's death (not a pet's, swarm pet's, bot's or merc's): always written (world-ha.md R-W3). `corpse` null: none.
void NpcDied(NPC *npc, Corpse *corpse);
void MerchantStock(uint32 merchant_id, uint32 item_id, int32 charges);
void ContainerChanged(uint32 parent_id, uint32 zone_id, uint32 character_id);
// The character whose action changes a world container now (Client::SwapItem, a combine, Object::Close): written as
// the kind 7 row's character_id.
class ContainerUser {
public:
	explicit ContainerUser(uint32 character_id);
	~ContainerUser();

private:
	uint32 prev_ = 0;
};
// The character a world container's rows are written for (slice WC, object_contents.hs_last_user): the ContainerUser
// in scope, else the container's own user or last user (a quest's Object::PutItem), 0 when none is known.
uint32 ContainerUserNow(uint32 parent_id);

// A world container's move or combine as one transaction (Client::SwapItem, the combine packet): with no unit open on
// the connection (Hailstorm:UnitMode 0) a strict transaction, committed at the scope's end (rolled back when a statement
// inside failed); inside a unit, or with `enabled` false, nothing (the unit is the transaction).
class OneTransaction {
public:
	OneTransaction(DBcore &db, std::string_view what, bool enabled = true);
	~OneTransaction();
	OneTransaction(const OneTransaction &)            = delete;
	OneTransaction &operator=(const OneTransaction &) = delete;

private:
	DBcore     *db_ = nullptr;
	std::string what_;
};

// A load from a copy: the rows above `snapshot_seq` applied before the first tick (ZoneAccess::ApplyEffects), the
// reward credits armed for ZoneState:ReplayCreditSeconds, and the zone's seq raised above every row. `arm_credits`
// false for the rollback load (zone-state.md 11.3, step 5). False with a line in `notes` when the rows could not be
// read (nothing applied).
bool Restore(uint64 snapshot_seq, bool arm_credits, std::vector<std::string> &notes);

// Each tick: expired credits dropped (logged).
void Process();
// #zonestate effects: the zone's rows above `above_seq` (at most `limit`, the newest), one line each, and the credits.
void Describe(uint64 above_seq, uint32 limit, std::vector<std::string> &lines);
size_t CreditsLeft();
// The wall clock in Unix ms (a kind 4 row's time of death; a takeover may read it on another host).
uint64 UnixNowMs();

} // namespace hs::effects
