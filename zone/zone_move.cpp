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
#include "zone/zone_move.h"

#include "common/eq_constants.h"
#include "common/eq_packet_structs.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume_move.h"
#include "common/hailstone/resume_offer.h"
#include "common/hs_cluster.h"
#include "common/hs_zone_routing.h"
#include "common/net/packet.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/bot.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/hs_units.h"
#include "zone/npc.h"
#include "zone/worldserver.h"
#include "zone/zone_config.h"
#include "zone/zone.h"
#include "zone/zone_globals.h"
#include "zone/zone_leases.h"
#include "zone/zone_owner.h"
#include "zone/zone_state.h"
#include "zone/zone_thread_runner.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cstring>
#include <deque>
#include <map>
#include <set>

namespace hs::zone_move_z {

namespace zm = hs::zone_move;
namespace rm = hs::resume::move;

namespace {

constexpr uint64 kClaimAnswerWaitMs = 5000;  // world did not answer the held claim: end the forward anyway
constexpr uint64 kZoneChangeWaitMs  = 20000; // a player that never answers the decoy zone change is dropped
constexpr uint64 kLogoutWaitMs      = 3000;  // after the zone change answer, the client's logout

uint64 NowMs()
{
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64 ResumeWaitMs()
{
	return static_cast<uint64>(std::max(1, RuleI(ZoneState, ResumeWaitSeconds))) * 1000;
}

uint64 MessageHash(uint16 opcode, std::string_view bytes)
{
	uint64 h = 1469598103934665603ull ^ opcode;
	for (char c : bytes) {
		h ^= static_cast<uint8>(c);
		h *= 1099511628211ull;
	}
	return h;
}

struct MoveOut {
	uint16 entity_id   = 0;
	uint64 decoy_ms    = 0;
	uint64 answered_ms = 0; // the zone change answered
	bool   gone        = false;
	// C5-5: a seamless move (`move` sent): its input forwarded to the target as session chunks up to its fence
	bool            seamless   = false;
	rm::FenceWait   fence;
	rm::QueuedInput input;
	uint32          seq        = 0;
	bool            fence_done = false; // the last chunk went
	uint64          fence_done_ms = 0;
	size_t          forwarded  = 0;     // packets forwarded
	bool            let_go     = false; // the old session was let go
};

// C5-5, target: a player the final carried whose client gets `move` (its session blob's move slot)
struct MoveArrival {
	bool fresh = false;
	bool requested = false;
	uint32 saved = 0;
	rm::MoveSlot             slot;
	uint64                   session    = 0;
	rm::ArrivalGate          gate;
	std::deque<rm::InputPacket> pending; // forwarded input not run yet (the placeholder is still building)
	bool                     started    = false; // HsBuildMovePlaceholder ran
	bool                     failed     = false; // no placeholder (logged)
	bool                     cancelled  = false; // the source sent the loading screen after all
	uint64                   commit_ms  = 0;
	uint64                   built_ms   = 0;
	uint64                   until_ms   = 0;     // forgotten then (attached or not)
	size_t                   ran        = 0;     // forwarded packets run
	size_t                   late       = 0;     // chunks after the attach, or out of order (dropped)
	size_t                   unknown    = 0;     // forwarded packets of opcodes this build does not know (dropped)
	std::string              why;
};

struct ParkedMessage {
	uint16      opcode = 0;
	std::string bytes;
	uint32      character_id = 0;
	std::string name; // lower case
	uint64      until_ms = 0;
};

struct GatedMessage {
	uint16      opcode = 0;
	std::string bytes;
};

struct ZoneMove {
	ChannelPtr ch;
	bool       boot_shadow = false;
	bool       shadow      = false; // a shadow until its commit
	// source
	bool                    final_taking  = false;
	uint64                  paused_at     = 0; // step 0's boundary: the pause (and the freeze budget) began
	bool                    moving_out    = false;
	uint64                  held_epoch    = 0;
	std::map<uint32, MoveOut> out;      // by character id
	bool                    players_gone  = false;
	uint32                  held_request  = 0;
	uint64                  claim_ms      = 0;
	bool                    forward_ended = false;
	uint64                  forwarded     = 0;
	uint64                  dropped_after = 0; // what world sent the held source after end_forward
	// target
	bool                       gate     = false;
	uint64                     gate_ms  = 0;
	std::deque<GatedMessage>   gated;
	std::multiset<uint64>      forwarded_hashes;
	uint64                     duplicates = 0;
	uint32                     owner_request = 0;
	bool                       owner_answered = false;
	bool                       loading = false;
	zm::ParkedRefs             parked;
	std::set<uint32>           carried_ids;
	std::map<uint32, uint64>   awaiting; // carried characters not arrived yet (after the commit): id -> give up at
	std::map<std::string, uint32> carried_names; // lower case name -> character id
	std::vector<ParkedMessage> parked_messages;
	uint64                     delivered = 0;
	uint64                     expired   = 0;
	std::vector<std::string>   last;
	// C5-5
	std::map<uint32, rm::MoveSlot>  slots;     // source: the move slot of each player in the final (by character id)
	std::map<uint32, MoveArrival>   arrivals;  // target: the seamless arrivals (by character id)
	uint64                          seamless_attached = 0;
	uint64                          seamless_failed   = 0;
};

thread_local ZoneMove g;

void Post(std::function<void()> fn)
{
	if (g.ch && g.ch->to_host) {
		g.ch->to_host(std::move(fn));
	}
}

bool SendControl(const nlohmann::json &body)
{
	if (!g.ch || !g.ch->send) {
		return false;
	}
	g.ch->send(zm::ControlFrame(g.ch->move_id, body));
	return true;
}

bool SendState(std::string blob)
{
	if (!g.ch || !g.ch->send) {
		return false;
	}
	g.ch->send(zm::EncodeFrame(zm::Frame{zm::FrameKind::State, g.ch->move_id, std::move(blob)}));
	return true;
}

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

Mob *MobByUid(uint64 uid)
{
	if (uid == 0) {
		return nullptr;
	}
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (m && m->GetUid() == uid) {
			return m;
		}
	}
	return nullptr;
}

void ForwardHeld()
{
	for (auto &m : worldserver.TakePaused()) {
		if (g.forward_ended) {
			++g.dropped_after; // the new owner has world's own copy (routing moved; broadcasts reach it directly)
			continue;
		}
		std::string bytes(m.data.begin(), m.data.end());
		if (g.ch && g.ch->send) {
			g.ch->send(zm::EncodeFrame(zm::Frame{zm::FrameKind::Forward, g.ch->move_id,
				zm::EncodeForward(m.opcode, bytes)}));
		}
		++g.forwarded;
	}
}

void EndTheForward(const char *why)
{
	if (g.forward_ended) {
		return;
	}
	ForwardHeld();
	g.forward_ended = true;
	SendControl({{"op", zm::op::kEndForward}, {"forwarded", g.forwarded}});
	LogInfo("ZoneMove: the held source forwarded [{}] world message(s) and sent end_forward ({})", g.forwarded, why);
	const uint64 n = g.forwarded;
	if (g.ch && g.ch->forward_done) {
		auto fn = g.ch->forward_done;
		Post([fn, n] { fn(n); });
	}
}

// zone-state.md 7.3 with 7.6: a world message aimed at a carried character who has not arrived yet (a tell, a
// cross-zone signal by character) is kept until it arrives, whichever way it came: forwarded by the source, held by
// the gate, or sent here directly after the gate opened. True when kept.
bool ParkIfAimed(uint16 opcode, const std::string &message)
{
	if (g.awaiting.empty() && g.carried_ids.empty()) {
		return false;
	}
	const zm::ForwardAim aim = zm::AimOf(opcode, message);
	if (aim.empty()) {
		return false;
	}
	uint32 cid = aim.character_id;
	if (!cid) {
		auto it = g.carried_names.find(Lower(aim.name));
		cid     = it == g.carried_names.end() ? 0 : it->second;
	}
	if (!cid || !g.awaiting.count(cid)) {
		return false;
	}
	if (Client *c = entity_list.GetClientByCharID(cid); c && c->InZone()) {
		return false; // here (its arrival ran): handled now
	}
	ParkedMessage m;
	m.opcode       = opcode;
	m.bytes        = message;
	m.character_id = cid;
	m.name         = Lower(aim.name);
	m.until_ms     = NowMs() + ResumeWaitMs();
	g.parked_messages.push_back(std::move(m));
	LogInfo("ZoneMove: world message [{:#06x}] for character [{}] kept until it arrives", opcode, cid);
	return true;
}

void DeliverParkedMessagesFor(Client *c)
{
	if (g.parked_messages.empty()) {
		return;
	}
	const std::string name = Lower(c->GetCleanName());
	std::vector<ParkedMessage> now;
	auto it = std::stable_partition(g.parked_messages.begin(), g.parked_messages.end(), [&](const ParkedMessage &m) {
		return !((m.character_id && m.character_id == c->CharacterID()) || (!m.name.empty() && m.name == name));
	});
	now.assign(std::make_move_iterator(it), std::make_move_iterator(g.parked_messages.end()));
	g.parked_messages.erase(it, g.parked_messages.end());
	for (auto &m : now) {
		++g.delivered;
		LogInfo("ZoneMove: world message [{:#06x}] kept for [{}] handled at its arrival", m.opcode, c->GetCleanName());
		worldserver.HandleForwarded(m.opcode, m.bytes);
	}
}

void ApplyParked(const std::vector<zm::Parked> &items, Mob *who, std::vector<std::string> &notes)
{
	for (const auto &p : items) {
		Mob *m = MobByUid(p.npc_uid);
		if (!m || !m->IsNPC()) {
			notes.push_back(fmt::format("{} of uid {}: its NPC is gone", zm::ParkKindName(p.kind), p.npc_uid));
			continue;
		}
		NPC *n = m->CastToNPC();
		switch (p.kind) {
			case zm::ParkKind::Hate:
				n->AddToHateList(who, p.hate, p.damage, false, p.frenzy);
				break;
			case zm::ParkKind::Target:
				if (!n->GetTarget()) {
					n->SetTarget(who);
				}
				break;
			case zm::ParkKind::Feign:
				n->AddFeignMemory(who);
				break;
			case zm::ParkKind::Caster:
				break;
		}
		notes.push_back(fmt::format("{} on NPC {} is {}'s again", zm::ParkKindName(p.kind), n->GetCleanName(),
			who->GetCleanName()));
	}
}

bool SendSession(const rm::SessionChunk &chunk)
{
	if (!g.ch || !g.ch->send) {
		return false;
	}
	g.ch->send(zm::EncodeFrame(zm::Frame{zm::FrameKind::Session, g.ch->move_id, rm::EncodeSessionChunk(chunk)}));
	return true;
}

// The target host's resume endpoint for this client (client-resume.md 8 step 6): the address it gave hs-control (or
// this host's own when hs-control gave none: the hosts of one machine), its resume port
std::vector<hs::resume::Target> MoveTargets(Client *c)
{
	std::vector<hs::resume::Target> out;
	if (!g.ch || g.ch->resume_port == 0) {
		return out;
	}
	auto *config = ZoneConfig::get();
	const std::string &address = g.ch->client_address.empty() ? config->WorldAddress : g.ch->client_address;
	const std::string &local   = g.ch->client_local_address.empty() ? config->LocalAddress : g.ch->client_local_address;
	if (auto t = hs::resume::OwnerTarget(c->HailstoneLocal(), local, address, g.ch->resume_port)) {
		out.push_back(*t);
	}
	return out;
}

// The source's pass over one seamless player: its input forwarded, its last chunk at the fence (or the wait's end,
// or when the client went), then the old session let go when the client closes it (or kOldSessionKeepMs later).
// True while the player still holds the move out (its last chunk not sent).
bool SeamlessPass(Client *c, MoveOut &o, uint64 now)
{
	bool gone = false;
	const bool over = c->HsMoveSeamlessPass(o.fence, o.input, now, gone);
	if (!o.fence_done) {
		const bool last = over || gone;
		if (!o.input.Empty() || last) {
			rm::SessionChunk ch;
			ch.character_id = c->CharacterID();
			ch.seq          = o.seq++;
			ch.dropped_chat = static_cast<uint32>(o.input.DroppedChat());
			ch.input        = o.input.Take();
			o.forwarded += ch.input.size();
			if (last) {
				ch.flags = rm::kChunkLast | (o.fence.Fenced() ? rm::kChunkFence : 0) |
					(gone && !o.fence.Fenced() ? rm::kChunkGone : 0) |
					(!gone && !o.fence.Fenced() ? rm::kChunkTimedOut : 0);
			}
			SendSession(ch);
		}
		if (last) {
			o.fence_done    = true;
			o.fence_done_ms = now;
			LogInfo("ZoneMove: [{}] {} ([{}] ms after `move`): [{}] packet(s) forwarded in [{}] chunk(s), [{}] position "
				"update(s) and [{}] chat line(s) left out", c->GetCleanName(),
				o.fence.Fenced() ? "sent its fence" : (gone ? "went before its fence" : "sent no fence in time"),
				now - o.decoy_ms, o.forwarded, o.seq, o.input.DroppedPositions(), o.input.DroppedChat());
		}
	}
	if (o.fence_done && !o.let_go && (gone || now - o.fence_done_ms >= rm::kOldSessionKeepMs)) {
		o.let_go = true;
		o.gone   = true;
		LogInfo("ZoneMove: [{}]: the old session is let go ({})", c->GetCleanName(),
			gone ? "the client closed it" : "the keep ran out");
		c->HsMoveSeamlessLetGo();
	}
	return !o.fence_done;
}

MoveArrival *ArrivalOf(uint32 character_id)
{
	auto it = g.arrivals.find(character_id);
	return it == g.arrivals.end() ? nullptr : &it->second;
}

Client *ArrivalClient(uint32 character_id)
{
	Client *c = entity_list.GetClientByCharID(character_id);
	return c && c->HsMovePlaceholder() ? c : nullptr;
}

// Runs what came of the player's input, in order, once its placeholder is built
void RunPending(MoveArrival &a, Client *c)
{
	while (!a.pending.empty()) {
		rm::InputPacket p = std::move(a.pending.front());
		a.pending.pop_front();
		c->HsRunForwardedInput(p);
		++a.ran;
		if (!c->Connected()) {
			break; // (a packet that ended the client, a camp or a kick: nothing more to run)
		}
	}
}

// The target's pass: placeholders built after the commit (the zone runs), and their zone-ins watched
void ArrivalsTick(uint64 now)
{
	for (auto it = g.arrivals.begin(); it != g.arrivals.end();) {
		MoveArrival &a = it->second;
		const uint32 cid = it->first;
		if (now >= a.until_ms) {
			it = g.arrivals.erase(it);
			continue;
		}
		if (!a.started && !a.cancelled && (!a.fresh || a.requested)) {
			a.started = true;
			std::string why;
			if (!Client::HsBuildMovePlaceholder(cid, a.slot, a.session, why)) {
				a.failed = true;
				a.why    = why;
				++g.seamless_failed;
				LogWarning("ZoneMove: no placeholder for character [{}] ({}): its hello is refused (not here)", cid, why);
			}
		}
		else if (a.started && !a.failed && !a.gate.IsBuilt() && !a.gate.IsAttached()) {
			Client *c = ArrivalClient(cid);
			if (!c) {
				a.failed = true;
				a.why    = "its zone-in ended (kicked, or the lease was refused)";
				++g.seamless_failed;
				LogWarning("ZoneMove: the placeholder of character [{}] is gone: {}", cid, a.why);
			}
			else {
				c->HsMoveBuildPoll(); // its zone-in loaded: finished now (PlaceholderBuilt)
			}
		}
		++it;
	}
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// boot

void SetBootShadow(bool shadow)
{
	g.boot_shadow = shadow;
}

bool BootingShadow()
{
	return g.boot_shadow;
}

bool IsShadow()
{
	return g.shadow || g.boot_shadow;
}

void ShadowBooted()
{
	g.shadow      = true;
	g.boot_shadow = false;
	worldserver.SendZoneOwner(0, hs::zone_routing::Role::Shadow);
	if (auto *self = hs::zone_thread::Self()) {
		// frozen from its first tick: a shadow never runs until the move's commit (its owner check never reads an
		// owner, so the deadline only waits on)
		self->Post(hs::zone_thread::Command::MakePause(zm::kPrepareLimitMs));
	}
	LogInfo("ZoneMove: shadow zone booted: registered with world as a shadow, frozen until the move commits");
}

// ---------------------------------------------------------------------------------------------------------------------
// steps

void Attach(ChannelPtr channel)
{
	g.ch = std::move(channel);
}

void Detach()
{
	const bool shadow = g.shadow;
	ChannelPtr none;
	g.ch.swap(none);
	ZoneOwner::FenceOnResume(false); // the move ended: a later pause's deadline reads the owner as before
	if (!g.moving_out) {
		g.out.clear();
	}
	(void) shadow;
}

StepResult Quiesce(uint32 budget_ms)
{
	StepResult r;
	if (!zone || !is_zone_loaded) {
		r.why = "no zone is loaded";
		return r;
	}
	std::vector<std::string> busy;
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		if (!c->InZone() || c->LeasePending()) {
			busy.push_back(fmt::format("{} is zoning in", c->GetCleanName()));
		}
		else if (c->IsZoning()) {
			busy.push_back(fmt::format("{} is zoning out", c->GetCleanName()));
		}
	}
	if (!busy.empty()) {
		r.busy = true;
		r.why  = Strings::Join(busy, ", ");
		return r;
	}
	// every player saved now (step 0): the target's zone-in reads this save, and the source saves nothing after it
	hs::db::OutsideUnit outside_unit;
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		HS_UNIT(save_unit, "zone move save", c->CharacterID());
		c->Save(2);
		++r.players;
	}
	// step 1 at this same boundary: no tick runs between the check above and the pause, so no player starts zoning in
	// or out after step 0 (a frozen zone takes no new client and runs no client packet). Its resume is fenced from now:
	// the final may reach the target, and only one of the two may pass the commit point.
	auto *self = hs::zone_thread::Self();
	if (!self) {
		r.why = "no zone thread";
		return r;
	}
	ZoneOwner::FenceOnResume(true);
	std::string why;
	if (self->FreezeHere(hs::zone_thread::Command::MakePause(budget_ms), why) != hs::zone_thread::kExecRan) {
		ZoneOwner::FenceOnResume(false);
		r.why = "the pause was refused: " + why;
		return r;
	}
	g.paused_at = NowMs();
	r.ok        = true;
	return r;
}

StepResult SendFirst()
{
	StepResult  r;
	std::string error;
	std::string blob = hs::zone_state::TakeFull(error, true, false, true);
	if (blob.empty()) {
		r.why = error;
		return r;
	}
	r.bytes = blob.size();
	SendControl({{"op", zm::op::kState}, {"phase", "first"}, {"bytes", r.bytes}});
	SendState(std::move(blob));
	r.ok = true;
	return r;
}

StepResult SendFinal(uint32 budget_ms, bool inject)
{
	StepResult   r;
	auto        *self = hs::zone_thread::Self();
	if (!self || self->State() != hs::zone_thread::FreezeState::Paused) {
		r.why = "the zone is not paused (its pause ended before the final was taken)";
		return r;
	}
	const uint64 frozen_at = g.paused_at ? g.paused_at : NowMs(); // the pause began at step 0's boundary
	if (inject) {
		// the live test (S5-17): a tell and a cross-zone signal to each player during the freeze; world sends both to
		// this frozen zone, which forwards them, and each must arrive once on the target
		for (const auto &[id, c] : entity_list.GetClientList()) {
			if (!c) {
				continue;
			}
			const std::string text = fmt::format("s517 tell during the freeze to {}", c->GetCleanName());
			worldserver.SendChannelMessage(nullptr, c->GetName(), ChatChannel_Tell, 0, 0, 100, text.c_str());
			ServerPacket pack(ServerOP_CZSignal, sizeof(CZSignal_Struct));
			auto *s = reinterpret_cast<CZSignal_Struct *>(pack.pBuffer);
			s->update_type       = CZUpdateType_Character;
			s->update_identifier = static_cast<int>(c->CharacterID());
			s->signal_id         = 5170;
			worldserver.SendPacket(&pack);
		}
		LogInfo("ZoneMove: injected a tell and signal 5170 for each of [{}] player(s)", entity_list.GetClientList().size());
	}
	// C5-5: which way each player leaves, decided now (the zone is frozen until the move-out: nothing changes) and
	// carried in the final as its session blob's move slot
	g.slots.clear();
	{
		const bool target_known = g.ch && g.ch->resume_port != 0;
		const uint32 move_id    = g.ch ? g.ch->move_id : 0;
		size_t seamless = 0;
		for (const auto &[id, c] : entity_list.GetClientList()) {
			if (!c) {
				continue;
			}
			const auto choice = c->HsMoveOutChoice(target_known);
			rm::MoveSlot slot = c->HsMoveSlot(choice.way == rm::MoveOutWay::Seamless, move_id);
			if (slot.seamless) {
				// the move's token generation, taken now so the slot names it (the target's logs)
				slot.generation = c->ResumeOffers().TakeGeneration(static_cast<uint32>(std::time(nullptr)));
				++seamless;
			}
			else if (c->HasHailstoneCap(HAILSTONE_CAP_RESUME)) {
				LogInfo("ZoneMove: [{}] leaves by the loading screen: {}", c->GetCleanName(), choice.why);
			}
			g.slots[c->CharacterID()] = slot;
		}
		LogInfo("ZoneMove: [{}] of [{}] player(s) move seamlessly (move [{}])", seamless, g.slots.size(), move_id);
	}
	std::string error;
	g.final_taking   = true;
	std::string blob = hs::zone_state::TakeFull(error, true, true, true);
	g.final_taking   = false;
	if (blob.empty()) {
		r.why = error;
		return r;
	}
	const uint64 used = NowMs() - frozen_at;
	const uint64 left = used >= budget_ms ? 1 : budget_ms - used;
	const uint32 retention_remaining_ms = zone ? zone->ControlRetentionRemainingMs() : 0;
	r.bytes   = blob.size();
	r.players = static_cast<uint32>(entity_list.GetClientList().size());
	nlohmann::json final_msg = {
		{"op", zm::op::kState},
		{"phase", "final"},
		{"bytes", r.bytes},
		{"deadline_left_ms", left},
		{"players", r.players},
	};
	if (retention_remaining_ms != 0) {
		final_msg["retention_remaining_ms"] = retention_remaining_ms;
	}
	SendControl(final_msg);
	SendState(std::move(blob));
	r.ok = true;
	return r;
}

void BeginMoveOut(uint64 epoch)
{
	g.moving_out   = true;
	g.held_epoch   = epoch;
	g.players_gone = false;
	g.out.clear();
	ZoneOwner::FenceOnResume(false); // held: this zone never resumes
	const uint64 now = NowMs();
	std::vector<Client *> zoning;
	size_t seamless = 0;
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		if (!c->InZone()) {
			zoning.push_back(c); // (step 0 and the pause share a boundary, so none is expected)
			continue;
		}
		MoveOut o;
		o.entity_id = c->GetID();
		o.decoy_ms  = now;
		auto slot   = g.slots.find(c->CharacterID());
		if (slot != g.slots.end() && slot->second.seamless) {
			// C5-5 (client-resume.md 8 step 6): `move`, then its input up to the fence goes to the target
			std::string why_not;
			if (c->HsSendMove(slot->second.move_id, slot->second.generation, MoveTargets(c), why_not)) {
				o.seamless = true;
				o.fence.Start(slot->second.move_id, now);
				++seamless;
				g.out[c->CharacterID()] = std::move(o);
				continue;
			}
			// the target built (or builds) a placeholder for it: a cancel chunk tells it to let that go
			LogWarning("ZoneMove: [{}]: `move` not sent ({}): the loading screen instead", c->GetCleanName(), why_not);
			rm::SessionChunk cancel;
			cancel.character_id = c->CharacterID();
			cancel.flags        = rm::kChunkLast | rm::kChunkCancel;
			SendSession(cancel);
		}
		g.out[c->CharacterID()] = std::move(o);
		c->HsSendMoveDecoy();
	}
	for (Client *c : zoning) {
		// a client still zoning in here is not in the final: it is dropped, its lease (if any) in transit into this
		// zone, so its next zone-in goes to the new owner instead of a held zone that never takes it
		LogWarning("ZoneMove: [{}] was zoning in to the held source: dropped (it zones in again on the new owner)",
			c->GetCleanName());
		c->HsMoveOutDrop();
	}
	LogInfo("ZoneMove: held at epoch [{}]: [{}] player(s) sent `move` (seamless), [{}] the zone change to the new owner",
		epoch, seamless, g.out.size() - seamless);
}

void ClaimHeld(uint64 epoch)
{
	g.claim_ms = NowMs();
	if (worldserver.SendZoneOwner(epoch, hs::zone_routing::Role::Held)) {
		g.held_request = worldserver.LastOwnerRequest();
	}
	else {
		EndTheForward("the held claim could not be sent");
	}
}

ApplyResult Apply(const std::string &blob, bool final_state)
{
	ApplyResult              r;
	hs::zone_state::MoveLoad ml;
	const bool               ok = hs::zone_state::LoadForMove(blob, ml);
	r.apply_ms = ml.apply_ms;
	r.digest   = ml.digest;
	if (!ok) {
		r.why = "refused";
		for (const auto &l : ml.lines) {
			if (l.rfind("refused: ", 0) == 0) {
				r.why = l.substr(9);
				break;
			}
		}
		return r;
	}
	r.ok          = true;
	r.fidelity    = ml.fidelity;
	r.fidelity_ok = ml.fidelity.empty();
	g.carried_ids.clear();
	g.carried_names.clear();
	for (const auto &[cid, name] : ml.characters) {
		g.carried_ids.insert(cid);
		g.carried_names[Lower(name)] = cid;
	}
	LogInfo("ZoneMove: {} state applied in [{}] ms: digest [{:016x}], [{}] player(s) carried, [{}] reference(s) parked{}",
		final_state ? "the final" : "the first", ml.apply_ms, ml.digest, ml.characters.size(), g.parked.Size(),
		r.fidelity_ok ? std::string() : fmt::format(", sections that differ after the load: {}", r.fidelity));
	return r;
}

CommitResult Commit(uint64 expected_epoch)
{
	CommitResult r;
	if (!zone) {
		r.why = "no zone";
		return r;
	}
	uint32 uid_era = 0;
	if (!ZoneOwner::TakeForMove(zone->GetZoneID(), zone->GetInstanceID(), expected_epoch, r.epoch, uid_era, r.why)) {
		return r;
	}
	if (uid_era) {
		entity_list.SetUidEra(uid_era); // new entities here get uids the source never handed out
	}
	g.shadow  = false;
	g.gate    = true;
	g.gate_ms = NowMs();
	g.awaiting.clear();
	for (uint32 cid : g.carried_ids) {
		g.awaiting[cid] = g.gate_ms + ResumeWaitMs() + kZoneChangeWaitMs; // the decoy, the zone-in, the resume wait
	}
	// C5-5: the players whose client gets `move` (their session blob carries the move slot): their placeholders are
	// built once the zone runs (RunningTick), their hellos held until their input up to the fence has run
	{
		const uint32 mid = g.ch ? g.ch->move_id : 0;
		size_t n = 0;
		for (auto &[cid, blob] : hs::zone_state::ZoneAccess::HeldSessionBlobs()) {
			rm::SessionBlob b;
			std::string     error;
			if (!rm::DecodeSessionBlob(blob, b, error) || !b.slot || !b.slot->seamless || b.slot->move_id != mid) {
				continue;
			}
			MoveArrival a;
			a.slot      = *b.slot;
			a.session   = b.session;
			a.commit_ms = g.gate_ms;
			a.until_ms  = g.gate_ms + ResumeWaitMs() + kZoneChangeWaitMs;
			a.gate.Commit(g.gate_ms);
			g.arrivals[cid] = std::move(a);
			++n;
		}
		if (n) {
			LogInfo("ZoneMove: [{}] player(s) arrive seamlessly (move [{}]): placeholders are built now", n, mid);
		}
	}
	if (worldserver.SendZoneOwner(r.epoch, hs::zone_routing::Role::Owner)) {
		g.owner_request = worldserver.LastOwnerRequest();
	}
	r.ok = true;
	return r;
}

void ApplyRetention(uint32 remaining_ms)
{
	if (!zone || remaining_ms == 0) {
		return;
	}
	if (zone->RestoreControlRetention(remaining_ms)) {
		LogInfo("ZoneMove: restored control retention ([{}] ms remaining)", zone->ControlRetentionRemainingMs());
	}
}

void TakenOver(uint64 epoch, const std::vector<std::pair<uint32, std::string>> &characters,
	const std::map<uint32, uint64> &leases, const std::map<uint32, uint64> &sessions,
	const std::map<uint32, uint32> &saved, const std::vector<std::pair<uint32, std::string>> &slots, bool fresh)
{
	g.shadow      = false;
	g.boot_shadow = false;
	g.gate        = false;
	g.carried_ids.clear();
	g.carried_names.clear();
	g.awaiting.clear();
	const uint64 now = NowMs();
	for (const auto &[cid, name] : characters) {
		g.carried_ids.insert(cid);
		g.carried_names[Lower(name)] = cid;
		g.awaiting[cid] = now + ResumeWaitMs() + kZoneChangeWaitMs;
	}
	// Only recreate the exact play session whose lease the new owner actually took.
	for (const auto &[cid, blob] : slots) {
		rm::SessionBlob b;
		std::string error;
		auto lease = leases.find(cid);
		if (!sessions.count(cid) || lease == leases.end() || !lease->second ||
		    !rm::DecodeSessionBlob(blob, b, error) || !b.session || !b.slot || !b.slot->seamless ||
		    b.session != sessions.at(cid) || b.slot->move_id || b.slot->lease_token != lease->second || !b.slot->generation) {
			continue;
		}
		MoveArrival a;
		a.slot = *b.slot;
		a.session = b.session;
		a.commit_ms = now;
		// A rollback can predate this play session. Without a carried player
		// the new entity needs the same own-spawn resync as a fresh load.
		a.fresh = fresh || !g.carried_ids.count(cid);
		a.saved = saved.count(cid) ? saved.at(cid) : 0;
		a.until_ms = now + ResumeWaitMs() + kZoneChangeWaitMs;
		g.awaiting[cid] = a.until_ms;
		a.gate.Takeover(now);
		g.arrivals[cid] = std::move(a);
	}
	g.owner_answered = false;
	if (worldserver.SendZoneOwner(epoch, hs::zone_routing::Role::Owner)) {
		g.owner_request = worldserver.LastOwnerRequest();
	}
	LogInfo("ZoneMove: taken over at epoch [{}]: the owner now, [{}] player(s) awaited, [{}] reference(s) parked",
		epoch, characters.size(), g.parked.Size());
}

void Forward(uint16 opcode, const std::string &message)
{
	g.forwarded_hashes.insert(MessageHash(opcode, message));
	if (ParkIfAimed(opcode, message)) {
		return;
	}
	worldserver.HandleForwarded(opcode, message);
}

void EndForward()
{
	if (!g.gate) {
		return;
	}
	g.gate = false;
	std::deque<GatedMessage> held;
	held.swap(g.gated);
	size_t handled = 0;
	for (auto &m : held) {
		auto it = g.forwarded_hashes.find(MessageHash(m.opcode, m.bytes));
		if (it != g.forwarded_hashes.end()) {
			g.forwarded_hashes.erase(it); // the source forwarded the same message (a broadcast): once is enough
			++g.duplicates;
			continue;
		}
		if (ParkIfAimed(m.opcode, m.bytes)) {
			continue; // for a carried character on its way: kept until it arrives
		}
		worldserver.HandleForwarded(m.opcode, m.bytes);
		++handled;
	}
	g.forwarded_hashes.clear();
	LogInfo("ZoneMove: end of forward: [{}] world message(s) held here handled, [{}] already forwarded", handled,
		g.duplicates);
}

// ---------------------------------------------------------------------------------------------------------------------
// hooks

bool IsRoutingAnswer(const EQ::Net::Packet &p)
{
	hs::cluster::Envelope envelope;
	nlohmann::json        body;
	std::string           op, error;
	if (!hs::cluster::Decode(p.Data(), p.Length(), envelope, body, op, error)) {
		return false;
	}
	return op == hs::zone_routing::op::kZoneOwner || op == hs::zone_routing::op::kOwnerChanged;
}

bool GateWorld(uint16 opcode, const EQ::Net::Packet &p)
{
	if (opcode == ServerOP_HsCluster) {
		return false; // the cluster link's own (hello, resync): as for any zone
	}
	if (g.shadow) {
		return true; // a shadow's state comes from its source: what world sends it is in there, or forwarded
	}
	if (!g.gate) {
		if (g.awaiting.empty()) {
			return false;
		}
		// after the gate: a tell or signal for a carried character still on its way is kept for its arrival
		const auto *bytes = static_cast<const char *>(p.Data());
		return ParkIfAimed(opcode, std::string(bytes, bytes + p.Length()));
	}
	if (opcode == ServerOP_ZoneIncClient || opcode == ServerOP_DropClient) {
		// the new routing's own: a moved player's zone-in authorisation (it may arrive before end_forward) and its
		// drop are not ordered against the forwarded queue; held, the zone-in would find no authorisation and close
		return false;
	}
	const auto *bytes = static_cast<const char *>(p.Data());
	g.gated.push_back(GatedMessage{opcode, std::string(bytes, bytes + p.Length())});
	return true;
}

namespace {
void OwnerTaken()
{
	g.owner_answered = true;
	if (g.ch && g.ch->owner_accepted) {
		auto fn = g.ch->owner_accepted;
		Post([fn] { fn(); });
	}
}
} // namespace

void OnOwnerAnswer(uint32 request_id, bool accepted)
{
	if (request_id == 0) {
		return;
	}
	if (g.moving_out && request_id == g.held_request) {
		// every message world sent this zone before it took the held claim is in the held queue now (one TCP stream)
		EndTheForward(accepted ? "world took the held claim" : "world answered the held claim");
		return;
	}
	// the move's own claim, or (accepted) a later claim of this zone: a target that booted for the move (bytes mode)
	// may send its claim before its world link is up, and claims again when it is (zone_owner.cpp); wave 14 live run
	if (g.owner_request && !g.owner_answered &&
	    (request_id == g.owner_request || (accepted && request_id > g.owner_request))) {
		OwnerTaken();
	}
}

void OnOwnerChanged(bool mine)
{
	// world registered this zone server as the owner (its SetZone after a refused early claim): the move's claim is
	// answered as well as by an accepted zone.owner
	if (mine && g.owner_request && !g.owner_answered) {
		OwnerTaken();
	}
}

void FrozenTick()
{
	if (!g.moving_out) {
		return;
	}
	const uint64 now = NowMs();
	if (!g.forward_ended) {
		ForwardHeld();
		if (g.claim_ms && now - g.claim_ms >= kClaimAnswerWaitMs) {
			EndTheForward("world did not answer the held claim in time");
		}
	}
	else if (worldserver.PausedCount()) {
		ForwardHeld(); // dropped (counted): the new owner has world's own copy
	}

	size_t left = 0;
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		auto it = g.out.find(c->CharacterID());
		if (it == g.out.end() || it->second.gone) {
			continue;
		}
		MoveOut &o = it->second;
		if (o.seamless) {
			if (SeamlessPass(c, o, now)) {
				++left;
			}
			continue;
		}
		const int st = c->HsMoveOutPass();
		if (st == 1 && !o.answered_ms) {
			o.answered_ms = now;
		}
		if (st == 2) {
			o.gone = true;
			LogInfo("ZoneMove: [{}] took the zone change ([{}] ms)", c->GetCleanName(), now - o.decoy_ms);
			continue;
		}
		if ((o.answered_ms && now - o.answered_ms >= kLogoutWaitMs) ||
			(!o.answered_ms && now - o.decoy_ms >= kZoneChangeWaitMs)) {
			LogWarning("ZoneMove: [{}] {}: dropped to world", c->GetCleanName(),
				o.answered_ms ? "did not log out after the zone change" : "never answered the zone change");
			c->HsMoveOutDrop();
			o.gone = true;
			continue;
		}
		++left;
	}
	for (auto &[cid, o] : g.out) {
		if (!o.gone && !entity_list.GetClientByCharID(cid)) {
			o.gone = true; // the client went another way (link dead, removed)
			if (o.seamless && !o.fence_done) {
				rm::SessionChunk ch;
				ch.character_id = cid;
				ch.seq          = o.seq++;
				ch.flags        = rm::kChunkLast | rm::kChunkGone;
				ch.input        = o.input.Take();
				SendSession(ch);
				o.fence_done = true;
			}
		}
	}
	if (left == 0 && !g.players_gone) {
		g.players_gone = true;
		LogInfo("ZoneMove: every player of the held source took the zone change or its fence");
		if (g.ch && g.ch->players_gone) {
			auto fn = g.ch->players_gone;
			Post([fn] { fn(); });
		}
	}
}

void RunningTick()
{
	if (!g.arrivals.empty()) {
		ArrivalsTick(NowMs());
	}
	if (!g.awaiting.empty()) {
		const uint64 at = NowMs();
		for (auto it = g.awaiting.begin(); it != g.awaiting.end();) {
			it = it->second <= at ? g.awaiting.erase(it) : std::next(it);
		}
	}
	if (g.parked.Empty() && g.parked_messages.empty()) {
		return;
	}
	const uint64 now = NowMs();
	for (const auto &p : g.parked.Expire(now)) {
		++g.expired;
		LogInfo("ZoneMove: parked {} of character [{}] uid [{}] on NPC uid [{}] dropped: nobody arrived in time",
			zm::ParkKindName(p.kind), p.who.character_id, p.who.uid, p.npc_uid);
	}
	auto it = std::remove_if(g.parked_messages.begin(), g.parked_messages.end(), [&](const ParkedMessage &m) {
		if (m.until_ms > now) {
			return false;
		}
		++g.expired;
		LogInfo("ZoneMove: world message [{:#06x}] for character [{}] dropped: it did not arrive in time", m.opcode,
			m.character_id);
		return true;
	});
	g.parked_messages.erase(it, g.parked_messages.end());
}

void Arrived(Client *c)
{
	if (c) {
		g.awaiting.erase(c->CharacterID());
	}
	if (!c || (g.parked.Empty() && g.parked_messages.empty())) {
		return;
	}
	std::vector<std::string> notes;
	ApplyParked(g.parked.TakeCharacter(c->CharacterID()), c, notes);
	if (Mob *pet = c->GetPet()) {
		ApplyParked(g.parked.TakeUid(pet->GetUid()), pet, notes);
	}
	for (Bot *b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
		ApplyParked(g.parked.TakeUid(b->GetUid()), b, notes);
		if (Mob *pet = b->GetPet()) {
			ApplyParked(g.parked.TakeUid(pet->GetUid()), pet, notes);
		}
	}
	for (const auto &n : notes) {
		LogInfo("ZoneMove: arrival of [{}]: {}", c->GetCleanName(), n);
	}
	if (!notes.empty()) {
		g.last = notes;
	}
	DeliverParkedMessagesFor(c);
}

void BeginMoveLoad()
{
	g.loading = true;
	g.parked.Clear();
}

void EndMoveLoad()
{
	g.loading = false;
}

bool ParkHate(uint64 npc_uid, uint32 character_id, uint64 uid, uint16 entity_id, int64 hate, int64 damage,
	bool frenzy, int32 oor_count, uint32 age_ms, uint32 order)
{
	if (!g.loading) {
		return false;
	}
	zm::Parked p;
	p.kind      = zm::ParkKind::Hate;
	p.npc_uid   = npc_uid;
	p.who       = zm::ParkedRef{character_id, uid, entity_id};
	p.hate      = hate;
	p.damage    = damage;
	p.frenzy    = frenzy;
	p.oor_count = static_cast<uint32>(std::max(0, oor_count));
	p.age_ms    = age_ms;
	p.order     = order;
	g.parked.Park(p, NowMs() + ResumeWaitMs());
	return true;
}

bool ParkFeign(uint64 npc_uid, uint32 character_id)
{
	if (!g.loading || !character_id) {
		return false;
	}
	zm::Parked p;
	p.kind    = zm::ParkKind::Feign;
	p.npc_uid = npc_uid;
	p.who     = zm::ParkedRef{character_id, 0, 0};
	g.parked.Park(p, NowMs() + ResumeWaitMs());
	return true;
}

bool ParkTarget(uint64 npc_uid, uint32 character_id, uint64 uid, uint16 entity_id)
{
	if (!g.loading || (!character_id && !uid)) {
		return false;
	}
	zm::Parked p;
	p.kind    = zm::ParkKind::Target;
	p.npc_uid = npc_uid;
	p.who     = zm::ParkedRef{character_id, uid, entity_id};
	g.parked.Park(p, NowMs() + ResumeWaitMs());
	return true;
}

bool HoldsNpc(uint64 npc_uid)
{
	return !g.parked.Empty() && g.parked.HoldsNpc(npc_uid);
}

std::vector<uint16> LeavingIds()
{
	std::vector<uint16> ids;
	if (!g.final_taking) {
		return ids;
	}
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		ids.push_back(c->GetID());
		if (Mob *pet = c->GetPet()) {
			ids.push_back(pet->GetID());
		}
	}
	return ids;
}

std::optional<rm::MoveSlot> SlotFor(uint32 character_id)
{
	if (!g.final_taking) {
		return std::nullopt;
	}
	auto it = g.slots.find(character_id);
	if (it == g.slots.end() || !it->second.seamless) {
		return std::nullopt; // (a loading-screen player's blob stays format 1)
	}
	return it->second;
}

void SessionChunkIn(uint32 move_id, const std::string &payload)
{
	rm::SessionChunk ch;
	std::string      error;
	if (!rm::DecodeSessionChunk(payload, ch, error)) {
		LogWarning("ZoneMove: a session chunk of move [{}] was dropped: {}", move_id, error);
		return;
	}
	// (the source sends chunks after move.committed, which this zone thread sent after its Commit: the arrivals are
	// known by then)
	MoveArrival *a = ArrivalOf(ch.character_id);
	if (!a || a->slot.move_id != move_id) {
		LogWarning("ZoneMove: a session chunk of move [{}] for character [{}] was dropped: no seamless arrival for it",
			move_id, ch.character_id);
		return;
	}
	if (a->gate.IsAttached()) {
		++a->late;
		LogWarning("ZoneMove: a session chunk ([{}] packet(s)) for character [{}] came after its attach: dropped",
			ch.input.size(), ch.character_id);
		return;
	}
	if (!a->gate.OnChunk(ch)) {
		++a->late;
		LogWarning("ZoneMove: session chunk [{}] for character [{}] is out of order: dropped", ch.seq, ch.character_id);
		return;
	}
	if (ch.flags & rm::kChunkCancel) {
		a->cancelled = true;
		a->why       = "the source sent the loading screen";
		LogInfo("ZoneMove: character [{}] takes the loading screen after all: its placeholder is let go", ch.character_id);
		if (Client *c = ArrivalClient(ch.character_id)) {
			c->HsMoveCancelPlaceholder();
		}
		return;
	}
	if (ch.unknown_opcodes) {
		// (the source runs another build whose emu_oplist.h has opcodes this one does not: those are left out)
		a->unknown += ch.unknown_opcodes;
		LogWarning("ZoneMove: session chunk [{}] for character [{}]: [{}] packet(s) of opcodes this build does not know "
			"are left out", ch.seq, ch.character_id, ch.unknown_opcodes);
	}
	for (auto &p : ch.input) {
		if (p.opcode != 0) {
			a->pending.push_back(std::move(p));
		}
	}
	if (ch.flags & rm::kChunkLast) {
		LogInfo("ZoneMove: the last session chunk for character [{}] ({}; [{}] chunk(s), [{}] chat line(s) left out)",
			ch.character_id, (ch.flags & rm::kChunkFence) ? "its fence" : ((ch.flags & rm::kChunkGone) ?
			"its old session went" : "no fence in time"), a->gate.Chunks(), ch.dropped_chat);
	}
	if (a->gate.IsBuilt()) {
		if (Client *c = ArrivalClient(ch.character_id)) {
			RunPending(*a, c);
		}
	}
}

bool ReassignedArrival(uint32 cid, uint16 entity_id)
{
	const auto* a = ArrivalOf(cid);
	return a && a->slot.entity_id != entity_id;
}

bool FreshArrival(uint32 cid, uint32 *saved)
{
	auto* a = ArrivalOf(cid);
	if (!a || !a->fresh || a->gate.IsAttached()) {
		return false;
	}
	if (saved) {
		*saved = a->saved;
	}
	return true;
}

HelloHold ForHello(uint32 character_id, uint64 session, uint64 held_ms, uint64 now_ms)
{
	HelloHold h;
	MoveArrival *a = ArrivalOf(character_id);
	if (!a || a->session == 0 || a->session != session || a->gate.IsAttached()) {
		return h;
	}
	a->requested = true;
	h.known   = true;
	h.move_id = a->slot.move_id;
	if (a->failed || a->cancelled) {
		h.step   = rm::ArrivalGate::HelloStep::Over; // refused 5, no retry: the client falls back at once
		h.detail = a->why;
		return h;
	}
	Client *c   = ArrivalClient(character_id);
	h.entity_id = c ? c->GetID() : 0;
	h.step      = a->gate.ForHello(held_ms, now_ms);
	h.detail    = fmt::format("move {}: {}, {} chunk(s){}, {} packet(s) run", a->slot.move_id,
		a->gate.IsBuilt() ? "placeholder built" : (a->started ? "placeholder building" : "placeholder not made yet"),
		a->gate.Chunks(), a->gate.FenceDone(now_ms) ? " (fence done)" : "", a->ran);
	return h;
}

void PlaceholderBuilt(Client *c)
{
	MoveArrival *a = c ? ArrivalOf(c->CharacterID()) : nullptr;
	if (!a) {
		return;
	}
	a->gate.Built();
	a->built_ms = NowMs();
	LogInfo("ZoneMove: the placeholder of [{}] is built ([{}] ms after the commit), entity [{}] (was [{}]); [{}] "
		"forwarded packet(s) run now", c->GetCleanName(), a->built_ms - a->commit_ms, c->GetID(), a->slot.entity_id,
		a->pending.size());
	RunPending(*a, c);
}

void MoveAttached(Client *c, uint64 held_ms)
{
	MoveArrival *a = c ? ArrivalOf(c->CharacterID()) : nullptr;
	if (!a) {
		return;
	}
	const uint64 now = NowMs();
	a->gate.Attached();
	++g.seamless_attached;
	LogInfo("ZoneMove: [{}] attached seamlessly (move [{}]): [{}] ms after the commit, hello held [{}] ms, [{}] "
		"packet(s) forwarded and run, [{}] late chunk(s) dropped, [{}] packet(s) of unknown opcodes left out",
		c->GetCleanName(), a->slot.move_id, now - a->commit_ms, held_ms, a->ran, a->late, a->unknown);
	a->until_ms = now + rm::kFenceWaitMs + rm::kFenceSlackMs; // late chunks are still recognised (and dropped) a while
}

void Describe(std::vector<std::string> &lines)
{
	lines.push_back(fmt::format("move: {} move {}{}", g.ch ? (g.ch->source ? "source of" : "target of") : "no",
		g.ch ? g.ch->move_id : 0, g.shadow ? " (shadow)" : ""));
	if (g.moving_out) {
		size_t gone = 0;
		for (const auto &[cid, o] : g.out) {
			gone += o.gone ? 1 : 0;
		}
		lines.push_back(fmt::format("  held at epoch {}: {} of {} player(s) gone, {} message(s) forwarded{}, {} dropped "
			"after", g.held_epoch, gone, g.out.size(), g.forwarded, g.forward_ended ? " (ended)" : "",
			g.dropped_after));
	}
	lines.push_back(fmt::format("  parked: {} reference(s) for {} character(s), {} message(s); {} delivered, {} expired, "
		"{} duplicate(s) dropped at end_forward{}", g.parked.Size(), g.parked.Characters().size(),
		g.parked_messages.size(), g.delivered, g.expired, g.duplicates, g.gate ? "; world held (gate)" : ""));
	lines.push_back(fmt::format("  ids cooling: {}", entity_list.CoolingIds()));
	if (!g.arrivals.empty() || g.seamless_attached || g.seamless_failed) {
		lines.push_back(fmt::format("  seamless arrivals: {} now, {} attached, {} failed", g.arrivals.size(),
			g.seamless_attached, g.seamless_failed));
		for (const auto &[cid, a] : g.arrivals) {
			lines.push_back(fmt::format("    character {} move {}: {}{}, {} chunk(s){}, {} packet(s) run{}", cid,
				a.slot.move_id, a.failed ? "failed" : (a.gate.IsAttached() ? "attached" :
				(a.gate.IsBuilt() ? "placeholder built" : (a.started ? "building" : "waiting"))),
				a.cancelled ? " (cancelled)" : "", a.gate.Chunks(), a.gate.LastSeen() ? " (last seen)" : "", a.ran,
				a.why.empty() ? "" : ": " + a.why));
		}
	}
	for (const auto &[cid, o] : g.out) {
		if (o.seamless) {
			lines.push_back(fmt::format("  seamless out: character {}: {}, {} packet(s) forwarded in {} chunk(s){}", cid,
				o.fence_done ? (o.fence.Fenced() ? fmt::format("fenced after {} ms", o.fence.FenceMs()) :
				"ended without a fence") : "forwarding", o.forwarded, o.seq, o.let_go ? ", let go" : ""));
		}
	}
	for (const auto &l : g.last) {
		lines.push_back("  last arrival: " + l);
	}
}

} // namespace hs::zone_move_z

// ---------------------------------------------------------------------------------------------------------------------
// The moved-out player (Client members, zone/client.h)

void Client::HsSendMoveDecoy()
{
	// a zone it could zone to (as EvacToSafeCoords does for the same zone): the client asks for it, and the answer
	// names this zone, which world routes to the new owner
	const uint16 decoy = zone && zone->GetZoneID() == 1 ? 2 : 1;
	auto outapp = new EQApplicationPacket(OP_RequestClientZoneChange, sizeof(RequestClientZoneChange_Struct));
	auto *r       = reinterpret_cast<RequestClientZoneChange_Struct *>(outapp->pBuffer);
	r->zone_id     = decoy;
	r->instance_id = 0;
	r->x           = m_Position.x;
	r->y           = m_Position.y;
	r->z           = m_Position.z;
	r->heading     = m_Position.w;
	r->type        = 0x01;
	outapp->priority = 6;
	FastQueuePacket(&outapp);
}

int Client::HsMoveOutPass()
{
	if (client_state == DISCONNECTED) {
		return 2;
	}
	int                  state = 0;
	EQApplicationPacket *app   = nullptr;
	while ((app = eqs->PopPacket())) {
		const auto op = app->GetOpcode();
		if (op == OP_ZoneChange && app->size >= sizeof(ZoneChange_Struct)) {
			auto outapp = new EQApplicationPacket(OP_ZoneChange, sizeof(ZoneChange_Struct));
			auto *zc    = reinterpret_cast<ZoneChange_Struct *>(outapp->pBuffer);
			strn0cpy(zc->char_name, GetName(), sizeof(zc->char_name));
			zc->zoneID     = static_cast<uint16>(zone->GetZoneID());
			zc->instanceID = static_cast<uint16>(zone->GetInstanceID());
			zc->y          = m_Position.y;
			zc->x          = m_Position.x;
			zc->z          = m_Position.z;
			zc->success    = 1;
			outapp->priority = 6;
			FastQueuePacket(&outapp);
			bZoning = true;
			state   = 1;
		}
		else if (op == OP_DeleteSpawn) {
			auto outapp = new EQApplicationPacket(OP_LogoutReply);
			FastQueuePacket(&outapp);
			HsMoveOutDrop();
			state = 2;
		}
		safe_delete(app);
		if (state == 2) {
			break;
		}
	}
	return state;
}

void Client::HsMoveOutDrop()
{
	// the lease goes to transit into this zone (the new owner takes it at the zone-in); the held zone saves nothing
	if (m_lease_token != 0) {
		ZoneLeases::Forget(m_lease_token);
		ZoneLeases::PostTransit(CharacterID(), m_lease_token, zone->GetZoneID(), zone->GetInstanceID());
		m_lease_token = 0;
	}
	bZoning = true;
	Disconnect();
}
