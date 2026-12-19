#include "zone/zone_fence.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_db_unit.h"
#include "common/hs_fence_book.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/zone.h"
#include "zone/zone_leases.h"
#include "zone/zone_owner.h"

#include <algorithm>
#include <chrono>


namespace ZoneFence {

namespace {

// The book (common/hs_fence_book.{h,cpp}, unit-tested) with this zone's hooks: the rule, the lease worker's holder,
// the entity list, the clock.
class ZoneFenceImpl final : public hs::db::FenceBook {
public:
	bool On() override { return RuleI(Hailstorm, UnitMode) >= 2; }

	HolderInfo Holder() override
	{
		const auto h = ZoneLeases::Holder();
		return HolderInfo{h.holder_id, h.epoch};
	}

	bool LoadedWithoutLease(uint32 character_id) override
	{
		for (const auto& [id, c] : entity_list.GetClientList()) {
			if (c && c->CharacterID() == character_id && !c->LeaseRetired() && !c->LeasePending()) {
				return true;
			}
		}
		return false;
	}

	uint64 NowMs() override
	{
		return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count());
	}

	uint32 HolderDeadS() override { return ZoneLeases::Settings().holder_dead_s; }

	bool PoisonOn() override { return RuleI(Hailstorm, UnitMode) >= 3; }

	// S5-13 (zone-state.md 9.2): a unit that wrote a zone-owned table commits only while this zone holds its epoch
	bool CheckZone(hs::db::FenceConnection& conn, uint32 zone_id, uint32 instance_id, std::string& why) override
	{
		return ZoneOwner::CheckZone(conn, zone_id, instance_id, why);
	}

	// After the rollback (the unit's connection is still locked: no statement here). The kick is Client::Process's
	// (KickPoisoned, next tick); the audit row goes to the lease worker.
	void Poisoned(const hs::db::UnitOutcome& o) override
	{
		std::string ids;
		for (auto id : o.poisoned) {
			ids += (ids.empty() ? "" : ",") + std::to_string(id);
		}
		hs::audit::Entry e;
		e.source      = "system";
		e.admin_name  = zone ? fmt::format("zone {} {}", zone->GetShortName(), zone->GetInstanceID()) : "zone";
		e.action      = "unit.poison";
		e.result      = "failed";
		e.target_type = "character";
		e.target_key  = ids;
		e.before      = hs::db::PoisonAuditJson(o);
		e.message     = fmt::format("Unit [{}] failed ({}) and was rolled back; characters [{}] poisoned and kicked "
		                            "(world-ha.md 6.5)", o.label, o.reason, ids);
		if (!ZoneLeases::PostAudit(e)) {
			LogError("[units] No lease worker for the poison audit row (Hailstorm:LeaseMode 0?); the row: {} {}",
			         e.message, *e.before);
		}
	}

	// After the rollback (no statement here either: flags only). The player corpses here of the poisoned characters
	// and of the corpse owners the unit wrote, and those a poisoned client is looting, no longer match their rows: a
	// failed death leaves the new corpse holding the items its rollback left in the inventory (Corpse::MarkStale).
	void StaleCorpses(const hs::db::UnitOutcome& o) override
	{
		auto in = [](const std::vector<uint32>& v, uint32 id) { return std::find(v.begin(), v.end(), id) != v.end(); };
		const std::string why = fmt::format("unit [{}]: {}", o.label, o.reason);
		for (const auto& [id, c] : entity_list.GetCorpseList()) {
			if (!c || !c->IsPlayerCorpse()) {
				continue;
			}
			bool stale = in(o.poisoned, c->GetCharID()) || in(o.corpse_owners, c->GetCharID());
			if (!stale && c->IsBeingLooted()) {
				Client* looter = entity_list.GetClientByID(static_cast<uint16>(c->GetBeingLootedByEntityID()));
				stale          = looter && in(o.poisoned, looter->CharacterID());
			}
			if (stale) {
				c->MarkStale(why);
			}
		}
	}
};

// class Z: per zone (thread_local), like the zone's other lease state (zone/zone_leases.cpp)
thread_local ZoneFenceImpl g_fence;

} // namespace

void Install() { hs::db::SetFence(&g_fence); }

bool On() { return g_fence.On(); }

void Held(uint32 character_id, uint64 token) { g_fence.Hold(character_id, token); }

void Drop(uint32 character_id, uint64 token, bool own_release) { g_fence.Drop(character_id, token, own_release); }

Seqs Get(uint32 character_id)
{
	const auto s = g_fence.Get(character_id);
	return Seqs{s.unit_seq, s.save_seq, s.known};
}

uint64 HeldToken(uint32 character_id) { return g_fence.HeldToken(character_id); }

bool PoisonOn() { return g_fence.PoisonOn(); }

void RefuseRetired(Client* client)
{
	if (client && client->LeaseRetired() && PoisonOn()) {
		hs::db::RefuseInUnit(client->CharacterID());
	}
}

bool KickPoisoned(Client* client)
{
	if (!client || client->LeaseRetired() || !hs::db::PoisonedHere(client->CharacterID())) {
		return false;
	}
	client->Message(Chat::Red, hs::db::kPoisonKickMessage);
	client->Kick("its last action could not be saved (a failed unit poisoned it, world-ha.md 6.5)");
	return true;
}

bool RefuseBusy(Client* client, const char* what)
{
	if (!client || !RuleB(Hailstorm, BusyRefusal) || !ZoneLeases::DbUnhealthy()) {
		return false;
	}
	client->Message(Chat::Red, "The server is busy, try again in a moment.");
	LogInfo("[units] Refused [{}] for [{}]: the DB is not answering (busy, Hailstorm:BusyRefusal)", what,
	        client->GetCleanName());
	return true;
}

} // namespace ZoneFence
