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

// World routing per zone owner and epoch (docs/server/zone-state.md 7.2 step 5, 7.6, 13; slice S5-14).
//
// A zone (zone id and instance id) can have more than one zone server registered for it: the owner, an older
// registration at the same epoch (a standby, promoted when the owner goes), a shadow being built for a planned move,
// a held source after a move, or a registration from an older epoch (stale, ignored). World routes zone-ins,
// character-targeted messages and cross-zone broadcasts to the owner only.
//
// The rules:
//   - a registration carries an epoch and a role (owner, shadow, held). SetZone registers as owner at the epoch the
//     zone server last announced with zone.owner, 0 until then; since S5-13 every zone announces the epoch it took
//     in hs_zone_owner at its boot (and again on every new world connection), before its SetZone;
//   - per zone the registry keeps the highest owner epoch it has accepted, for world's life (also once nobody runs
//     the zone: an older epoch that registers after the newer owner went is still stale). Since S5-13 world seeds it
//     from hs_zone_owner before the zone's first registration (SeedHighest), so after a world restart an older owner
//     that registers first is stale too;
//   - a registration with no claim (a SetZone with no zone.owner since the zone server's boot: before S5-13 every
//     zone; since, only a zone whose take failed below Hailstorm:UnitMode 2) is epoch 0 when the zone has an owner, and adopts the zone's highest epoch when it has none: a zone left
//     with only stale, shadow or held registrations (or none) is taken by the next process world boots for it, so a
//     hand-made test epoch, a dead epoch-E owner beside an older process, or a dead move target never strands it;
//   - an owner claim below that epoch is stale: kept, never routed to, never promoted;
//   - among the owner claims at the highest epoch the newest registration wins; the others are standbys;
//   - shadows and held sources are never routed to and never become the owner by themselves;
//   - when the owner goes, the newest standby at the highest epoch becomes the owner; with none the zone has no owner.
//
// Also the HsCluster JSON for it (envelope: common/hs_cluster.h):
//   zone.owner          host -> world: {zone_id, instance_id, epoch, role}; with a request_id world replies with the
//                       same op: {accepted, state, owner (zone server id), epoch (the zone's highest), reason}
//   zone.owner_changed  world -> every zone server registered for the zone: {zone_id, instance_id, epoch, owner,
//                       previous, reason}; owner 0 when the zone has none
//
// No sockets, clocks or SQL here: tests/zonelist_owner_test.h runs it with synthetic epochs.

#include "common/json/json.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hs::zone_routing {

namespace op {
constexpr const char* kZoneOwner    = "zone.owner";
constexpr const char* kOwnerChanged = "zone.owner_changed";
} // namespace op

// What a zone server says it is for its zone.
enum class Role : uint8_t { Owner = 0, Shadow = 1, Held = 2 };
const char* RoleName(Role role);
bool ParseRole(const std::string& name, Role& out);

// What the registry made of a registration.
enum class State : uint8_t {
	Owner   = 0, // routed to
	Standby = 1, // an owner claim at the highest epoch, older than the owner's
	Shadow  = 2,
	Held    = 3,
	Stale   = 4, // an owner claim below the zone's highest epoch
};
const char* StateName(State state);

struct Key {
	uint32_t zone_id     = 0;
	uint32_t instance_id = 0;
	bool operator<(const Key& o) const
	{
		return zone_id != o.zone_id ? zone_id < o.zone_id : instance_id < o.instance_id;
	}
	bool operator==(const Key& o) const { return zone_id == o.zone_id && instance_id == o.instance_id; }
};

struct Registration {
	uint32_t server_id = 0;
	Key      key;
	uint64_t epoch     = 0;
	Role     role      = Role::Owner;
	State    state     = State::Owner;
	uint64_t seq       = 0; // registration order; higher is newer
};

// The owner of a zone moved (owner or previous 0: none).
struct Change {
	Key         key;
	uint32_t    previous = 0;
	uint32_t    owner    = 0;
	uint64_t    epoch    = 0; // the owner's epoch (the zone's highest when it has no owner)
	std::string reason;
};

struct Outcome {
	State               state   = State::Owner; // this registration's state
	uint32_t            owner   = 0;             // the zone's owner after it
	uint64_t            highest = 0;             // the zone's highest owner epoch after it
	std::string         reason;                  // why it is not the owner
	std::vector<Change> changes;                 // at most one per zone touched
};

class Registry {
public:
	// A zone server registers for a zone. A zone server is registered for one zone at most: a registration for
	// another zone first drops the old one (its change, if any, is in `changes`). The same server registering the
	// same zone, epoch and role again changes nothing (it does not become newer).
	Outcome Register(uint32_t server_id, Key key, uint64_t epoch, Role role);
	// A zone server registers for a zone without a claim (no zone.owner since its boot): already registered for
	// that zone it stays as it is; else as owner at epoch 0 when the zone has an owner, at the zone's highest epoch
	// when it has none (it becomes the owner). With adopt false (world at Hailstorm:UnitMode 2 or more, S5-13 and
	// 16.10: a zone holding no epoch never owns a zone that has one) it is always epoch 0: stale once the zone has an
	// epoch, the newest at epoch 0 otherwise.
	Outcome RegisterUnclaimed(uint32_t server_id, Key key, bool adopt = true);
	// The zone server went away or runs no zone now.
	std::vector<Change> Unregister(uint32_t server_id);

	// 0 when the zone has no owner.
	uint32_t Owner(Key key) const;
	// The owner of instance `instance_id` (any zone id), 0 when none.
	uint32_t OwnerOfInstance(uint32_t instance_id) const;
	// nullptr when the server is not registered.
	const Registration* Find(uint32_t server_id) const;
	// True when world may send zone traffic to this server: it is not registered (idle, or booting before its
	// SetZone) or it is its zone's owner.
	bool IsRoutable(uint32_t server_id) const;
	// The server to send to instead of `server_id`: its zone's owner when `server_id` is registered but not the owner
	// and the zone has one; otherwise `server_id`.
	uint32_t RouteFrom(uint32_t server_id) const;
	// 0 when no owner claim was ever registered for the zone (and none was seeded).
	uint64_t HighestEpoch(Key key) const;
	// S5-13: the zone's epoch in hs_zone_owner, read by world once per zone in its life before the zone's first
	// registration, so a world restart never lets an older owner win because it registered first. Raises the zone's
	// highest epoch (never lowers it) and resolves the zone again (its change, if any, is returned).
	std::vector<Change> SeedHighest(Key key, uint64_t epoch);
	// The zone was seeded already in this registry's life.
	bool Seeded(Key key) const { return m_seeded.count(key) != 0; }
	// The zone's registrations, newest first.
	std::vector<Registration> ForKey(Key key) const;
	size_t Size() const { return m_regs.size(); }

private:
	// Recomputes the states of `key`'s registrations; returns the change of owner, if any.
	bool Resolve(Key key, const std::string& reason, Change& change);

	std::map<uint32_t, Registration> m_regs;    // by server id
	std::map<Key, uint64_t>          m_highest; // per zone, for the registry's life
	std::map<Key, bool>              m_seeded;  // per zone: SeedHighest ran
	std::map<Key, uint32_t>          m_owner;   // per zone with an owner
	uint64_t                         m_seq = 0;
};

// --- JSON ---

struct ZoneOwner {
	uint32_t zone_id     = 0;
	uint32_t instance_id = 0;
	uint64_t epoch       = 0;
	Role     role        = Role::Owner;
};
nlohmann::json ZoneOwnerJson(const ZoneOwner& z);
bool ParseZoneOwner(const nlohmann::json& body, ZoneOwner& out, std::string& error);

struct OwnerReply {
	bool        accepted = false; // the registration is the owner
	State       state    = State::Owner;
	uint32_t    owner    = 0;
	uint64_t    epoch    = 0;
	std::string reason;
};
nlohmann::json OwnerReplyJson(const OwnerReply& r);
bool ParseOwnerReply(const nlohmann::json& body, OwnerReply& out, std::string& error);

nlohmann::json OwnerChangedJson(const Change& c);
bool ParseOwnerChanged(const nlohmann::json& body, Change& out, std::string& error);

} // namespace hs::zone_routing
