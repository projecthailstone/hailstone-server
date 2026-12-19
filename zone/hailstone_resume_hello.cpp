#include "zone/hailstone_resume_hello.h"
#include <cmath>
#include <algorithm>

#include "common/eq_packet.h"
#include "common/eq_stream_intf.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/hailstone_resume_metrics.h"
#include "zone/hailstone_resume_offer.h"
#include "zone/zone.h"
#include "zone/zone_move.h"
#include "zone/worldserver.h"
#include "common/hailstone/resume_move.h"
#include "common/servertalk.h"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <ctime>
#include <string>

#include "zone/zone_globals.h"

// The resume acceptor (docs/server/client-resume.md 5.4, 7.1, 7.3; slice C5-4a). See zone/hailstone_resume_hello.h.

namespace {

namespace hr = hs::resume;

uint64 NowMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

hr::HelloLimits Limits()
{
	hr::HelloLimits l;
	l.per_ip_per_s   = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeHelloPerIPPerS)));
	l.per_char_per_s = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeHelloPerCharPerS)));
	l.lifetime_s     = static_cast<uint32>(std::max(0, RuleI(Zone, ResumeTokenLifetimeS)));
	return l;
}

// 5.4 step 5 for a zone process before zone hosts: the zone booted in this process is the one it owns. There is no
// epoch yet (S5-13) and no load in the background (a zone boots inside the loop), so the answer is Owned or NotOwned,
// and the owner's endpoint is not known here. H5-5d's host endpoint widens this.
hr::HelloZoneAnswer ZoneHere(uint32 zone_id, uint16 instance_id)
{
	hr::HelloZoneAnswer a;
	if (!zone || !is_zone_loaded) {
		a.detail = "no zone runs in this process";
		return a;
	}
	if (zone->GetZoneID() != zone_id || zone->GetInstanceID() != instance_id) {
		a.detail = fmt::format(
			"the token is for zone {}/{}, this process runs {}/{}", zone_id, instance_id, zone->GetZoneID(),
			zone->GetInstanceID()
		);
		return a;
	}
	a.state = hr::HelloZone::Owned;
	return a;
}

// 5.4 step 6: the character's Client in this zone with the token's play session: a live one on its stream (A1), or
// one whose lost-link branch is held (A2, C5-4b). A Client that went link dead the stock way (Zone:ResumeHoldLinkDead
// off, or no offer yet) cannot take a stream back: reason 5.
hr::HelloCharAnswer CharacterHere(const HailstoneResumeToken& t)
{
	hr::HelloCharAnswer a;
	Client* c = entity_list.GetClientByCharID(t.character_id);
	if (!c) {
		// C5-5: a seamless move's arrival whose placeholder is not made yet (the zone has not run since the commit)
		const uint64 now = NowMs();
		const auto   h   = hs::zone_move_z::ForHello(t.character_id, t.session, now, now);
		if (h.known) {
			a.kase   = hr::HelloCase::Placeholder;
			a.detail = fmt::format("character {} arrives by a seamless move ({})", t.character_id, h.detail);
			return a;
		}
		a.detail = fmt::format("no client for character {} here", t.character_id);
		return a;
	}
	if (c->HailstoneSession() == 0 || c->HailstoneSession() != t.session) {
		a.detail = fmt::format(
			"[{}] is here in another play session ({} not the token's {})", c->GetCleanName(), c->HailstoneSession(),
			t.session
		);
		return a;
	}
	a.entity_id = c->GetID();
	if (c->ResumeHeld()) { // before IsPlaceholder: a held client is on a buffer too
		a.kase   = hr::HelloCase::A2Held;
		a.detail = fmt::format("[{}] entity {} (link death held)", c->GetCleanName(), c->GetID());
		return a;
	}
	if (c->IsPlaceholder()) {
		a.kase   = hr::HelloCase::Placeholder;
		a.detail = fmt::format("[{}] entity {} (a placeholder)", c->GetCleanName(), c->GetID());
		return a;
	}
	if (c->GetBufferedStream()) {
		a.detail = fmt::format("[{}] is a placeholder whose wait ran out", c->GetCleanName());
		return a;
	}
	if (c->IsLD()) {
		a.detail = fmt::format("[{}] went link dead (the stock lost-link branch ran)", c->GetCleanName());
		return a;
	}
	if (!c->Connected()) {
		a.detail = fmt::format("[{}] is not connected (zoning, kicked or leaving)", c->GetCleanName());
		return a;
	}
	a.kase   = hr::HelloCase::A1Connected;
	a.detail = fmt::format("[{}] entity {} on its stream", c->GetCleanName(), c->GetID());
	return a;
}

void Queue(EQStreamInterface* stream, const std::vector<uint8>& bytes)
{
	if (bytes.empty()) {
		return;
	}
	auto app = new EQApplicationPacket(OP_HailstoneResume, static_cast<uint32>(bytes.size()));
	std::memcpy(app->pBuffer, bytes.data(), bytes.size());
	stream->FastQueuePacket(&app);
}

} // namespace

bool HsResumeAcceptor::Route(EQStreamInterface* stream, std::string_view patch)
{
	return m_streams.Route(stream, patch, NowMs());
}

void HsResumeAcceptor::AddRelayed(EQStreamInterface* stream)
{
	if (!stream) {
		return;
	}
	LogInfo("Resume stream from [{}] relayed by the host's resume endpoint", hr::HelloStreams::Where(stream));
	m_streams.Add(stream, NowMs());
}

hr::HelloDecision HsResumeAcceptor::Answer(EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms)
{
	const uint32 now_s = static_cast<uint32>(std::time(nullptr));
	m_last_taken = false;
	auto         d     = m_gate.Check(
		data, size, stream->GetRemoteIP(), now_ms, now_s, HsResumeOffer::KeyRingNow(), Limits(), ZoneHere,
		CharacterHere
	);
	const auto& t = d.token;
	auto&       metrics = HsResumeMetrics::Get();
	if (d.verdict == hr::HelloVerdict::Drop) {
		metrics.CountHelloDropped();
	}
	else {
		metrics.CountHello(d.hello.flags);
	}

	// C5-5: a seamless move's placeholder (case B): attached when built and its input up to the fence has run;
	// held until then (the stream is ours meanwhile), or refused 4 (loading) when it waited too long
	if (d.verdict == hr::HelloVerdict::Ready && d.kase == hr::HelloCase::Placeholder) {
		const auto h = hs::zone_move_z::ForHello(t.character_id, t.session, now_ms, now_ms);
		if (!h.known) {
			m_gate.Undo(d);
			d.verdict = hr::HelloVerdict::Refused;
			d.reason = HAILSTONE_RESUME_REFUSED_LOADING;
			d.retry_ms = 500;
			d.detail = "placeholder not registered";
		} else {
			if (h.step == hr::move::ArrivalGate::HelloStep::Wait) {
				m_holds.push_back(HelloHold{stream, d, now_ms});
				m_last_taken = true;
				LogInfo(
					"Resume hello from [{}] attempt [{}] flags [{:#x}]: held for its placeholder ({}); character [{}] "
					"session [{}] generation [{}]", hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags,
					h.detail, t.character_id, t.session, t.generation
				);
				return d;
			}
			if (h.step == hr::move::ArrivalGate::HelloStep::Attach) {
				if (AttachMove(stream, d, now_ms, now_ms)) {
					m_last_taken = true;
					return d;
				}
			}
			else if (h.step == hr::move::ArrivalGate::HelloStep::Over) {
				// the placeholder failed for good (or was cancelled): refused 5 with no retry, the client takes its
				// fallback now instead of retrying until the arrival is forgotten (the floor stays raised)
				const auto r = hr::move::RefusalFor(h.step);
				d.verdict  = hr::HelloVerdict::Refused;
				d.reason   = r.reason;
				d.retry_ms = r.retry_ms;
				d.detail   = fmt::format("{}; no placeholder: {}", d.detail, h.detail);
			}
			else {
				m_gate.Undo(d);
				const auto r = hr::move::RefusalFor(h.step);
				d.verdict  = hr::HelloVerdict::Refused;
				d.reason   = r.reason;
				d.retry_ms = r.retry_ms;
				d.detail   = fmt::format("{}; no placeholder in time: {}", d.detail, h.detail);
			}
		}
	}

	// C5-4b: a same-host case attaches the stream to the player's Client and answers with the burst of 7.5; the
	// Client owns the stream from then on (Taken)
	if (d.verdict == hr::HelloVerdict::Ready && hr::PlanAttach(d.kase, false).attach) {
		Client* c = entity_list.GetClientByID(static_cast<uint16>(d.entity_id));
		if (c && c->CharacterID() == t.character_id) {
			const auto a = c->AttachResume(stream, d.kase, [&d](uint32 resync_id) {
				return hr::EncodeHelloAnswer(d, resync_id);
			}, d.hello.flags);
			if (a.attached) {
				m_last_taken = true;
				metrics.CountAccepted(static_cast<uint8>(d.kase));
				LogInfo(
					"Resume hello from [{}] attempt [{}] flags [{:#x}]: attached case [{}] {}; character [{}] session [{}] "
					"zone [{}/{}] entity [{}] generation [{}] floor now [{}] key [{}] ip count [{}]; accepted resync [{}], "
					"buffer [{}] packets delivered [{}] dropped{}; resync [{}] scope [{:#x}] [{}] spawn records hash [{}]{}; "
					"offer [{}]; zone-in skipped (no EVENT_ENTER_ZONE, EVENT_CONNECT); attaches [{}]; resync bytes [{}] silence to "
					"resync end [{}] ms",
					hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags, hr::HelloCaseName(d.kase), d.detail,
					t.character_id, t.session, t.zone_id, t.instance_id, d.entity_id, t.generation, d.floor, t.key_id,
					d.ip_count, a.resync_id, a.stream.flushed_packets, a.stream.dropped_packets,
					a.stream.overflowed ? " (overflowed)" : "", a.resync.resync_id, a.resync.scope, a.resync.spawns,
					a.resync.id_hash, a.resync_id_matched ? "" : " (NOT the id accepted named)",
					a.offer_sent ? "sent" : "not sent: " + a.offer_why_not, c->ResumeAttaches(), a.resync.bytes, a.silence_ms
				);
				return d;
			}
			// the case changed between the gate and here: the client takes the stock link-death path (reason 5)
			d.verdict  = hr::HelloVerdict::Refused;
			d.reason   = HAILSTONE_RESUME_REFUSED_NOT_HERE;
			d.retry_ms = 0;
			d.detail   = fmt::format("{}; attach refused: {}", d.detail, a.why_not);
		}
		else {
			d.verdict  = hr::HelloVerdict::Refused;
			d.reason   = HAILSTONE_RESUME_REFUSED_NOT_HERE;
			d.retry_ms = 0;
			d.detail   = fmt::format("{}; entity {} is gone", d.detail, d.entity_id);
		}
	}

	Queue(stream, hr::EncodeHelloAnswer(d));

	switch (d.verdict) {
		case hr::HelloVerdict::Drop:
			LogInfo("Resume hello from [{}]: dropped at step 1, no answer: {}", hr::HelloStreams::Where(stream), d.detail);
			break;
		case hr::HelloVerdict::Refused:
			metrics.CountRefused(d.reason);
			LogInfo(
				"Resume hello from [{}] attempt [{}] flags [{:#x}]: refused [{}] ({}) at step [{}] retry [{}]{}: {}{}",
				hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags, d.reason, hr::ResumeRefusalName(d.reason), d.step,
				d.retry_ms,
				d.target ? fmt::format(" owner [{}:{}]", d.target->host, d.target->port) : std::string(),
				d.detail,
				d.token_verified ? fmt::format(
					"; character [{}] session [{}] zone [{}/{}] generation [{}] ip count [{}]", t.character_id,
					t.session, t.zone_id, t.instance_id, t.generation, d.ip_count
				) : fmt::format("; ip count [{}]", d.ip_count)
			);
			break;
		case hr::HelloVerdict::Ready:
			metrics.CountAccepted(static_cast<uint8>(d.kase));
			// a placeholder (B, C): bound by C5-5 and C5-6; until then `accepted` with resync 0 and nothing attached
			LogInfo(
				"Resume hello from [{}] attempt [{}] flags [{:#x}]: accepted-ready case [{}] {}; character [{}] session "
				"[{}] zone [{}/{}] entity [{}] generation [{}] floor now [{}] key [{}] ip count [{}] (placeholders are "
				"bound from C5-5)",
				hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags, hr::HelloCaseName(d.kase), d.detail, t.character_id,
				t.session, t.zone_id, t.instance_id, d.entity_id, t.generation, d.floor, t.key_id, d.ip_count
			);
			break;
		case hr::HelloVerdict::Routed: // the host endpoint's verdict (HelloGate::Route); Check never gives it
			break;
	}
	return d;
}

void HsResumeAcceptor::Process()
{
	m_streams.Process(NowMs(), [this](EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms) {
		Answer(stream, data, size, now_ms);
		return m_last_taken; // attached (the Client owns the stream now), or held here (m_holds)
	});
	if (!m_holds.empty()) {
		ProcessHolds();
	}
}

HsResumeAcceptor::~HsResumeAcceptor()
{
	for (auto& h : m_holds) {
		delete h.stream; // (at exit: not closed, as HelloStreams does)
	}
}

bool HsResumeAcceptor::AttachMove(EQStreamInterface* stream, hr::HelloDecision& d, uint64 held_ms, uint64 now_ms)
{
	const auto& t = d.token;
	Client*     c = entity_list.GetClientByCharID(t.character_id);
	std::string why;
	if (!c || !c->HsMovePlaceholder() || c->HsMoveBuilding()) {
		why = "its placeholder is not built";
	}
	else if (c->HailstoneSession() != t.session) {
		why = "its placeholder is of another play session";
	}
	if (why.empty()) {
		const uint32 move_id = c->HsMoveId();
		d.failover = move_id == 0;
		uint32 saved = 0;
		const bool fresh = d.failover && hs::zone_move_z::FreshArrival(t.character_id, &saved);
		if (fresh) {
			d.kase = hr::HelloCase::FreshLoad;
			const auto& h = d.hello;
			const auto now = static_cast<uint32>(std::time(nullptr));
			const auto elapsed = saved && saved < now ? std::min<uint32>(60, now - saved) : 0;
			const float budget = elapsed * std::clamp(c->GetRunspeed() * 0.1f, 0.0f, 30.0f);
			const float x = h.x - c->GetX(), y = h.y - c->GetY(), z = h.z - c->GetZ();
			if (budget > 0 && x*x + y*y + z*z <= budget*budget && std::isfinite(h.heading)) {
				c->SetPosition(h.x, h.y, h.z);
				c->SetHeading(h.heading);
			}
		}
		d.entity_id = c->GetID();
		d.placed = d.failover && hs::zone_move_z::ReassignedArrival(t.character_id, c->GetID());
		const auto a = c->AttachResume(stream, hr::HelloCase::Placeholder, [&d](uint32 resync_id) {
			return hr::EncodeHelloAnswer(d, resync_id);
		}, d.hello.flags);
		if (a.attached) {
			const uint64 held = now_ms - held_ms;
			HsResumeMetrics::Get().CountAccepted(static_cast<uint8>(hr::HelloCase::Placeholder));
			hs::zone_move_z::MoveAttached(c, held);
			// world's client list follows the client here (the placeholder's UpdateWho moved it); the line there says so
			ServerPacket pack(ServerOP_HailstoneResumed, sizeof(ServerHailstoneResumed_Struct));
			auto* r = reinterpret_cast<ServerHailstoneResumed_Struct*>(pack.pBuffer);
			r->character_id = t.character_id;
			r->zone_id      = zone ? zone->GetZoneID() : 0;
			r->instance_id  = zone ? static_cast<uint16>(zone->GetInstanceID()) : 0;
			r->kind         = fresh ? hr::ResumeFresh : d.failover ? hr::ResumeFailover : hr::ResumeMove;
			r->session      = t.session;
			r->resume_ms    = static_cast<uint32>(a.silence_ms);
			strn0cpy(r->character, c->GetName(), sizeof(r->character));
			worldserver.SendPacket(&pack);
			// the line the live test reads (utils/hailstone_resume/smoke/move.sh)
			LogInfo(
				"Resume hello from [{}] attempt [{}] flags [{:#x}]: attached case [{}] {} [{}]; character [{}] "
				"session [{}] zone [{}/{}] entity [{}] generation [{}] floor now [{}] key [{}]; held [{}] ms; accepted "
				"resync [{}], buffer [{}] packets delivered [{}] dropped{}; resync [{}] scope [{:#x}] [{}] spawn records "
				"hash [{}]{}; offer [{}]; zone-in skipped (no EVENT_ENTER_ZONE, EVENT_CONNECT); resync bytes [{}] silence "
				"to resync end [{}] ms",
				hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags, fresh ? "D" : d.failover ? "C" : "B",
				d.failover ? "takeover" : "seamless move", move_id, t.character_id, t.session,
				t.zone_id, t.instance_id, d.entity_id, t.generation, d.floor, t.key_id, held, a.resync_id,
				a.stream.flushed_packets, a.stream.dropped_packets, a.stream.overflowed ? " (overflowed)" : "",
				a.resync.resync_id, a.resync.scope, a.resync.spawns, a.resync.id_hash,
				a.resync_id_matched ? "" : " (NOT the id accepted named)",
				a.offer_sent ? "sent" : "not sent: " + a.offer_why_not, a.resync.bytes, a.silence_ms
			);
			return true;
		}
		why = "attach refused: " + a.why_not;
	}
	m_gate.Undo(d);
	d.verdict  = hr::HelloVerdict::Refused;
	d.reason   = HAILSTONE_RESUME_REFUSED_LOADING;
	d.retry_ms = 500;
	d.detail   = fmt::format("{}; {}", d.detail, why);
	return false;
}

void HsResumeAcceptor::RefuseHeld(
	EQStreamInterface* stream, hr::HelloDecision& d, const std::string& why, uint64 now_ms, bool over
)
{
	if (d.verdict == hr::HelloVerdict::Ready) {
		const auto r = hr::move::RefusalFor(
			over ? hr::move::ArrivalGate::HelloStep::Over : hr::move::ArrivalGate::HelloStep::GiveUp
		);
		if (!over) {
			m_gate.Undo(d); // (a retry of the same generation is let in again)
		}
		d.verdict  = hr::HelloVerdict::Refused;
		d.reason   = r.reason;
		d.retry_ms = r.retry_ms;
		d.detail   = fmt::format("{}; {}", d.detail, why);
	}
	Queue(stream, hr::EncodeHelloAnswer(d));
	HsResumeMetrics::Get().CountRefused(d.reason);
	LogInfo(
		"Resume hello from [{}] attempt [{}] flags [{:#x}]: refused [{}] ({}) retry [{}] after its hold: {}",
		hr::HelloStreams::Where(stream), d.hello.attempt, d.hello.flags, d.reason, hr::ResumeRefusalName(d.reason),
		d.retry_ms, d.detail
	);
	m_streams.AddAnswered(stream, now_ms); // closed after the linger, as any answered stream
}

void HsResumeAcceptor::ProcessHolds()
{
	std::vector<HelloHold> holds;
	holds.swap(m_holds);
	for (auto& h : holds) {
		// Earlier attaches can spend seconds sending resyncs during a large
		// takeover. Check each remaining stream against its own deadline.
		const uint64 now_ms = NowMs();
		const auto& t = h.d.token;
		if (h.stream->CheckState(CLOSED)) {
			m_gate.Undo(h.d);
			LogInfo("Resume hello from [{}]: its stream closed while held for its placeholder (character [{}])",
				hr::HelloStreams::Where(h.stream), t.character_id);
			h.stream->ReleaseFromUse();
			delete h.stream;
			continue;
		}
		const auto step = hs::zone_move_z::ForHello(t.character_id, t.session, h.held_ms, now_ms);
		if (!step.known) {
			RefuseHeld(h.stream, h.d, "its seamless arrival is over", now_ms);
			continue;
		}
		if (step.step == hr::move::ArrivalGate::HelloStep::Over) {
			RefuseHeld(h.stream, h.d, "no placeholder: " + step.detail, now_ms, true);
			continue;
		}
		if (now_ms - h.held_ms >= hr::move::kHelloHoldMaxMs + 1000 ||
			step.step == hr::move::ArrivalGate::HelloStep::GiveUp) {
			RefuseHeld(h.stream, h.d, "no placeholder in time: " + step.detail, now_ms);
			continue;
		}
		if (step.step == hr::move::ArrivalGate::HelloStep::Wait) {
			m_holds.push_back(h);
			continue;
		}
		if (!AttachMove(h.stream, h.d, h.held_ms, now_ms)) {
			RefuseHeld(h.stream, h.d, "", now_ms);
		}
	}
}
