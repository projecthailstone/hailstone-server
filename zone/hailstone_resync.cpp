#include "zone/hailstone_resync.h"

#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/client_version.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/groups.h"
#include "zone/hailstone_resume_metrics.h"
#include "zone/raids.h"
#include "zone/task_manager.h"
#include "zone/zone.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <vector>

#include "zone/zone_globals.h"

// Same-session resync (docs/server/client-resume.md 10.1, slice C5-2). Every packet inside the bracket is one the
// client already decodes, sent the way a zone-in sends it, except that nothing goes through the AddPacket backlog:
// the client is CLIENT_CONNECTED and every record reaches the stream before `end` (a record after `end` would be
// swept as a ghost and pop back).

namespace {

namespace hr = hs::resume;

uint64 NowMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

void SendResume(Client* c, const std::vector<uint8>& bytes)
{
	if (bytes.empty()) {
		return;
	}
	auto app = new EQApplicationPacket(OP_HailstoneResume, static_cast<uint32>(bytes.size()));
	memcpy(app->pBuffer, bytes.data(), bytes.size());
	c->FastQueuePacket(&app);
}

// The spawns a zone-in would send this client (zone/entity.cpp SendZoneSpawnsBulk and SendZoneCorpsesBulk), without
// its own, nearest first. `mobs[s.index]` is each one's Mob.
std::vector<hr::ResyncSpawn> CollectSpawns(Client* c, std::vector<Mob*>& mobs)
{
	std::vector<hr::ResyncSpawn> out;
	const glm::vec4&             at = c->GetPosition();
	for (const auto& [id, m] : entity_list.GetMobList()) {
		if (!m || m->GetID() == 0 || m == c || !m->Spawned() || !m->ShouldISpawnFor(c)) {
			continue;
		}
		const float d2 = DistanceSquared(at, m->GetPosition());
		const bool  illusion =
			m->IsClient() && (m->GetRace() == Race::MinorIllusion || m->GetRace() == Race::Tree);
		out.push_back({m->GetID(), d2, hr::ResyncSendsAlone(d2, illusion), static_cast<uint32>(mobs.size())});
		mobs.push_back(m);
	}
	for (const auto& [id, corpse] : entity_list.GetCorpseList()) {
		if (!corpse || corpse->GetID() == 0 || !corpse->InZone()) {
			continue;
		}
		// Corpses go in the bulk packet whatever their distance, as SendZoneCorpsesBulk sends them.
		out.push_back({corpse->GetID(), DistanceSquared(at, corpse->GetPosition()), false, static_cast<uint32>(mobs.size())});
		mobs.push_back(corpse);
	}
	hr::OrderResyncSpawns(out, c->GetID());
	return out;
}

// OP_ExpUpdate as a zone-in sends it (Client::SendZoneInPackets).
void SendExpUpdate(Client* c, uint32 exp)
{
	const uint32 next = c->GetEXPForLevel(c->GetLevel() + 1);
	const uint32 base = c->GetEXPForLevel(c->GetLevel());
	if (next == base || next == 0xFFFFFFFF || base == 0xFFFFFFFF) {
		return;
	}
	auto  app = new EQApplicationPacket(OP_ExpUpdate, sizeof(ExpUpdate_Struct));
	auto* eu  = reinterpret_cast<ExpUpdate_Struct*>(app->pBuffer);
	eu->exp   = static_cast<uint32>(330.0f * (static_cast<float>(exp) - base) / (static_cast<float>(next) - base));
	c->FastQueuePacket(&app);
}

} // namespace

Client::ResyncResult Client::SendResync(uint32 reason, uint32 scope, bool verbose, bool own_spawn)
{
	ResyncResult r;
	r.scope   = scope;
	r.refusal = hr::CheckResync(
		HasHailstoneCap(HAILSTONE_CAP_RESUME), client_state == CLIENT_CONNECTED, eqs != nullptr && !IsPlaceholder(), scope
	);
	if (r.refusal != hr::ResyncRefusal::None) {
		// A caller that reaches here with a placeholder or an unconnected client has a bug: the design asserts it
		// (10.1, "Precondition"). Refused and logged instead, so a live zone keeps running.
		const bool bug = r.refusal == hr::ResyncRefusal::NotConnected || r.refusal == hr::ResyncRefusal::NoStream;
		if (bug) {
			LogError(
				"Resync for [{}] ({}) refused: {}",
				GetCleanName(), hr::ResyncReasonName(reason), hr::ResyncRefusalName(r.refusal)
			);
		}
		else {
			LogInfo(
				"Resync for [{}] ({}) not sent: {}",
				GetCleanName(), hr::ResyncReasonName(reason), hr::ResyncRefusalName(r.refusal)
			);
		}
		return r;
	}

	const auto started = std::chrono::steady_clock::now();
	// An idle client (Character:EnableAutoAFK) is sent no NPC movement (MobMovementManager skips it) and no
	// OP_ClientUpdate (QueuePacket filters it), so the bracket's walk of the NPCs would send nothing: a client that
	// is resynced while idle (#resync, an ask of reason 3 or an unknown one, slice C5-7) would see every NPC frozen
	// where its record put it. The filter is lifted for the bracket only; the client stays idle afterwards (it leaves
	// idle when it moves, the stock idle exit). An ask that says the player is back (reasons 1 and 2) ends idle before
	// the bracket instead (Client::AskResync), so nothing is lifted then.
	struct IdleLift {
		bool& idle;
		bool  was;
		explicit IdleLift(bool& i) : idle(i), was(i) { idle = false; }
		~IdleLift() { idle = was; }
	} idle_lift(m_is_idle);
	if (idle_lift.was) {
		LogInfo("Resync for [{}] ({}): idle, the idle filter is lifted for the bracket", GetCleanName(), hr::ResyncReasonName(reason));
	}
	m_resync_seq = hr::NextResyncId(m_resync_seq); // the id an attach's `accepted` names (C5-4b)
	// C5-8: the bracket's bytes, begin to end, as Client::QueuePacket and FastQueuePacket hand them to the stream
	struct ByteCount {
		bool& on;
		explicit ByteCount(bool& o) : on(o) { on = true; }
		~ByteCount() { on = false; }
	} byte_count(m_resync_counting);
	m_resync_bytes = 0;
	hr::ResyncBracket bracket(m_resync_seq, scope, reason);

	std::vector<Mob*>             mobs;
	std::vector<hr::ResyncSpawn>  spawns;
	if (scope & HAILSTONE_RESYNC_SCOPE_SPAWNS) {
		spawns = CollectSpawns(this, mobs);
	}
	own_spawn = own_spawn && (scope & HAILSTONE_RESYNC_SCOPE_SPAWNS);
	SendResume(this, bracket.Begin(static_cast<uint32>(spawns.size() + (own_spawn ? 1 : 0))));
	// CR6 case D: the own spawn first (a fresh zone or a placed player: the client respawns itself from it)
	if (own_spawn) {
		auto app = new EQApplicationPacket;
		CreateSpawnPacket(app, this);
		FastQueuePacket(&app);
		bracket.Record(GetID());
		++r.alone;
		r.own_spawn = true;
	}

	// 0: spawn records nearest first, then the appearance helpers of CompleteConnect.
	if (scope & HAILSTONE_RESYNC_SCOPE_SPAWNS) {
		BulkZoneSpawnPacket bulk(this, 100);
		for (const auto& s : spawns) {
			Mob* m = mobs[s.index];
			if (s.alone) {
				bulk.SendBuffer(); // keeps the nearest-first order
				auto app = new EQApplicationPacket;
				m->CreateSpawnPacket(app, this);
				FastQueuePacket(&app);
				++r.alone;
			}
			else {
				NewSpawn_Struct ns;
				memset(&ns, 0, sizeof(ns));
				m->FillSpawnStruct(&ns, this);
				bulk.AddSpawn(&ns);
			}
			bracket.Record(s.id);
			if (verbose) {
				LogInfo(
					"Resync [{}] for [{}] record [{}] [{}] at [{:.1f}, {:.1f}, {:.1f}] distance [{:.0f}]{}",
					bracket.Id(), GetCleanName(), s.id, m->GetName(), m->GetX(), m->GetY(), m->GetZ(),
					std::sqrt(s.distance_sq), s.alone ? " alone" : ""
				);
			}
		}
		bulk.SendBuffer();
		// Worn armor after the records (a zone-in sends it beside each record, before the bulk packet goes out).
		for (const auto& s : spawns) {
			if (!mobs[s.index]->IsCorpse()) {
				mobs[s.index]->SendArmorAppearance(this);
			}
		}
		entity_list.SendZonePVPUpdates(this);
		entity_list.SendZoneAppearance(this);
		entity_list.SendNimbusEffects(this);
		entity_list.SendUntargetable(this);
		entity_list.SendAppearanceEffects(this);
		entity_list.SendIllusionWearChange(this);
		// The NPCs' movement, as the stock idle exit sends it: a spawn record places an NPC but does not walk it.
		CheckSendBulkNpcPositions(true);
	}
	// 1: doors.
	if (scope & HAILSTONE_RESYNC_SCOPE_DOORS) {
		auto app = new EQApplicationPacket;
		if (entity_list.MakeDoorSpawnPacket(app, this)) {
			QueuePacket(app);
		}
		safe_delete(app);
	}
	// 2: ground objects.
	if (scope & HAILSTONE_RESYNC_SCOPE_OBJECTS) {
		entity_list.SendZoneObjects(this);
	}
	// 3: own vitals and buffs.
	if (scope & HAILSTONE_RESYNC_SCOPE_VITALS) {
		SendHPUpdate();
		SendManaUpdate();
		SendEnduranceUpdate();
		SendExpUpdate(this, m_pp.exp);
		ClientPatch::SendFullBuffRefresh(this);
	}
	// 4: inventory and money, as a zone-in sends them (the cursor's first item is in the bulk packet). Send-only:
	// not BulkSendInventoryItems, whose zone-in clean-up moves trade-slot items into the bags and saves them
	// (a trade or hand-in in progress would lose its items), removes no-rent items and moves lore duplicates.
	// The cursor's other items go as limbo packets as at zone-in; Hailstone's OP_CharInventory replaces the whole
	// inventory and drops a limbo packet for an occupied cursor, so nothing is doubled.
	if (scope & HAILSTONE_RESYNC_SCOPE_INVENTORY) {
		if (m_pp.gm) {
			m_inv.SetGMInventory(true);
		}
		SendCharInventoryPacket();
		for (auto it = m_inv.cursor_cbegin(); it != m_inv.cursor_cend(); ++it) {
			if (it == m_inv.cursor_cbegin()) {
				continue;
			}
			SendItemPacket(EQ::invslot::slotCursor, *it, ItemPacketLimbo);
		}
		m_inv.SetGMInventory(static_cast<bool>(m_pp.gm));
		SendMoneyUpdate();
	}
	// 5: time and weather.
	if (scope & HAILSTONE_RESYNC_SCOPE_TIME) {
		auto  app = new EQApplicationPacket(OP_TimeOfDay, sizeof(TimeOfDay_Struct));
		auto* tod = reinterpret_cast<TimeOfDay_Struct*>(app->pBuffer);
		zone->zone_time.GetCurrentEQTimeOfDay(time(nullptr), tod);
		FastQueuePacket(&app);
		zone->weatherSend(this);
	}
	// 6: the extended target window: emptied, then every slot again.
	if ((scope & HAILSTONE_RESYNC_SCOPE_XTARGET) && XTargettingAvailable()) {
		auto app = new EQApplicationPacket(OP_XTargetResponse, 8);
		app->WriteUInt32(GetMaxXTargets());
		app->WriteUInt32(0);
		FastQueuePacket(&app);
		for (int i = 0; i < GetMaxXTargets(); ++i) {
			XTargets[i].dirty = true;
		}
		SendXTargetUpdates();
	}
	// 7: group and raid: the packets of CompleteConnect that go to this client only (nothing is broadcast).
	if (scope & HAILSTONE_RESYNC_SCOPE_GROUP) {
		if (Raid* raid = GetRaid()) {
			raid->SendRaidCreate(this);
			raid->SendRaidAdd(GetName(), this);
			raid->SendBulkRaid(this);
			raid->SendGroupUpdate(this);
			raid->SendRaidMOTD(this);
			raid->SendMakeLeaderPacketTo(raid->leadername, this);
			const uint32 group_id = raid->GetGroup(GetName());
			if (group_id < MAX_RAID_GROUPS) {
				raid->SendGroupLeadershipAA(this, group_id);
			}
			if (raid->IsLocked()) {
				raid->SendRaidLockTo(this);
			}
			raid->SendHPManaEndPacketsTo(this);
			raid->SendAssistTarget(this);
			raid->SendMarkTargets(this);
		}
		else if (Group* group = GetGroup()) {
			// Only the vitals (CompleteConnect :797). Not Group::SendUpdate: it builds a full window from the in-zone
			// members only and would drop members and a leader in other zones from the client's group window.
			group->SendHPManaEndPacketsTo(this);
		}
	}
	// 8: the task journal.
	if ((scope & HAILSTONE_RESYNC_SCOPE_TASKS) && RuleB(TaskSystem, EnableTaskSystem) && GetTaskState()) {
		TaskManager::Instance()->SendActiveTasksToClient(this);
	}
	// 9: the pet window: the pet's buffs and the command buttons as the pet is now.
	if (scope & HAILSTONE_RESYNC_SCOPE_PET) {
		if (Mob* pet = GetPet()) {
			ClientPatch::SendFullBuffRefresh(pet);
			const auto on = [](bool b) { return b ? PetButtonState::On : PetButtonState::Off; };
			const uint8 order = pet->GetPetOrder();
			SetPetCommandState(PetButton::Sit, on(order == PetOrder::Sit));
			SetPetCommandState(PetButton::Follow, on(order == PetOrder::Follow));
			SetPetCommandState(PetButton::Guard, on(order == PetOrder::Guard));
			SetPetCommandState(PetButton::Stop, on(pet->IsPetStop()));
			SetPetCommandState(PetButton::Regroup, on(pet->IsPetRegroup()));
			SetPetCommandState(PetButton::Hold, on(pet->IsHeld()));
			SetPetCommandState(PetButton::GreaterHold, on(pet->IsGHeld()));
			SetPetCommandState(PetButton::Focus, on(pet->IsFocused()));
			SetPetCommandState(PetButton::SpellHold, on(pet->IsNoCast()));
			if (pet->IsNPC()) {
				SetPetCommandState(PetButton::Taunt, on(pet->CastToNPC()->IsTaunting()));
			}
		}
	}

	SendResume(this, bracket.End(GetID()));
	r.resync_id = bracket.Id();
	r.spawns    = bracket.SpawnsSent();
	r.id_hash   = bracket.IdHash();
	r.bytes     = m_resync_bytes;
	HsResumeMetrics::Get().CountResync(reason, r.spawns, r.bytes);
	const auto ms =
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
	LogInfo(
		"Resync [{}] for [{}]: reason [{}] ({}), scope [{:#x}] ({}), [{}] spawn records ([{}] alone), id hash [{}], "
		"[{}] bytes, [{}] ms",
		r.resync_id, GetCleanName(), reason, hr::ResyncReasonName(reason), scope, hr::ResyncScopeText(scope), r.spawns,
		r.alone, r.id_hash, r.bytes, ms
	);
	return r;
}

Client::ResyncAsk Client::AskResync(uint32 ask_reason, ResyncResult* result, uint32* wait_left_s)
{
	if (!HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
		LogInfo("Resync request from [{}] (reason [{}]) dropped: no resume capability (bit 3)", GetCleanName(), ask_reason);
		return ResyncAsk::NoCapability;
	}
	const uint64 now      = NowMs();
	const uint32 interval = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeRequestMinIntervalS)));
	if (!m_resync_requests.Allow(now, interval)) {
		const uint32 left = m_resync_requests.WaitLeftSeconds(now, interval);
		if (wait_left_s) {
			*wait_left_s = left;
		}
		// Logged at the first drop after each allowed one: a client that floods writes one line a window.
		if (m_resync_requests.DroppedSinceAllowed() == 1) {
			LogInfo(
				"Resync request from [{}] (reason [{}] {}) dropped: one per [{}] s, the next in [{}] s",
				GetCleanName(), ask_reason, hr::ResyncAskReasonName(ask_reason), interval, left
			);
		}
		return ResyncAsk::RateLimited;
	}
	// Every reason is answered with the same bracket, an unknown one too (client-resume.md C5-7 notes). A reason that
	// says the player is back (1 window back from minimized, 2 frame stalled) also ends auto-idle as the stock idle
	// exit does: NPC movement flows to the client again after the bracket, and its first step sends no second resync
	// (the idle exit fires only for an idle client). ResetAFKTimer restarts the idle clock and, as any player action
	// does, ends auto AFK at the next position update. Reason 3 and unknown reasons leave idle alone.
	const char* idle_note = "";
	if (m_is_idle) {
		if (hr::AskEndsIdle(ask_reason)) {
			m_is_idle = false;
			Message(Chat::Yellow, "You are no longer idle.");
			ResetAFKTimer();
			idle_note = " (idle: ended, the player is back)";
		}
		else {
			idle_note = " (idle: stays idle until it moves)";
		}
	}
	LogInfo(
		"Resync request from [{}] (reason [{}] {}) allowed{}", GetCleanName(), ask_reason,
		hr::ResyncAskReasonName(ask_reason), idle_note
	);
	const auto r = SendResync(HAILSTONE_RESYNC_REASON_CLIENT, hr::ResyncScopeFor(HAILSTONE_RESYNC_REASON_CLIENT));
	if (result) {
		*result = r;
	}
	return r.Sent() ? ResyncAsk::Sent : ResyncAsk::Refused;
}

namespace HsResync {

void HandleRequest(Client* client, const EQApplicationPacket* app)
{
	if (!client || !app) {
		return;
	}
	// Resume was never offered to this client: not ours to answer (a stock client never sends 0x1445).
	if (!client->HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
		LogDebug("[{}] sent OP_HailstoneResumeRequest without resume (bit 3); dropped", client->GetCleanName());
		return;
	}
	switch (hr::ClassifyRequest(app->pBuffer, app->size)) {
		case hr::RequestClass::NotOurs:
			LogDebug("[{}] sent an OP_HailstoneResumeRequest of [{}] bytes that is not one; dropped", client->GetCleanName(), app->size);
			return;
		case hr::RequestClass::Unknown: {
			HailstoneResumeRefused f{};
			f.reason = HAILSTONE_RESUME_REFUSED_UNKNOWN_FORMAT;
			SendResume(client, hr::EncodeRefused(f, std::nullopt));
			HsResumeMetrics::Get().CountRefused(f.reason);
			LogInfo("[{}] sent a resume request of an unknown format or kind; refused (reason 8)", client->GetCleanName());
			return;
		}
		case hr::RequestClass::Hello:
			LogInfo("[{}] sent a resume hello on its live zone stream; dropped (a hello opens a new session)", client->GetCleanName());
			return;
		case hr::RequestClass::Fence:
			LogInfo("[{}] sent a resume fence with no move under way; dropped", client->GetCleanName());
			return;
		case hr::RequestClass::ResyncRequest: {
			const auto req = hr::DecodeResyncRequest(app->pBuffer, app->size);
			client->AskResync(req ? req->reason : 0);
			return;
		}
	}
}

const char* AfkReturnFromName(AfkReturnFrom from)
{
	switch (from) {
		case AfkReturnFrom::IdleExit: return "idle exit";
		case AfkReturnFrom::InterestFilter: return "interest filter";
	}
	return "unknown";
}

bool AfkReturn(Client* client, AfkReturnFrom from)
{
	if (!client || !client->HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
		return false;
	}
	const auto r = client->SendResync(HAILSTONE_RESYNC_REASON_AFK, hr::ResyncScopeFor(HAILSTONE_RESYNC_REASON_AFK));
	if (r.Sent()) {
		LogInfo("AFK return for [{}] ({}): resync [{}] sent", client->GetCleanName(), AfkReturnFromName(from), r.resync_id);
	}
	return r.Sent();
}

bool IdleExit(Client* client)
{
	return AfkReturn(client, AfkReturnFrom::IdleExit);
}

} // namespace HsResync
