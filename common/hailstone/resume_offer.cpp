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
#include "common/hailstone/resume_offer.h"

#include <algorithm>
#include <cstring>

#include <fmt/format.h>

namespace hs::resume {

namespace {

template <typename T>
T Clamp(long long v, long long lo, long long hi)
{
	return static_cast<T>(std::clamp(v, lo, hi));
}

} // namespace

OfferSettings MakeOfferSettings(int silence_ms, int linkdead_ms, int refresh_s, int lifetime_s, int keepalive_ms)
{
	OfferSettings s;
	s.silence_ms = Clamp<uint16>(silence_ms, kSilenceMinMs, kSilenceMaxMs);
	s.window_s   = Clamp<uint16>(static_cast<long long>(linkdead_ms) / 1000, 1, 65535);
	s.refresh_s  = Clamp<uint16>(refresh_s, kRefreshMinS, kRefreshMaxS);
	s.lifetime_s = Clamp<uint32>(lifetime_s, kLifetimeMinS, kLifetimeMaxS);

	const uint32 keepalive = Clamp<uint32>(keepalive_ms, kKeepaliveMinMs, kKeepaliveMaxMs);
	const uint32 cap       = s.silence_ms / 2u;
	s.keepalive_capped     = keepalive > cap;
	s.keepalive_ms         = std::min(keepalive, cap);
	return s;
}

std::string OfferSettingsWarning(const OfferSettings& s)
{
	if (s.lifetime_s < static_cast<uint32>(s.refresh_s) + s.window_s) {
		return fmt::format(
			"Zone:ResumeTokenLifetimeS {} is less than Zone:ResumeRefreshS {} plus the resume window {} s: a client "
			"that goes silent just before a refresh can hold a token that expires inside its window",
			s.lifetime_s, s.refresh_s, s.window_s
		);
	}
	return {};
}

std::optional<Target> OwnerTarget(bool local, const std::string& local_address, const std::string& world_address, uint16 port)
{
	const std::string& first  = local ? local_address : world_address;
	const std::string& second = local ? world_address : local_address;
	Target t;
	t.role = HAILSTONE_RESUME_ROLE_OWNER;
	t.port = port;
	t.host = !first.empty() ? first : second;
	if (port == 0 || !ValidTarget(t)) {
		return std::nullopt;
	}
	return t;
}

const char* OfferBuildName(OfferBuild b)
{
	switch (b) {
		case OfferBuild::Ok:        return "ok";
		case OfferBuild::NoSession: return "no session or character";
		case OfferBuild::NoKey:     return "no resume key";
		case OfferBuild::BadTarget: return "no valid target";
	}
	return "?";
}

OfferBuild BuildOffer(
	const OfferIdentity& who, uint32 generation, const OfferSettings& settings, const KeyRing& ring, uint32 now_s,
	const std::vector<Target>& targets, std::vector<uint8>& out, HailstoneResumeToken* token
)
{
	out.clear();
	if (who.session == 0 || who.character_id == 0) {
		return OfferBuild::NoSession;
	}
	if (!ring.current) {
		return OfferBuild::NoKey;
	}
	if (targets.empty() || targets.size() > HAILSTONE_RESUME_TARGETS_MAX ||
		!std::all_of(targets.begin(), targets.end(), [](const Target& t) { return ValidTarget(t); })) {
		return OfferBuild::BadTarget;
	}

	HailstoneResumeToken t{};
	t.flags        = 0;
	t.session      = who.session;
	t.character_id = who.character_id;
	t.account_id   = who.account_id;
	t.zone_id      = who.zone_id;
	t.instance_id  = who.instance_id;
	t.entity_id    = who.entity_id;
	t.generation   = generation;
	t.caps         = who.caps;
	t.protocol     = who.protocol;
	t.issuer       = who.issuer;
	if (!IssueToken(t, ring, now_s, settings.lifetime_s)) {
		return OfferBuild::NoKey;
	}

	HailstoneResumeOffer o{};
	o.flags      = 0;
	o.silence_ms = settings.silence_ms;
	o.window_s   = settings.window_s;
	o.refresh_s  = settings.refresh_s;
	std::memcpy(o.token, &t, sizeof(t));
	out = EncodeOffer(o, targets);
	if (out.empty()) {
		return OfferBuild::BadTarget;
	}
	if (token) {
		*token = t;
	}
	return OfferBuild::Ok;
}

const char* OfferWhyName(OfferWhy why)
{
	switch (why) {
		case OfferWhy::ZoneIn:        return "zone-in";
		case OfferWhy::Refresh:       return "refresh";
		case OfferWhy::BackupChanged: return "backup changed";
		case OfferWhy::Accepted:      return "accepted";
		case OfferWhy::Gm:            return "gm";
	}
	return "?";
}

void OfferSchedule::Arm()
{
	m_armed       = true;
	m_pending     = OfferWhy::ZoneIn;
	m_retry_at_ms = 0;
}

void OfferSchedule::Disarm()
{
	m_armed   = false;
	m_pending.reset();
}

void OfferSchedule::Request(OfferWhy why)
{
	if (!m_armed) {
		return;
	}
	// A zone-in offer not yet sent stays the reason: it is the first the client hears.
	if (!m_pending || *m_pending != OfferWhy::ZoneIn) {
		m_pending = why;
	}
	m_retry_at_ms = 0;
}

std::optional<OfferWhy> OfferSchedule::Due(uint64 now_ms, uint32 refresh_s) const
{
	if (!m_armed || now_ms < m_retry_at_ms) {
		return std::nullopt;
	}
	if (m_pending) {
		return m_pending;
	}
	if (m_sent > 0 && now_ms - m_last_sent_ms >= static_cast<uint64>(refresh_s) * 1000) {
		return OfferWhy::Refresh;
	}
	return std::nullopt;
}

uint32 OfferSchedule::TakeGeneration(uint32 now_s)
{
	uint32 next = m_generation + 1;
	if (next == 0) { // wrapped: 136 years of tokens a second; keep it non-zero
		next = 1;
	}
	m_generation = std::max(next, now_s);
	return m_generation;
}

void OfferSchedule::Sent(uint64 now_ms)
{
	m_pending.reset();
	m_last_sent_ms = now_ms;
	m_retry_at_ms  = 0;
	++m_sent;
}

void OfferSchedule::Failed(uint64 now_ms)
{
	m_retry_at_ms = now_ms + kOfferRetryMs;
}

} // namespace hs::resume
