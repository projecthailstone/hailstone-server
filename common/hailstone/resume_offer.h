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

// Resume offers, the pure part (docs/server/client-resume.md 2, 4.1 kind 1, 5 and 6; slice C5-3). A zone sends a
// client with capability bit 3 an offer (a fresh signed token, the resume targets and the timings) after
// CompleteConnect, again every Zone:ResumeRefreshS, at once when the backup changes (zone hosts; one target until
// then) and right after an accepted resume (C5-4b). With each offer the client's stream gets the
// Network:ZoneKeepaliveMS keepalive, so an idle client hears a datagram well inside the silence it waits before
// resuming. The zone half is zone/hailstone_resume_offer.h.

#include "common/hailstone/resume.h"
#include "common/hailstone_resume.h"
#include "common/types.h"

#include <optional>
#include <string>
#include <vector>

namespace hs::resume {

// --- the numbers an offer carries (3.3, 3.4), from the rules ---

constexpr uint32 kSilenceMinMs    = 1000;
constexpr uint32 kSilenceMaxMs    = 10000;
constexpr uint32 kRefreshMinS     = 5;
constexpr uint32 kRefreshMaxS     = 3600;
constexpr uint32 kLifetimeMinS    = 30;
constexpr uint32 kLifetimeMaxS    = 86400;
constexpr uint32 kKeepaliveMinMs  = 100;
constexpr uint32 kKeepaliveMaxMs  = 9000; // the stock stream keepalive (common/net/reliable_stream_connection.h)
constexpr uint32 kOfferRetryMs    = 5000; // an offer that could not be made (no key yet) is tried again this soon

struct OfferSettings {
	uint16 silence_ms   = 2000; // Zone:ResumeSilenceMS, 1000-10000
	uint16 window_s     = 90;   // the resume window: Zone:ClientLinkdeadMS in seconds, 1-65535
	uint16 refresh_s    = 30;   // Zone:ResumeRefreshS, 5-3600
	uint32 lifetime_s   = 120;  // Zone:ResumeTokenLifetimeS, 30-86400
	uint32 keepalive_ms = 500;  // the stream keepalive while offered: Network:ZoneKeepaliveMS, 100-9000, and never
	                            // more than half the silence
	bool   keepalive_capped = false; // the rule asked for more than half the silence (logged)
};

// The rule values, each clamped to its range. The keepalive is also capped at half the silence: a client sent an
// offer treats silence_ms without a datagram as a dead link, so with the stock 9000 ms keepalive an idle client would
// resume every 2 s. Hailstorm's config sets 500 (four chances inside 2 s).
OfferSettings MakeOfferSettings(int silence_ms, int linkdead_ms, int refresh_s, int lifetime_s, int keepalive_ms);

// A warning for settings that work but defeat the design, or "" (logged once by the zone): a token must outlive a
// refresh plus the window (3.4: "always at least 90 s left"), or a client that goes silent just before a refresh
// holds a token that expires inside its window.
std::string OfferSettingsWarning(const OfferSettings& s);

// --- the target (4.1) ---

// The owner target before zone hosts (7.2): the address world gave this client (world/client.cpp Client::Clearance):
// the zone's local address for a client world sees as local (hailstone_local), its public address otherwise, each
// falling back to the other when unset; the zone's port. nullopt when neither is set, the port is 0, or the address is
// longer than 63 bytes.
std::optional<Target> OwnerTarget(bool local, const std::string& local_address, const std::string& world_address, uint16 port);

// --- building one offer ---

// Who the token is for (5.1).
struct OfferIdentity {
	uint64 session      = 0; // world's play session (hailstone_session)
	uint32 character_id = 0;
	uint32 account_id   = 0;
	uint32 zone_id      = 0;
	uint16 instance_id  = 0;
	uint16 entity_id    = 0;
	uint32 caps         = 0; // the Hailstone caps world granted
	uint16 protocol     = 0;
	uint32 issuer       = 0; // the issuing host (logs): the zone's port until zone hosts have ids
};

enum class OfferBuild : uint8 { Ok, NoSession, NoKey, BadTarget };
const char* OfferBuildName(OfferBuild b);

// The offer's bytes (kind 1) with a fresh token: `generation`, issued now, expiring after lifetime_s, signed with the
// ring's current key. `out` is cleared on any failure: no session or character (a client world did not name), no
// current key, or no valid target (none, more than two, a bad one).
OfferBuild BuildOffer(
	const OfferIdentity& who, uint32 generation, const OfferSettings& settings, const KeyRing& ring, uint32 now_s,
	const std::vector<Target>& targets, std::vector<uint8>& out, HailstoneResumeToken* token = nullptr
);

// --- when to send (2: at zone-in, every refresh_s, when the backup changes, after accepted) ---

enum class OfferWhy : uint8 { ZoneIn = 1, Refresh, BackupChanged, Accepted, Gm };
const char* OfferWhyName(OfferWhy why);

// One client's offers. Armed at CompleteConnect; nothing is due before. The first offer is due at once (zone-in);
// each one sent makes the next due refresh_s later; Request makes one due at once for its reason; a failed attempt
// is tried again after kOfferRetryMs (or at the refresh, if sooner).
class OfferSchedule {
public:
	void Arm(); // zone-in: the first offer is due now
	void Disarm();
	bool Armed() const { return m_armed; }

	// An offer due now for `why` (BackupChanged, Accepted, Gm). Ignored while not armed.
	void Request(OfferWhy why);

	// The reason an offer is due at now_ms, or nullopt.
	std::optional<OfferWhy> Due(uint64 now_ms, uint32 refresh_s) const;

	// The next token generation: above every one this schedule issued, and at least now_s. Seeding from the clock
	// keeps it rising across zone changes in one play session (each zone-in is a new Client and a new schedule), so a
	// host's generation floor (5.4 step 7) never refuses a newer token. Never 0.
	uint32 TakeGeneration(uint32 now_s);

	void Sent(uint64 now_ms);   // an offer went out
	void Failed(uint64 now_ms); // none could be made: try again after kOfferRetryMs

	uint32 LastGeneration() const { return m_generation; }
	uint32 SentCount() const { return m_sent; }
	uint64 LastSentMs() const { return m_last_sent_ms; }

private:
	bool                    m_armed        = false;
	std::optional<OfferWhy> m_pending;            // due at once
	uint64                  m_last_sent_ms = 0;   // when the last went out (m_sent > 0)
	uint64                  m_retry_at_ms  = 0;   // after a failure: not before this
	uint32                  m_generation   = 0;
	uint32                  m_sent         = 0;
};

} // namespace hs::resume
