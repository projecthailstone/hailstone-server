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

// The resume hello's checks, the pure part (docs/server/client-resume.md 5.4 and 7.3; slice C5-4a). A resume
// attempt opens a new stream whose first packet is a 136-byte hello (the zone's RoF2_resume signature). The zone's
// acceptor (zone/hailstone_resume_hello.h) hands its bytes here, and HelloGate runs the seven checks of 5.4 in order:
//
//   1. size 136, magic, format                              else: drop, no answer (not a client of ours)
//   2. per source IP, Zone:ResumeHelloPerIPPerS (500/s)     reason 7, retry 1000 ms
//   3. token magic, format, key id known, MAC valid         reason 1 (no database or zone work before this)
//   4. per character, Zone:ResumeHelloPerCharPerS (4/s)     reason 7, retry 500 ms
//      expires_at not passed                                reason 2
//   5. the zone and instance run here and this host owns them   reason 3 (the owner's endpoint when known),
//      or are being loaded here                             reason 4, retry 500 ms
//   6. a Client for the character with the same session    reason 5
//   7. generation >= the floor this host keeps for the character   reason 6; passing raises the floor to
//      generation + 1
//
// The host answers steps 5 and 6 through two callbacks, so later slices widen them without touching the order: zone
// hosts and epochs (H5-5d, S5-13), placeholders bound by a move or a takeover (C5-5, C5-6), a fresh load (C5-6, case
// D). C5-4a attaches nothing: a hello that passes every check is "ready", and the zone answers `accepted` with
// resync_id 0 and closes the new stream. C5-4b replaces that answer with the attach (7.3, 7.5).

#include "common/hailstone/resume.h"
#include "common/hailstone_resume.h"
#include "common/types.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class EQStreamInterface;

namespace hs::resume {

constexpr uint16 kHelloRetryIpMs      = 1000; // reason 7 from the per-IP guard: its window is one second
constexpr uint16 kHelloRetryCharMs    = 500;  // reason 7 from the per-character limit (5.4 step 4)
constexpr uint16 kHelloRetryLoadingMs = 500;  // reason 4 (5.4 step 5)
constexpr uint32 kFloorSlackS         = 60;   // a floor is kept this long past the newest token it can refuse

// What the host knows of the token's zone and instance (5.4 step 5).
enum class HelloZone : uint8 { Owned, Loading, NotOwned };
struct HelloZoneAnswer {
	HelloZone             state = HelloZone::NotOwned;
	std::optional<Target> owner;  // with NotOwned: the owner's endpoint, when the host knows it
	std::string           detail; // for the log
};

// What the host holds for the token's character (5.4 step 6), the case of 7.3 when it passes.
enum class HelloCase : uint8 {
	None,        // nothing for this character and session: reason 5
	A1Connected, // a live Client on its old stream (same host)
	A2Held,      // a Client whose lost-link branch is held (same host; C5-4b holds it)
	Placeholder, // a placeholder from a move or a takeover (B, C; C5-5 and C5-6 tell them apart)
	FreshLoad,   // a fresh-loaded zone whose online lock names this session (D; C5-6)
};
struct HelloCharAnswer {
	HelloCase   kase      = HelloCase::None;
	uint32      entity_id = 0;  // the Client's spawn id (0 for a fresh load)
	std::string detail;         // for the log: why None, or which Client
};

struct HelloLimits {
	uint32 per_ip_per_s   = 500; // Zone:ResumeHelloPerIPPerS (0: no limit)
	uint32 per_char_per_s = 4;   // Zone:ResumeHelloPerCharPerS (0: no limit)
	uint32 lifetime_s     = 120; // Zone:ResumeTokenLifetimeS: how long a raised floor must be kept
};

enum class HelloVerdict : uint8 {
	Drop,    // step 1: close the stream, no answer
	Refused, // a refused packet with `reason`, then close
	Ready,   // every check passed (C5-4a: `accepted` with resync_id 0, then close; C5-4b attaches)
	Routed,  // Route only: steps 1-5 passed, the zone runs here; its zone thread runs every check again (H5-5d)
};

struct HelloDecision {
	bool                  failover = false;
	bool                  placed = false; // carried player whose source id was already occupied
	HelloVerdict          verdict  = HelloVerdict::Drop;
	uint8                 step     = 1; // the check that decided (1-7); 8 when every check passed
	uint16                reason   = 0; // HAILSTONE_RESUME_REFUSED_*, for Refused
	uint16                retry_ms = 0;
	std::optional<Target> target;       // the owner's endpoint (reason 3)
	HelloCase             kase     = HelloCase::None;
	uint32                entity_id = 0;
	TokenStatus           token_status = TokenStatus::BadSize;
	bool                  token_verified = false; // `token` holds a token whose MAC checked out (step 3 passed)
	HailstoneResumeToken  token{};
	HailstoneResumeHello  hello{};     // the hello's fields (step 1 passed)
	uint32                ip_count   = 0; // hellos from this IP this second, this one included
	uint32                char_count = 0; // hellos for this character this second, this one included (step 4 reached)
	uint32                floor      = 0; // the character's floor after this hello (step 7 reached)
	uint32                floor_before = 0; // the floor before this hello (step 7 reached; Undo puts it back)
	std::string           detail;
};

class HelloGate {
public:
	using ZoneFn = std::function<HelloZoneAnswer(uint32 zone_id, uint16 instance_id)>;
	using CharFn = std::function<HelloCharAnswer(const HailstoneResumeToken& token)>;

	// Runs the checks of 5.4 on one hello's bytes (the packet's payload, after the opcode). `ip` is the source address
	// as the stream reports it; `now_ms` a steady clock for the per-second windows, `now_s` unix seconds for the
	// token's expiry. `ring` null (no resume.key) refuses every token at step 3. The callbacks are asked only when
	// their step is reached.
	HelloDecision Check(
		const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
		const HelloLimits& limits, const ZoneFn& zone, const CharFn& character
	);

	// The host resume endpoint's part (zone-hosts.md 4.11, H5-5d): steps 1-5 in the same order, on the endpoint
	// thread, before a hello goes to a zone thread. Routed (step 6) when the zone runs here; Refused with reason 4
	// (loading) or 3 (not owner), or an earlier step's refusal or drop, as Check would answer. Steps 6 and 7 need the
	// zone's entity list: the zone thread's own gate runs all seven on the routed hello (its per-address and
	// per-character counts are its own, so each hello counts once in each gate).
	HelloDecision Route(
		const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
		const HelloLimits& limits, const ZoneFn& zone
	);

	// A Ready decision the host could not carry out after all (C5-5: a held hello whose placeholder was not built in
	// time is refused 4, loading): the character's floor goes back to what it was before that hello, so the client's
	// next hello with the same token is not refused as superseded. Nothing when a later hello raised the floor again.
	void Undo(const HelloDecision& d);

	// The lowest generation this gate still accepts for the character (0: none accepted, or forgotten).
	uint32 Floor(uint32 character_id, uint32 now_s) const;
	size_t FloorsKept() const { return m_floors.size(); }

private:
	struct Floor_ {
		uint32 floor   = 0;
		uint32 until_s = 0; // forgotten after this: every token it could refuse has expired by then
	};
	uint64                                 m_second = UINT64_MAX; // the window the counts below are for
	std::unordered_map<uint32, uint32>     m_ip_counts;
	std::unordered_map<uint32, uint32>     m_char_counts;
	std::unordered_map<uint32, Floor_>     m_floors;
	uint32                                 m_floors_pruned_s = 0;

	void NewWindow(uint64 now_ms, uint32 now_s);
	// steps 1-5; true when one of them decided (`d` is the answer), false when the zone is owned here
	bool ToZone(
		HelloDecision& d, const uint8* data, size_t size, uint32 ip, uint64 now_ms, uint32 now_s, const KeyRing* ring,
		const HelloLimits& limits, const ZoneFn& zone
	);
};

// The answer to send for a decision: a refused packet (with the owner's endpoint when there is one), `accepted` for
// Ready (flags: same host for cases A1 and A2; player_id the entity id; resync_id as given), nothing for Drop.
std::vector<uint8> EncodeHelloAnswer(const HelloDecision& d, uint32 resync_id = 0);

const char* HelloCaseName(HelloCase kase);
const char* HelloVerdictName(HelloVerdict verdict);
const char* ResumeRefusalName(uint16 reason);

// The resume streams a zone holds between the stream identifier and their answer (7.1, 7.3): the stream lifecycle of
// the zone's acceptor (zone/hailstone_resume_hello.h), here so the unit tests reach it with a stream of their own.
//   - Route takes a stream the identifier matched to a resume patch (IsResumePatch) and leaves every other stream to
//     the caller (which makes a Client for it): no entity id is ever handed out for a resume stream.
//   - Process reads the first OP_HailstoneResumeRequest (packets before it are dropped) and hands its payload to the
//     answer callback, which either queues the answer on the stream (a refusal; then the stream is closed
//     kAnswerLingerMs later so the reliable layer can resend the answer, and nothing read after the answer is used),
//     or takes the stream (C5-4b: it attached the stream to the player's Client, which owns it from then on). A taken
//     stream is let go at once, never closed or deleted here, and whatever the client sent after the hello stays in
//     it for the Client to read.
//   - A stream with no hello within kHelloWaitMs, or whose far end went, is closed at once.
//   - Closing is Close, ReleaseFromUse, delete (as Client's destructor does), exactly once per stream.
//   - The destructor deletes the streams still held without closing them: at process exit the stream manager may
//     already be gone.
class HelloStreams {
public:
	static constexpr uint64 kHelloWaitMs    = 2000; // a resume stream that sends no hello this soon is closed
	static constexpr uint64 kAnswerLingerMs = 1000; // the stream stays this long after its answer, for resends

	// The hello's payload (after the opcode) from `stream`: queue the answer on it (or nothing, for a drop) and return
	// false, or take the stream (attached to a Client, C5-4b) and return true.
	using AnswerFn = std::function<bool(EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms)>;

	HelloStreams() = default;
	HelloStreams(const HelloStreams&) = delete;
	HelloStreams& operator=(const HelloStreams&) = delete;
	~HelloStreams();

	// Takes ownership of `stream` and returns true when `patch` is a resume patch; else false, and `stream` stays the
	// caller's.
	bool Route(EQStreamInterface* stream, std::string_view patch, uint64 now_ms);
	// Takes ownership of a resume stream.
	void Add(EQStreamInterface* stream, uint64 now_ms);
	// Takes back a stream the answer callback took and has answered since (C5-5: a held hello refused at last): it is
	// closed kAnswerLingerMs from now, as any answered stream, and nothing more is read from it.
	void AddAnswered(EQStreamInterface* stream, uint64 now_ms);
	void Process(uint64 now_ms, const AnswerFn& answer);
	size_t Held() const { return m_streams.size(); }
	size_t Taken() const { return m_taken; } // streams the answer callback took (attached), since construction

	// "ip:port" of a stream, for logs.
	static std::string Where(EQStreamInterface* stream);

private:
	struct Held_ {
		EQStreamInterface* stream   = nullptr;
		uint64             close_at = 0;     // the hello wait, then the linger after the answer
		bool               answered = false; // a hello was handled (answered, refused or dropped)
	};
	std::vector<Held_> m_streams;
	size_t             m_taken = 0;

	static void CloseAndDelete(EQStreamInterface* stream);
};

} // namespace hs::resume
