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

// Same-session resync (docs/server/client-resume.md section 10, slice C5-2), the parts that need no zone: which
// scope each reason sends, the precondition, the client-asked rate limit, the order of the spawn records, and the
// bracket (OP_HailstoneResume kinds 5 and 6) with its count and id hash. The zone half is zone/hailstone_resync.cpp
// (Client::SendResync).

#include "common/hailstone_resume.h"
#include "common/types.h"

#include <string>
#include <string_view>
#include <vector>

namespace hs::resume {

// The scope a resync of this reason sends (client-resume.md 10.1):
//   planned move  spawns, doors, objects, vitals, time, xtarget; group, raid, tasks and inventory are in the
//                 placeholder's buffer, so they are added only when the buffer overflowed;
//   failover, reconnect  everything (the stream lost what it was sent, or the host started from a copy);
//   AFK return, client asked  spawns, objects, xtarget (same session: nothing was lost, only filtered or missed);
//   GM            everything (the GM narrows it with #resync's scope);
//   any other reason  0 (nothing is sent).
uint32 ResyncScopeFor(uint32 reason, bool buffer_overflowed = false);

const char* ResyncReasonName(uint32 reason);

// CR6 case D, server half (step5-plan.md section 4, wave 10 follow-ups; slice S5-20): a resync whose attach's
// `accepted` has bit 1 (fresh zone) or bit 2 (placed) carries the player's own spawn record first inside the bracket
// (the client takes it as a respawn with the new player_id, C5-6); only with the spawns scope. Otherwise the own spawn
// stays out (10.1).
bool ResyncCarriesOwnSpawn(uint32 accepted_flags, uint32 scope);

// "spawns,doors,..." for the log (bits past 9 as hex); "none" for 0.
std::string ResyncScopeText(uint32 scope);

// #resync's scope word: "all", "same-session" (the AFK scope), comma-separated names (spawns doors objects vitals
// inventory time xtarget group tasks pet), or a number (0x3ff, 1023). False for an unknown name, an empty scope or bits
// past 9.
bool ParseResyncScope(std::string_view text, uint32& scope);

// Why a resync is not sent (10.1, "Precondition"): the client lacks capability bit 3 (a stock client, or World:
// HailstoneResume off when it logged in), it is not CLIENT_CONNECTED (packets marked CLIENT_CONNECTED would go to the
// AddPacket backlog and come out after `end`), it has no real stream (a placeholder or a client held on a buffer:
// the resync comes after AttachStream), or the scope is empty.
enum class ResyncRefusal : uint8 { None, NoCapability, NotConnected, NoStream, EmptyScope };
ResyncRefusal CheckResync(bool has_resume_cap, bool connected, bool real_stream, uint32 scope);
const char*   ResyncRefusalName(ResyncRefusal refusal);

// The client-asked reasons (OP_HailstoneResumeRequest kind 3's `reason`, HAILSTONE_RESUME_ASK_*): for the log only.
// The server answers every reason the same way, an unknown one too (a newer client may add one; the rate limit is
// what protects the zone), and logs it as "unknown".
bool        IsKnownAskReason(uint32 ask_reason);
const char* ResyncAskReasonName(uint32 ask_reason);
// Whether a request of this reason says the player is back at the keyboard (1 window back from minimized, 2 frame
// stalled): the zone then ends an auto-idle client's idle as the stock idle exit does, so NPC movement flows again
// after the bracket and the next step sends no second resync. 3 (inconsistency found) and unknown reasons say nothing
// about the player: an idle client stays idle (the bracket alone lifts the filter).
bool AskEndsIdle(uint32 ask_reason);

// The client's trigger (client-resume.md 11, CR5), kept here as the record the client mirrors: the reason to ask
// after a window that was minimized for `minimized_ms` came back, or after a frame that took `frame_ms`; 0 for no
// request. Minimized wins: a minimized window also draws slow frames, and "minimized" is the truer reason.
uint32 ResyncAskFor(uint64 minimized_ms, uint64 frame_ms);

// Client-asked resyncs (OP_HailstoneResumeRequest kind 3): at most one per Zone:ResumeRequestMinIntervalS; more are
// dropped. The first one a client asks is always allowed. Times in ms from any steady clock.
class ResyncRequestLimiter {
public:
	bool   Allow(uint64 now_ms, uint32 min_interval_s);
	// Seconds until the next request would be allowed (0: now).
	uint32 WaitLeftSeconds(uint64 now_ms, uint32 min_interval_s) const;
	uint32 Dropped() const { return m_dropped; }                    // all dropped so far
	uint32 DroppedSinceAllowed() const { return m_dropped_since; }  // since the last allowed one (1: log it)

private:
	bool   m_any           = false;
	uint64 m_last_ms       = 0;
	uint32 m_dropped       = 0;
	uint32 m_dropped_since = 0;
};

// The resync spawn sender's order (10.1, "Resync spawn sender"). One per spawn the client should have: every mob
// that would spawn for it at a zone-in (ShouldISpawnFor, Spawned) and every corpse in the zone. `index` is the
// caller's (it finds the mob again).
struct ResyncSpawn {
	uint32 id          = 0;
	float  distance_sq = 0.0f;
	bool   alone       = false; // sent as its own OP_NewSpawn record (ResyncSendsAlone), not in a bulk packet
	uint32 index       = 0;
};

// A zone-in queues far spawns (> 600 units) and players with an illusion race (minor illusion, tree) on their own,
// marked CLIENT_CONNECTED (zone/entity.cpp SendZoneSpawnsBulk). The resync sends them on their own as well, but
// straight to the stream inside the bracket.
constexpr float kResyncBulkDistance = 600.0f;
bool ResyncSendsAlone(float distance_sq, bool player_illusion);

// Drops the own spawn (`own_id`), id 0 and repeated ids (the first one stays), then sorts nearest first (ties by id,
// so the order is the same every time).
void OrderResyncSpawns(std::vector<ResyncSpawn>& spawns, uint32 own_id);

// One resync's bracket: Begin, the records, End. Begin and End give the packets (OP_HailstoneResume kinds 5 and 6);
// Record counts a spawn record sent inside it. End's id_hash is SpawnIdHash over the ids recorded plus the own spawn,
// each once (client-resume.md 4.1: the client hashes its whole table, own spawn included).
class ResyncBracket {
public:
	ResyncBracket(uint32 resync_id, uint32 scope, uint32 reason) : m_id(resync_id), m_scope(scope), m_reason(reason) {}

	// The begin packet; empty when Begin already ran.
	std::vector<uint8> Begin(uint32 spawn_count);
	// A spawn record sent inside the bracket; ignored before Begin and after End.
	void Record(uint32 spawn_id);
	// The end packet; empty before Begin or when End already ran.
	std::vector<uint8> End(uint32 own_id);

	bool   Open() const { return m_begun && !m_ended; }
	uint32 Id() const { return m_id; }
	uint32 Scope() const { return m_scope; }
	uint32 Reason() const { return m_reason; }
	uint32 SpawnsSent() const { return m_sent; }
	uint32 IdHash() const { return m_hash; } // after End

private:
	uint32              m_id;
	uint32              m_scope;
	uint32              m_reason;
	bool                m_begun = false;
	bool                m_ended = false;
	uint32              m_sent  = 0;
	uint32              m_hash  = 0;
	std::vector<uint32> m_ids;
};

} // namespace hs::resume
