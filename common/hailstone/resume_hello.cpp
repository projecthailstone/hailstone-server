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
#include "common/hailstone/resume_hello.h"

#include "common/emu_opcodes.h"
#include "common/eq_packet.h"
#include "common/eq_stream_intf.h"
#include "common/eqemu_logsys.h"
#include "common/patches/patches.h"
#include "fmt/format.h"

#include <algorithm>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif
#include <cstring>

// The resume hello's checks (docs/server/client-resume.md 5.4; slice C5-4a). See resume_hello.h.

namespace hs::resume {

void HelloGate::NewWindow(uint64 now_ms, uint32 now_s)
{
	const uint64 second = now_ms / 1000;
	if (second != m_second) {
		// fixed one-second windows: every count from an older second is stale
		m_second = second;
		m_ip_counts.clear();
		m_char_counts.clear();
	}
	if (now_s != m_floors_pruned_s) {
		m_floors_pruned_s = now_s;
		for (auto it = m_floors.begin(); it != m_floors.end();) {
			it = it->second.until_s < now_s ? m_floors.erase(it) : std::next(it);
		}
	}
}

void HelloGate::Undo(const HelloDecision& d)
{
	if (d.verdict != HelloVerdict::Ready || !d.token_verified) {
		return;
	}
	auto it = m_floors.find(d.token.character_id);
	if (it == m_floors.end() || it->second.floor != d.floor) {
		return; // forgotten, or a later hello moved it
	}
	if (d.floor_before == 0) {
		m_floors.erase(it);
		return;
	}
	it->second.floor = d.floor_before;
}

uint32 HelloGate::Floor(uint32 character_id, uint32 now_s) const
{
	const auto it = m_floors.find(character_id);
	return it == m_floors.end() || it->second.until_s < now_s ? 0 : it->second.floor;
}

bool HelloGate::ToZone(
	HelloDecision& d, const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
	const HelloLimits& limits, const ZoneFn& zone
)
{
	const auto refuse = [&](uint8 step, uint16 reason, uint16 retry_ms, std::string detail) {
		d.verdict  = HelloVerdict::Refused;
		d.step     = step;
		d.reason   = reason;
		d.retry_ms = retry_ms;
		d.detail   = std::move(detail);
		return true;
	};

	// 1. size 136, magic, format: anything else was not a client of ours, and strangers get no answer
	if (ClassifyRequest(data, size) != RequestClass::Hello) {
		d.verdict = HelloVerdict::Drop;
		d.step    = 1;
		d.detail  = "not a resume hello (" + std::to_string(size) + " bytes)";
		return true;
	}
	std::memcpy(&d.hello, data, sizeof(d.hello));

	NewWindow(now_ms, now_s);

	// 2. the flood guard per source address, before any MAC work. Set high on purpose (a household, a CGNAT address or
	//    the owner's LAN puts a whole zone's clients behind one address, and they all say hello in the same second
	//    after a takeover); the HMAC is cheap enough that this only stops floods.
	d.ip_count = ++m_ip_counts[ip];
	if (limits.per_ip_per_s != 0 && d.ip_count > limits.per_ip_per_s) {
		return refuse(
			2, HAILSTONE_RESUME_REFUSED_RATE_LIMITED, kHelloRetryIpMs,
			"more than " + std::to_string(limits.per_ip_per_s) + " hellos from this address this second"
		);
	}

	// 3. the token: magic, format, a known key, the MAC (constant time). Nothing unverified gets past here.
	HailstoneResumeToken token{};
	d.token_status = ring ? VerifyToken(d.hello.token, sizeof(d.hello.token), *ring, now_s, &token)
	                      : TokenStatus::UnknownKey;
	if (d.token_status != TokenStatus::Ok && d.token_status != TokenStatus::Expired) {
		return refuse(
			3, HAILSTONE_RESUME_REFUSED_BAD_TOKEN, 0,
			ring ? std::string("token ") + TokenStatusName(d.token_status) : std::string("no resume key here")
		);
	}
	d.token          = token;
	d.token_verified = true;

	// 4. per character (a genuine character id now), then the expiry
	d.char_count = ++m_char_counts[token.character_id];
	if (limits.per_char_per_s != 0 && d.char_count > limits.per_char_per_s) {
		return refuse(
			4, HAILSTONE_RESUME_REFUSED_RATE_LIMITED, kHelloRetryCharMs,
			"more than " + std::to_string(limits.per_char_per_s) + " hellos for this character this second"
		);
	}
	if (d.token_status == TokenStatus::Expired) {
		return refuse(
			4, HAILSTONE_RESUME_REFUSED_EXPIRED, 0,
			"token expired at " + std::to_string(token.expires_at) + ", now " + std::to_string(now_s)
		);
	}

	// 5. the zone runs here and this host owns it, or it is being loaded here
	const HelloZoneAnswer z = zone ? zone(token.zone_id, token.instance_id) : HelloZoneAnswer{};
	if (z.state == HelloZone::Loading) {
		return refuse(5, HAILSTONE_RESUME_REFUSED_LOADING, kHelloRetryLoadingMs, z.detail.empty() ? "loading" : z.detail);
	}
	if (z.state != HelloZone::Owned) {
		if (z.owner && ValidTarget(*z.owner)) {
			d.target = z.owner;
		}
		return refuse(5, HAILSTONE_RESUME_REFUSED_NOT_OWNER, 0, z.detail.empty() ? "not owned here" : z.detail);
	}
	d.detail = z.detail;
	return false;
}

HelloDecision HelloGate::Route(
	const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
	const HelloLimits& limits, const ZoneFn& zone
)
{
	HelloDecision d;
	if (!ToZone(d, data, size, ip, now_ms, now_s, ring, limits, zone)) {
		d.verdict = HelloVerdict::Routed;
		d.step    = 6;
	}
	return d;
}

HelloDecision HelloGate::Check(
	const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
	const HelloLimits& limits, const ZoneFn& zone, const CharFn& character
)
{
	HelloDecision d;
	const auto refuse = [&](uint8 step, uint16 reason, uint16 retry_ms, std::string detail) {
		d.verdict  = HelloVerdict::Refused;
		d.step     = step;
		d.reason   = reason;
		d.retry_ms = retry_ms;
		d.detail   = std::move(detail);
		return d;
	};
	if (ToZone(d, data, size, ip, now_ms, now_s, ring, limits, zone)) {
		return d;
	}
	const HailstoneResumeToken& token = d.token;

	// 6. a Client (or placeholder, or a fresh load) for this character and session
	const HelloCharAnswer c = character ? character(token) : HelloCharAnswer{};
	d.kase      = c.kase;
	d.entity_id = c.entity_id;
	if (c.kase == HelloCase::None) {
		return refuse(6, HAILSTONE_RESUME_REFUSED_NOT_HERE, 0, c.detail.empty() ? "character not here" : c.detail);
	}

	// 7. never an older generation than one already accepted (a replayed or superseded token)
	auto& f = m_floors[token.character_id];
	if (f.until_s < now_s) {
		f = Floor_{};
	}
	if (token.generation < f.floor) {
		d.floor = f.floor;
		return refuse(
			7, HAILSTONE_RESUME_REFUSED_SUPERSEDED, 0,
			"generation " + std::to_string(token.generation) + " below the floor " + std::to_string(f.floor)
		);
	}
	d.floor_before = f.floor;
	f.floor = token.generation + 1;
	// a token of a lower generation was issued no later than this one, so it has expired by the later of this
	// token's expiry and now + lifetime; the slack covers clocks a little apart between hosts
	f.until_s = std::max(token.expires_at, now_s + limits.lifetime_s) + kFloorSlackS;
	d.floor   = f.floor;

	d.verdict = HelloVerdict::Ready;
	d.step    = 8;
	d.detail  = c.detail;
	return d;
}

std::vector<uint8> EncodeHelloAnswer(const HelloDecision& d, uint32 resync_id)
{
	switch (d.verdict) {
		case HelloVerdict::Refused: {
			HailstoneResumeRefused r{};
			r.reason   = d.reason;
			r.retry_ms = d.retry_ms;
			return EncodeRefused(r, d.target);
		}
		case HelloVerdict::Ready: {
			HailstoneResumeAccepted a{};
			if (d.kase == HelloCase::A1Connected || d.kase == HelloCase::A2Held) {
				a.flags |= HAILSTONE_RESUME_ACCEPTED_SAME_HOST;
			}
			if (d.failover) {
				a.flags |= HAILSTONE_RESUME_ACCEPTED_FAILOVER;
			}
			if (d.placed) {
				a.flags |= HAILSTONE_RESUME_ACCEPTED_PLACED;
			}
			if (d.kase == HelloCase::FreshLoad) {
				a.flags |= HAILSTONE_RESUME_ACCEPTED_FRESH | HAILSTONE_RESUME_ACCEPTED_PLACED;
			}
			a.player_id = d.entity_id;
			a.resync_id = resync_id;
			return EncodeAccepted(a);
		}
		case HelloVerdict::Drop:
		default:
			return {};
	}
}

const char* HelloCaseName(HelloCase kase)
{
	switch (kase) {
		case HelloCase::None:        return "none";
		case HelloCase::A1Connected: return "A1";
		case HelloCase::A2Held:      return "A2";
		case HelloCase::Placeholder: return "placeholder";
		case HelloCase::FreshLoad:   return "D";
	}
	return "?";
}

const char* HelloVerdictName(HelloVerdict verdict)
{
	switch (verdict) {
		case HelloVerdict::Drop:    return "dropped";
		case HelloVerdict::Refused: return "refused";
		case HelloVerdict::Ready:   return "ready";
		case HelloVerdict::Routed:  return "routed";
	}
	return "?";
}

const char* ResumeRefusalName(uint16 reason)
{
	switch (reason) {
		case HAILSTONE_RESUME_REFUSED_BAD_TOKEN:      return "bad token";
		case HAILSTONE_RESUME_REFUSED_EXPIRED:        return "expired";
		case HAILSTONE_RESUME_REFUSED_NOT_OWNER:      return "not owner";
		case HAILSTONE_RESUME_REFUSED_LOADING:        return "loading";
		case HAILSTONE_RESUME_REFUSED_NOT_HERE:       return "character not here";
		case HAILSTONE_RESUME_REFUSED_SUPERSEDED:     return "superseded";
		case HAILSTONE_RESUME_REFUSED_RATE_LIMITED:   return "rate limited";
		case HAILSTONE_RESUME_REFUSED_UNKNOWN_FORMAT: return "unknown format or kind";
	}
	return "?";
}

HelloStreams::~HelloStreams()
{
	for (auto& h : m_streams) {
		delete h.stream;
	}
	m_streams.clear();
}

void HelloStreams::CloseAndDelete(EQStreamInterface* stream)
{
	stream->Close();
	stream->ReleaseFromUse();
	delete stream;
}

std::string HelloStreams::Where(EQStreamInterface* stream)
{
	return fmt::format("{}:{}", stream->GetRemoteAddr(), ntohs(stream->GetRemotePort()));
}

bool HelloStreams::Route(EQStreamInterface* stream, std::string_view patch, uint64 now_ms)
{
	if (!stream || !IsResumePatch(patch)) {
		return false;
	}
	Add(stream, now_ms);
	return true;
}

void HelloStreams::Add(EQStreamInterface* stream, uint64 now_ms)
{
	if (!stream) {
		return;
	}
	Held_ h;
	h.stream   = stream;
	h.close_at = now_ms + kHelloWaitMs;
	m_streams.push_back(h);
}

void HelloStreams::AddAnswered(EQStreamInterface* stream, uint64 now_ms)
{
	if (!stream) {
		return;
	}
	Held_ h;
	h.stream   = stream;
	h.answered = true;
	h.close_at = now_ms + kAnswerLingerMs;
	m_streams.push_back(h);
}

void HelloStreams::Process(uint64 now_ms, const AnswerFn& answer)
{
	for (auto it = m_streams.begin(); it != m_streams.end();) {
		auto&      h     = *it;
		const bool up    = h.stream->CheckState(ESTABLISHED);
		bool       taken = false;
		if (up) {
			// the hello is the first packet the signature matched; an ack may come before it. After a refusal nothing
			// on this stream is read; a stream the answer took (attached, C5-4b) keeps what follows the hello
			while (EQApplicationPacket* p = h.stream->PopPacket()) {
				if (!h.answered && p->GetOpcode() == OP_HailstoneResumeRequest) {
					taken = answer && answer(h.stream, p->pBuffer, p->size, now_ms);
					delete p;
					if (taken) {
						break;
					}
					h.answered = true;
					h.close_at = now_ms + kAnswerLingerMs;
					continue;
				}
				delete p;
			}
		}
		if (taken) {
			++m_taken; // a Client owns it now: not closed, not deleted here
			it = m_streams.erase(it);
			continue;
		}
		if (!up || now_ms >= h.close_at) {
			if (!h.answered) {
				LogInfo(
					"Resume stream from [{}] closed without a hello ({})", Where(h.stream),
					up ? "none within the wait" : "the far end went"
				);
			}
			CloseAndDelete(h.stream);
			it = m_streams.erase(it);
			continue;
		}
		++it;
	}
}

} // namespace hs::resume
