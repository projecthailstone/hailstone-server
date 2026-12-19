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
// Seamless planned moves, the Client's part (docs/server/client-resume.md 8, 7.3 case B, 7.4; slice C5-5). The
// pure part is common/hailstone/resume_move.h; the move's zone-thread side is zone/zone_move.cpp, which calls these.

#include "zone/client.h"

#include "common/eq_packet.h"
#include "common/eq_packet_structs.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_move.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/net/buffered_stream.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "zone/entity.h"
#include "zone/hailstone_resume_offer.h"
#include "zone/zone.h"
#include "zone/zone_leases.h"
#include "zone/zone_move.h"
#include "zone/zone_state.h"
#include "zone/zone_thread_runner.h"

#include <algorithm>
#include <cstring>
#include <ctime>

#ifdef _WINDOWS
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

#include "zone/zone_globals.h"

namespace rm = hs::resume::move;
namespace hr = hs::resume;

// ---------------------------------------------------------------------------------------------------------------------
// source

rm::MoveSlot Client::HsMoveSlot(bool seamless, uint32 move_id) const
{
	rm::MoveSlot s;
	s.seamless       = seamless;
	s.move_id        = move_id;
	s.account_id     = account_id;
	s.lsaccount_id   = lsaccountid;
	s.admin          = admin;
	s.tellsoff       = tellsoff;
	s.protocol       = m_hailstone_protocol;
	s.caps           = m_hailstone_caps;
	s.content        = m_hailstone_content;
	s.zoning         = m_hailstone_zoning;
	s.local          = m_hailstone_local;
	s.entity_id      = GetID();
	s.wid            = WID;
	s.lease_token    = m_lease_token;
	s.client_version = static_cast<uint8>(m_ClientVersion);
	s.ip             = ip;
	s.port           = port;
	s.name           = GetName();
	s.lskey          = std::string(lskey, strnlen(lskey, sizeof(lskey)));
	return s;
}

rm::MoveOutChoice Client::HsMoveOutChoice(bool target_known)
{
	rm::MoveOutInputs in;
	in.has_cap   = HasHailstoneCap(HAILSTONE_CAP_RESUME);
	in.rule_on   = RuleB(World, HailstoneResume);
	in.offered   = m_resume_offers.SentCount() > 0;
	in.session   = m_hailstone_session != 0;
	in.connected = Connected() && InZone() && !m_resume_held && !m_buffered_stream && !bZoning && eqs;
	in.key       = HsResumeOffer::KeyRingNow() != nullptr;
	in.target    = target_known;
	return rm::ChooseMoveOut(in);
}

bool Client::HsSendMove(uint32 move_id, uint32 generation, const std::vector<hr::Target> &targets, std::string &why_not)
{
	const hr::KeyRing *ring = HsResumeOffer::KeyRingNow();
	if (!ring) {
		why_not = "no resume key";
		return false;
	}
	if (!Connected() || !eqs || m_buffered_stream) {
		why_not = "not on a live stream";
		return false;
	}
	hr::OfferIdentity who;
	who.session      = m_hailstone_session;
	who.character_id = CharacterID();
	who.account_id   = AccountID();
	who.zone_id      = zone ? zone->GetZoneID() : 0;
	who.instance_id  = zone ? static_cast<uint16>(zone->GetInstanceID()) : 0;
	who.entity_id    = GetID(); // the placeholder keeps it (EntityList::AddClientWithId)
	who.caps         = m_hailstone_caps;
	who.protocol     = m_hailstone_protocol;
	who.issuer       = hs::zone_thread::Port();

	const uint32 now_s      = static_cast<uint32>(std::time(nullptr));
	const uint32 lifetime_s = static_cast<uint32>(std::max(1, RuleI(Zone, ResumeTokenLifetimeS)));
	const uint16 deadline_s = static_cast<uint16>(std::max<uint32>(1, PlaceholderWaitMs() / 1000));
	std::vector<uint8>   bytes;
	HailstoneResumeToken token{};
	const auto built = rm::BuildMove(who, move_id, HAILSTONE_RESUME_MOVE_REBALANCE, deadline_s, generation, lifetime_s,
		*ring, now_s, targets, bytes, &token);
	if (built != hr::OfferBuild::Ok) {
		why_not = hr::OfferBuildName(built);
		return false;
	}
	auto app = new EQApplicationPacket(OP_HailstoneResume, static_cast<uint32>(bytes.size()));
	std::memcpy(app->pBuffer, bytes.data(), bytes.size());
	app->priority = 6;
	FastQueuePacket(&app);
	// the line the live test reads (utils/hailstone_resume/smoke/move.sh)
	LogInfo("Resume move to [{}]: move [{}] generation [{}] key [{}] target [{}:{}] deadline [{}] s bytes [{}]",
		GetCleanName(), move_id, token.generation, token.key_id, targets[0].host, targets[0].port, deadline_s,
		bytes.size());
	return true;
}

bool Client::HsMoveSeamlessPass(rm::FenceWait &fence, rm::QueuedInput &input, uint64 now_ms, bool &gone)
{
	gone = client_state == DISCONNECTED || !eqs || eqs->CheckState(CLOSED);
	if (gone) {
		return true;
	}
	EQApplicationPacket *app = nullptr;
	while ((app = eqs->PopPacket())) {
		const auto op = app->GetOpcode();
		if (op == OP_HailstoneResumeRequest) {
			// the fence ends the forwarding; any other request on the old session is left (the target resyncs)
			if (hr::ClassifyRequest(app->pBuffer, app->size) == hr::RequestClass::Fence) {
				const auto f = hr::DecodeFence(app->pBuffer, app->size);
				if (f && fence.OnFence(f->move_id, now_ms)) {
					LogInfo("Resume move: [{}] sent its fence for move [{}] after [{}] ms", GetCleanName(), f->move_id,
						fence.FenceMs());
				}
				else if (f) {
					LogInfo("Resume move: [{}] sent a fence for move [{}], not this one: ignored", GetCleanName(),
						f->move_id);
				}
			}
		}
		else if (!fence.Over(now_ms)) {
			rm::InputPacket p;
			p.opcode = static_cast<uint16>(op);
			p.bytes.assign(reinterpret_cast<const char *>(app->pBuffer), app->size);
			const rm::InputKind kind = op == OP_ClientUpdate ? rm::InputKind::Position :
				(op == OP_ChannelMessage ? rm::InputKind::Chat : rm::InputKind::Other);
			const size_t chat_before = input.DroppedChat();
			input.Add(std::move(p), kind);
			if (input.DroppedChat() != chat_before) {
				LogWarning("Resume move: [{}]: a chat line was left out (the queued input passed [{}] bytes)",
					GetCleanName(), rm::kSessionBlobMax);
			}
		}
		// (after the fence the client sends on its new session: what still comes here is dropped)
		safe_delete(app);
	}
	return fence.Over(now_ms);
}

void Client::HsMoveSeamlessLetGo()
{
	// the target took the lease over from this token (its acquire replaced it): this session writes nothing more and
	// releases nothing; the held zone's teardown hands the client off without a save (zone_thread::Teardown)
	if (m_lease_token != 0) {
		RetireLease();
	}
	bZoning = true;
	Disconnect();
}

// ---------------------------------------------------------------------------------------------------------------------
// target

Client *Client::HsBuildMovePlaceholder(uint32 character_id, const rm::MoveSlot &slot, uint64 session, std::string &why)
{
	if (!zone) {
		why = "no zone";
		return nullptr;
	}
	if (slot.name.empty() || slot.account_id == 0 || character_id == 0 || session == 0) {
		why = "its move slot is empty";
		return nullptr;
	}
	if (entity_list.GetClientByName(slot.name.c_str()) || entity_list.GetClientByCharID(character_id)) {
		why = "a client of that character is here already";
		return nullptr;
	}
	const auto version = static_cast<EQ::versions::ClientVersion>(slot.client_version);
	Client    *c       = MakePlaceholder(version, slot.ip, htons(slot.port), PlaceholderWaitMs());
	c->client_state            = CLIENT_CONNECTING; // through the stock zone-in, quietly (CompleteConnect connects it)
	c->m_hs_move_build         = true;
	c->m_hs_failover           = slot.move_id == 0;
	c->m_resume_offers.TakeGeneration(slot.generation);
	c->m_hs_move_id            = slot.move_id;
	c->m_hs_move_replace_token = slot.lease_token;
	c->m_hs_arrived_move_id    = slot.move_id;
	const bool kept_id         = entity_list.AddClientWithId(c, slot.entity_id);
	c->m_hs_move_kept_id       = kept_id;
	c->m_buffered_stream->SetOwnSpawnId(c->GetID());

	// the authorisation world gave this player's zone-in, as it was (the move carried it)
	ServerZoneIncomingClient_Struct szic{};
	szic.zoneid             = zone->GetZoneID();
	szic.instanceid         = zone->GetInstanceID();
	szic.ip                 = slot.ip;
	szic.wid                = slot.wid;
	szic.accid              = slot.account_id;
	szic.admin              = slot.admin;
	szic.charid             = character_id;
	szic.lsid               = slot.lsaccount_id;
	szic.tellsoff           = slot.tellsoff;
	strn0cpy(szic.charname, slot.name.c_str(), sizeof(szic.charname));
	strn0cpy(szic.lskey, slot.lskey.c_str(), sizeof(szic.lskey));
	szic.hailstone_protocol = slot.protocol;
	szic.hailstone_caps     = slot.caps;
	szic.hailstone_content  = slot.content;
	szic.hailstone_zoning   = slot.zoning ? 1 : 0;
	szic.hailstone_session  = session;
	szic.hailstone_local    = slot.local ? 1 : 0;
	zone->AddAuth(&szic);

	EQApplicationPacket entry(OP_ZoneEntry, sizeof(ClientZoneEntry_Struct));
	auto *cze = reinterpret_cast<ClientZoneEntry_Struct *>(entry.pBuffer);
	strn0cpy(cze->char_name, slot.name.c_str(), sizeof(cze->char_name));
	LogInfo("ZoneMove: the placeholder of [{}] character [{}] is made: entity [{}]{}; its zone-in loads (lease taken "
		"over from [{:016x}])", slot.name, character_id, c->GetID(),
		kept_id ? " (its id on the source)" : fmt::format(" (its id [{}] was taken here)", slot.entity_id),
		slot.lease_token);
	c->Handle_Connect_OP_ZoneEntry(&entry);
	if (c->client_state == CLIENT_KICKED) {
		why = "its zone-in was refused (no authorisation)";
		return nullptr; // (the entity list drops a kicked client)
	}
	return c;
}

bool Client::HsMoveBuildPoll()
{
	if (!m_hs_move_build || conn_state != ZoneInfoSent) {
		return false;
	}
	HsMoveBuildFinished();
	return true;
}

void Client::HsMoveBuildFinished()
{
	// the client's own steps of the zone-in (OP_ReqNewZone, OP_ReqClientSpawn, OP_ClientReady) are its own already:
	// the connect completes at once, quietly (CompleteConnect's quiet_build), and nothing it sent is kept
	SetSpawned(); // (its spawn goes out after the carried record is applied: HsMoveSendSpawn)
	conn_state = ClientReadyReceived;
	CompleteConnect();
	m_hs_move_build = false;
	if (m_buffered_stream) {
		m_buffered_stream->Reset(); // the zone-in's packets: the client is in the zone already
		m_buffered_stream->SetOwnSpawnId(GetID());
	}
	// the carried player: its in-memory record, its session blob, its bots, mercs and pet (S5-16), and what the move
	// parked for it (S5-17); then its forwarded input runs (zone_move_z::PlaceholderBuilt)
	// Applying the saved position may call MovePC, which ends a live sale.
	// Announce the verified listings only once the placeholder is in place.
	const bool resume_trader = IsTrader();
	SetTrader(false);
	hs::zone_state::ZoneAccess::PlayerArrived(this, hs::zone_state::Arrival::kResume);
	if (resume_trader) {
		SetTrader(true);
		SendBecomeTraderToWorld(this, TraderOn);
	}
	hs::zone_move_z::Arrived(this);
	HsMoveSendSpawn(); // (before its forwarded input runs: what that input shows the others names this spawn)
	hs::zone_move_z::PlaceholderBuilt(this);
}

void Client::HsMoveSendSpawn()
{
	// The placeholder was in the entity list, not spawned, from its creation: a client whose zone-in spawn list went
	// out meanwhile (a loading-screen player of this move, any later zone-in) does not have it. It gets the spawn now,
	// as SendZoneInPackets sends one; a co-mover that still has it from the source, or a placeholder whose attach will
	// resync, does not (rm::SpawnGoesTo).
	if (GetHideMe()) {
		return;
	}
	HsMoveSendSpawnOf(this, m_hs_move_kept_id);
}

void Client::HsMoveSendSpawnOf(Mob *m, bool kept_id)
{
	// `m`: this placeholder, or its pet made again at its arrival (made without a spawn packet: the placeholder's own
	// client keeps the pet's spawn when it kept its id, its attach resyncs it otherwise)
	auto app = new EQApplicationPacket();
	m->CreateSpawnPacket(app, m->IsNPC() ? m : nullptr); // as AddNPC and SendZoneInPackets make them
	app->priority = 6;
	size_t sent = 0;
	for (const auto &[id, other] : entity_list.GetClientList()) {
		if (!other) {
			continue;
		}
		rm::SpawnPeer peer;
		peer.self                   = other == this;
		peer.unattached_placeholder = other->HsMovePlaceholder() || other->IsPlaceholder();
		peer.same_move_seamless     = m_hs_arrived_move_id != 0 && other->HsArrivedMoveId() == m_hs_arrived_move_id;
		if (rm::SpawnGoesTo(peer, kept_id)) {
			other->QueuePacket(app, true, Client::CLIENT_CONNECTED);
			++sent;
		}
	}
	safe_delete(app);
	if (sent) {
		LogInfo("ZoneMove: the spawn of [{}] (entity [{}]) went to [{}] client(s) that zoned in while it was built",
			m->GetCleanName(), m->GetID(), sent);
	}
}

void Client::HsMoveCancelPlaceholder()
{
	m_hs_failover = false;
	m_hs_move_id    = 0;
	m_hs_move_build = false;
	if (m_buffered_stream) {
		m_buffered_stream->Expire(); // the stock lost-link branch: it logs out (saved, its lease released)
	}
}

void Client::HsRunForwardedInput(const rm::InputPacket &p)
{
	EQApplicationPacket app(static_cast<EmuOpcode>(p.opcode), reinterpret_cast<const unsigned char *>(p.bytes.data()),
		p.bytes.size());
	HandlePacket(&app);
}
