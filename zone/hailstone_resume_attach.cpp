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

// Same-host attach and the held link death (docs/server/client-resume.md 7.3 cases A1 and A2, 7.4, 7.5; slice
// C5-4b). The pure part is common/hailstone/resume_attach.h; the stream swap is S5-15's (zone/client_placeholder.cpp).

#include "zone/zone_move.h"
#include "zone/client.h"
#include "zone/zone_move.h"

#include "common/eq_packet.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone/resume_metrics.h"
#include "common/hailstone/resume_move.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "common/net/buffered_stream.h"
#include "common/rulesys.h"
#include "zone/dynamic_zone.h"
#include "zone/event_bus.h"
#include "zone/groups.h"
#include "zone/hailstone_resume_metrics.h"
#include "zone/hailstone_resume_offer.h"
#include "zone/merc.h"
#include "zone/zone_formulas.h"
#include "zone/zone_state.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "zone/zone_globals.h"

namespace hr = hs::resume;

namespace {

const char* HoldWhyName(Client::ResumeHoldWhy why)
{
	return why == Client::ResumeHoldWhy::Gm ? "#resync hold" : "stream lost";
}

uint64 SteadyMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

// When the client last sent anything, `since_recv_ms` ago (C5-8's silence start); 0 when unknown (-1).
uint64 LastRecvMs(uint64 now_ms, int64 since_recv_ms)
{
	if (since_recv_ms < 0) {
		return 0;
	}
	return now_ms > static_cast<uint64>(since_recv_ms) ? now_ms - static_cast<uint64>(since_recv_ms) : 0;
}

} // namespace

void Client::DropParkedStream()
{
	if (!m_parked_stream) {
		return;
	}
	m_parked_stream->Close();
	m_parked_stream->ReleaseFromUse();
	delete m_parked_stream;
	m_parked_stream = nullptr;
}

bool Client::HoldLinkDeadForResume(ResumeHoldWhy why, std::string* why_not)
{
	hr::HoldInputs in;
	in.rule_on       = RuleB(Zone, ResumeHoldLinkDead);
	in.has_cap       = HasHailstoneCap(HAILSTONE_CAP_RESUME);
	in.offered       = m_resume_offers.SentCount() > 0;
	in.has_session   = m_hailstone_session != 0;
	in.connected     = client_state == CLIENT_CONNECTED && !m_resume_held;
	in.buffered      = m_buffered_stream != nullptr;
	in.zoning        = bZoning;
	in.logging_out   = instalog;
	in.since_recv_ms = eqs ? eqs->MsSinceLastRecv() : -1;
	in.linkdead_ms   = static_cast<uint32>(std::max(0, RuleI(Zone, ClientLinkdeadMS)));
	const auto d     = hr::DecideHold(in);

	if (!d.Hold()) {
		if (why_not) {
			*why_not = hr::HoldRefusalName(d.refusal);
		}
		// the stock branch runs next; a client that never had resume is not worth a line
		if (in.has_cap || why == ResumeHoldWhy::Gm) {
			LogInfo(
				"Resume hold for [{}] ({}): not held, {}; the stock lost-link branch runs",
				GetCleanName(), HoldWhyName(why), hr::HoldRefusalName(d.refusal)
			);
		}
		return false;
	}

	// what other players see of a link death today (client_process.cpp's lost-link branch), and nothing else: no
	// OnDisconnect(true) (group, merc, raid, trade, EVENT_DISCONNECT), no LinkDead() group part
	EQStreamInterface* kept = HoldOnBuffer(0, why == ResumeHoldWhy::Gm); // the link-dead timer governs, not a wait
	if (kept) {
		DropParkedStream();
		m_parked_stream = kept;
	}
	m_resume_held = true;
	m_resume_silence_start_ms = LastRecvMs(SteadyMs(), in.since_recv_ms);
	HsResumeMetrics::Get().CountHold();
	linkdead_timer.Start(d.window_ms);
	AI_Start(CLIENT_LD_TIMEOUT);
	SendAppearancePacket(AppearanceType::Linkdead, 1);
	SetDynamicZoneMemberStatus(DynamicZoneMemberStatus::LinkDead);

	LogInfo(
		"Resume hold for [{}] ({}): held for [{}] ms (last heard [{}] ms ago, window [{}] ms); group [{}] merc [{}] "
		"raid [{}]; the group hears nothing unless the hold runs out",
		GetCleanName(), HoldWhyName(why), d.window_ms, in.since_recv_ms, in.linkdead_ms, GetGroup() ? "yes" : "no",
		GetMerc() ? "yes" : "no", entity_list.GetRaidByClient(this) ? "yes" : "no"
	);
	return true;
}

bool Client::ProcessResumeHold()
{
	if (!m_resume_held) {
		return false;
	}
	const bool due     = linkdead_timer.Check(false);
	const bool leaving = instalog || bZoning;
	if (!due && !leaving) {
		return false;
	}

	const size_t buffered = m_buffered_stream ? m_buffered_stream->BufferedPackets() : 0;
	m_resume_held = false;
	HsResumeMetrics::Get().CountHoldRanOut();
	LogInfo(
		"Resume hold for [{}] ran out ({}): no hello in the window; [{}] buffered packets dropped; the held lost-link "
		"steps run now (the group hears it), then the stock link-dead logout",
		GetCleanName(), due ? "the window ended" : (instalog ? "the player logged out" : "the player zoned"), buffered
	);

	// the held parts, in the stock order: LinkDead()'s group part, then OnDisconnect(true) (merc, raid, trade, auras,
	// EVENT_DISCONNECT, Disconnect()); the link-dead timer's stock logout (client_process.cpp) follows in this tick
	LinkDeadGroupPart();
	if (m_resume_hold_disconnect_for_test) {
		m_resume_hold_disconnect_for_test();
	}
	else {
		OnDisconnect(true);
	}
	DropParkedStream();
	linkdead_timer.Trigger();
	return true;
}

Client::ResumeAttachResult Client::AttachResume(
	EQStreamInterface* stream, hr::HelloCase kase, const std::function<std::vector<uint8>(uint32)>& accepted_for,
	uint32 hello_flags
)
{
	ResumeAttachResult out;
	const bool held = m_resume_held;
	// C5-8: the silence began at the client's last datagram: on the held stream (A2), or on the live one now (A1);
	// a hello sent on silence moves it to at least the offer's silence ago (the client heard nothing that long, even
	// when only the server-to-client direction was lost and its own datagrams kept arriving)
	const uint64 start_now      = SteadyMs();
	const uint64 last_recv      = held ? m_resume_silence_start_ms : LastRecvMs(start_now, eqs ? eqs->MsSinceLastRecv() : -1);
	const uint32 offered_silence = std::clamp<uint32>(
		static_cast<uint32>(std::max(0, RuleI(Zone, ResumeSilenceMS))), hr::kSilenceMinMs, hr::kSilenceMaxMs
	);
	const uint64 silence_start = hr::SilenceStartMs(start_now, last_recv, hello_flags, offered_silence);

	// the case the gate saw must still hold: the acceptor runs between two of this client's ticks, so it does
	if (kase == hr::HelloCase::A2Held && !held) {
		out.why_not = "no longer held";
		return out;
	}
	if (kase == hr::HelloCase::A1Connected && (held || m_buffered_stream || !Connected())) {
		out.why_not = "no longer on its own live stream";
		return out;
	}
	// C5-5: a seamless move's placeholder (case B), built and its forwarded input run (the acceptor checked)
	const bool move = kase == hr::HelloCase::Placeholder;
	if (move && (!HsMovePlaceholder() || m_hs_move_build)) {
		out.why_not = "not a seamless move's built placeholder";
		return out;
	}
	auto plan = move ? hr::move::PlanMoveAttach(false) : hr::PlanAttach(kase, false);
	if (move && m_hs_failover) {
		plan.accepted_flags = HAILSTONE_RESUME_ACCEPTED_FAILOVER;
		if (hs::zone_move_z::ReassignedArrival(CharacterID(), GetID())) {
			plan.accepted_flags |= HAILSTONE_RESUME_ACCEPTED_PLACED;
		}
		plan.resync_reason = HAILSTONE_RESYNC_REASON_FAILOVER;
		plan.resume_kind = hr::ResumeFailover;
		if (hs::zone_move_z::FreshArrival(CharacterID())) {
			plan.resume_kind = hr::ResumeFresh;
			plan.accepted_flags |= HAILSTONE_RESUME_ACCEPTED_FRESH | HAILSTONE_RESUME_ACCEPTED_PLACED;
		}
	}
	if (!plan.attach) {
		out.why_not = fmt::format("case {} is not a same-host attach", hr::HelloCaseName(kase));
		return out;
	}

	out.resync_id = hr::NextResyncId(m_resync_seq);
	const auto accepted = accepted_for ? accepted_for(out.resync_id) : std::vector<uint8>{};
	out.stream = AttachStream(stream, [&accepted](Client* c) {
		if (accepted.empty()) {
			return;
		}
		auto app = new EQApplicationPacket(OP_HailstoneResume, static_cast<uint32>(accepted.size()));
		std::memcpy(app->pBuffer, accepted.data(), accepted.size());
		c->FastQueuePacket(&app); // first on the new stream, before the buffer (7.5)
	});
	if (!out.stream.attached) {
		out.why_not = "the stream swap was refused (not connected, or the buffer closed)";
		return out;
	}
	out.attached = true;
	++m_resume_attaches;
	m_hs_failover = false;
	m_hs_move_id = 0; // (a move's placeholder is a player like any other from now on)

	if (held) {
		// undo the hold: the LD AI (AI_Stop sends the Linkdead appearance 0; IsLD must be false first, or it
		// disconnects), the link-dead timer, the expedition's status; and the parked stream (#resync hold), whose
		// client now has the new stream, as A1 closes the old one. A fear or charm that runs on keeps its AI, as the
		// spell fades do (spell_effects.cpp): the hold's AI_Start found the AI on, or the spell landed on the held
		// player and found the LD AI; that spell's fade hands control back
		m_resume_held = false;
		linkdead_timer.Disable();
		const bool feared  = FindType(SpellEffect::Fear);
		const bool charmed = FindType(SpellEffect::Charm);
		if (!feared && !charmed) {
			AI_Stop();
		}
		else {
			LogInfo(
				"Resume attach of [{}]: the AI stays on ({}): its fade hands control back", GetCleanName(),
				feared ? "feared" : "charmed"
			);
		}
		SetDynamicZoneMemberStatus(DynamicZoneMemberStatus::Online);
		DropParkedStream();
	}

	// zone state (zone-state.md 16.14, S5-16): a player a load held while it was away gets its record, its session blob
	// and its bots, mercs and pet back, before the bracket so the client's resync shows them
	hs::zone_state::ZoneAccess::PlayerArrived(this, hs::zone_state::Arrival::kResume);
	hs::zone_move_z::Arrived(this); // S5-17: what a move parked for this player and its companions

	// the bracket after the buffer (7.5): every scope, since what went to the dead stream was lost (10.1); a buffer
	// that overflowed makes no difference here, the scope is already everything. A planned move's (case B) is its
	// own scope (the client kept its world), every scope when the buffer overflowed
	const uint32 scope = hr::ResyncScopeFor(plan.resync_reason, out.stream.overflowed);
	// CR6 case D (S5-20): a fresh zone or a placed player gets its own spawn record inside the bracket
	out.resync            = SendResync(plan.resync_reason, scope, false,
		hr::ResyncCarriesOwnSpawn(plan.accepted_flags, scope));
	out.resync_id_matched = out.resync.resync_id == out.resync_id;
	if (out.resync.Sent() && silence_start) {
		const uint64 now     = SteadyMs();
		out.silence_ms       = now > silence_start ? now - silence_start : 0;
		HsResumeMetrics::Get().CountSilence(out.silence_ms);
	}
	if (!out.resync_id_matched) {
		LogError(
			"Resume attach of [{}]: accepted named resync [{}] but the bracket is [{}] ({})",
			GetCleanName(), out.resync_id, out.resync.resync_id, hr::ResyncRefusalName(out.resync.refusal)
		);
	}

	// a fresh offer, which also keeps the client on the refresh cycle (C5-3)
	const auto offer = HsResumeOffer::Send(this, hr::OfferWhy::Accepted);
	out.offer_sent    = offer.sent;
	out.offer_why_not = offer.why_not;

	// the zone-in's events do not run (7.4: no EVENT_ENTER_ZONE, no EVENT_CONNECT, no player.enter_zone): player.resume
	// is raised once instead
	const auto r = hs::RaiseHook(hs::HOOK_PLAYER_RESUME, this, nullptr, plan.resume_kind, hr::ResumeKindName(plan.resume_kind));
	LogInfo(
		"Resume event player.resume for [{}]: kind [{}] ({}), [{}]",
		GetCleanName(), plan.resume_kind, hr::ResumeKindName(plan.resume_kind), r.handled ? "handled" : "no handler"
	);
	return out;
}
