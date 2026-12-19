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
#include "zone/zone_takeover.h"
#include "common/eqemu_logsys.h"
#include "common/hs_db_unit.h"
#include "common/hs_lease.h"
#include "common/zone_state/format.h"
#include "common/zone_state/player_records.h"
#include "zone/npc.h"
#include "zone/spawn2.h"
#include "zone/entity.h"
#include "zone/event_bus.h"
#include "zone/zone.h"
#include "zone/zone_effects.h"
#include "zone/zone_formulas.h"
#include "zone/zone_globals.h"
#include "zone/zone_leases.h"
#include "zone/zone_move.h"
#include "zone/zone_owner.h"
#include "zone/zone_state.h"
#include "zone/zonedb.h"

#include "fmt/format.h"

#include <chrono>
#include <map>

namespace hs::zone_takeover_z {

namespace {

uint64 SteadyMs()
{
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace

Outcome Run(const std::string &blob, uint64 expected_epoch, bool require_expired,
	const std::string &mode, const std::string &recent)
{
	Outcome o;
	if (!zone) {
		o.why = "no zone";
		return o;
	}
	const uint32 zone_id = zone->GetZoneID();
	const uint32 inst    = zone->GetInstanceID();
	const bool fresh = mode == "fresh";
	const bool rollback = mode == "rollback";
	uint64 wall_ms = 0;
	{
		hs::zone_state::Header h;
		std::string            error;
		if (!hs::zone_state::PeekHeader(blob, h, error)) {
			o.why = "the copy does not read: " + error;
			return o;
		}
		o.seq = h.seq;
		wall_ms = h.wall_ms;
	}

	// 1-2. the epoch, then the leases
	const uint64 t0 = SteadyMs();
	if (!ZoneOwner::TakeForTakeover(zone_id, inst, expected_epoch, require_expired, o.epoch, o.uid_era, o.why)) {
		o.why = "the epoch was not taken: " + o.why;
		return o;
	}
	std::map<uint32, uint64> lease_seqs, leases, sessions;
	std::map<uint32, uint32> saved;
	{
		const hs::lease::Holder holder = ZoneLeases::Holder();
		hs::db::OutsideUnit     outside;
		if (holder.holder_id.empty()) {
			o.notes.push_back("leases: this host has no lease holder (Hailstorm:LeaseMode off): none moved");
		}
		else {
			hs::lease::DbStore store(database);
			uint32             moved = 0;
			const auto         held  = store.TakeoverLeases(zone_id, inst, holder, moved);
			if (!held) {
				// Without this fence the old holder can still commit character writes.
				o.why = "could not transfer character leases";
				return o;
			}
			else {
				leases.insert(held->begin(), held->end());
				o.leases_moved = moved;
				o.leases_held  = static_cast<uint32>(held->size());
			}
		}
		if (!leases.empty()) {
			auto rows = database.QueryDatabase(fmt::format(
				"SELECT l.character_id,l.session_id,l.lease_token,d.last_login FROM hs_character_online l "
				"JOIN character_data d ON d.id=l.character_id AND d.account_id=l.account_id "
				"WHERE l.zone_id={} AND l.instance_id={} AND l.state=1", zone_id, inst));
			if (!rows.Success()) {
				o.why = "could not verify transferred play sessions";
				return o;
			}
			for (auto row : rows) {
				auto cid = static_cast<uint32>(std::strtoul(row[0], nullptr, 10));
				if (leases.count(cid) && leases.at(cid) == std::strtoull(row[2], nullptr, 10)) {
					sessions[cid] = std::strtoull(row[1], nullptr, 10);
					saved[cid] = row[3] ? std::strtoul(row[3], nullptr, 10) : 0;
				}
			}
		}
		auto r = database.QueryDatabase(hs::lease::HeldSaveSeqsSql(zone_id, inst));
		if (r.Success()) {
			for (auto row : r) {
				lease_seqs[static_cast<uint32>(std::strtoul(row[0], nullptr, 10))] = std::strtoull(row[1], nullptr, 10);
			}
		}
	}
	const uint64 t1 = SteadyMs();
	o.take_ms = t1 - t0;

	// 3. the load, then the new uid era
	hs::zone_state::MoveLoad ml;
	if (!fresh && !hs::zone_state::LoadForTakeover(blob, ml)) {
		o.why = "the copy was refused";
		for (const auto &l : ml.lines) {
			if (l.rfind("refused: ", 0) == 0) {
				o.why = "the copy was refused: " + l.substr(9);
				break;
			}
		}
		return o;
	}
	if (o.uid_era) {
		entity_list.SetUidEra(o.uid_era);
	}
	o.digest   = ml.digest;
	o.players  = static_cast<uint32>(ml.characters.size());
	o.fidelity = ml.fidelity;

	// 4. the held players' lease save_seqs
	if (rollback) {
		lease_seqs.clear(); // old soft fields must never override a current database save
	}
	hs::zone_state::ZoneAccess::SetHeldLeaseSeqs(lease_seqs);

	// 5. the effects above the copy and the reward credits
	std::vector<std::string> effect_notes;
	if (!fresh && !hs::effects::Restore(o.seq, !rollback, effect_notes)) {
		// Resuming without the committed effects could award the same loot twice.
		o.why = effect_notes.empty() ? "could not read zone effects" : effect_notes.back();
		return o;
	}
	o.effects = static_cast<uint32>(effect_notes.size());
	o.credits = static_cast<uint32>(hs::effects::CreditsLeft());
	for (auto &n : effect_notes) {
		o.notes.push_back("effects: " + n);
	}
	if (rollback) {
		hs::db::OutsideUnit outside;
		auto rows = database.QueryDatabase(fmt::format(
			"SELECT id, GREATEST(0,CAST(start AS SIGNED)+duration-UNIX_TIMESTAMP()) FROM respawn_times "
			"WHERE instance_id={} AND start>={}", inst, wall_ms / 1000));
		if (!rows.Success()) {
			o.why = "could not read rollback respawn times";
			return o;
		}
		std::map<uint32, uint32> times;
		for (auto row : rows) {
			times[std::strtoul(row[0], nullptr, 10)] = std::strtoul(row[1], nullptr, 10);
		}
		LinkedListIterator<Spawn2 *> it(zone->spawn2_list);
		for (it.Reset(); it.MoreElements(); it.Advance()) {
			auto *point = it.GetData();
			auto found = times.find(point->GetID());
			if (found == times.end()) {
				continue;
			}
			if (auto* npc = point->GetNPC()) {
				npc->Depop(false);
				point->SetNPCPointerNull();
			}
			point->SetTimer(std::max<uint32>(1, found->second * 1000));
		}
	}
	std::vector<std::pair<uint32, std::string>> slots;
	if (fresh || rollback) {
		hs::zone_state::Blob file;
		hs::zone_state::PlayerState players;
		std::string error;
		if (hs::zone_state::ParseBlob(recent, file, error) &&
		    hs::zone_state::ReadPlayers(file, players, o.notes, error)) {
			for (const auto& [uid, slot] : players.sessions) {
				slots.emplace_back(slot.character_id, slot.blob);
			}
		}
	} else {
		slots = hs::zone_state::ZoneAccess::HeldSessionBlobs();
	}
	o.load_ms = SteadyMs() - t1;

	// 6. the owner, and zone.resumed
	hs::zone_move_z::TakenOver(o.epoch, ml.characters, leases, sessions, saved, slots, fresh);
	hs::RaiseHook(hs::HOOK_ZONE_RESUMED, nullptr, nullptr, o.players, "takeover");
	o.ok = true;
	LogInfo("ZoneTakeover: [{}] loaded from the copy at seq [{}] (digest [{:016x}]): epoch [{}], uid era [{}], [{}] "
		"player(s) held, [{}] lease(s) moved of [{}], [{}] effect note(s), [{}] credit(s); take [{}] ms, load [{}] ms{}",
		zone->GetShortName(), o.seq, o.digest, o.epoch, o.uid_era, o.players, o.leases_moved, o.leases_held,
		o.effects, o.credits, o.take_ms, o.load_ms,
		o.fidelity.empty() ? std::string() : fmt::format(", sections that differ after the load: {}", o.fidelity));
	for (const auto &n : o.notes) {
		LogInfo("ZoneTakeover: {}", n);
	}
	return o;
}

} // namespace hs::zone_takeover_z
