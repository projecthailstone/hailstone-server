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

// Seamless planned moves, the pure part (docs/server/client-resume.md 8, 8.2, 7.3 case B; slice C5-5, which also
// carries zone-state.md's former S5-18). The zone side is zone/hailstone_resume_move.cpp and zone/zone_move.cpp.
//
// The move, as C5-5 wires it to S5-17's (zone-state.md 7.2):
//   source (P), step 6, after the target owns the zone: each player whose client can resume (ChooseMoveOut: bit 3,
//     World:HailstoneResume, an offer held, a play session, a resume key, a target) gets `move` (BuildMove: a fresh
//     token, the target host's resume endpoint); every other player gets S5-17's loading-screen move (7.6). From then
//     P reads that player's stream while the zone is held: its input (QueuedInput: position updates left out, chat the
//     first to go past SessionBlobMax) goes to T over the state link as session chunks (EncodeSessionChunk), until the
//     client's `fence` arrives or kFenceWaitMs pass (FenceWait); the last chunk says which. Then P lets the old session
//     go (the client closes it, or kOldSessionKeepMs pass) without a save and without releasing the lease.
//   target (T): the final state held the player (S5-16) with its session blob (EncodeSessionBlob, format 2: the move
//     slot, MoveSlot, the zone-in's authorisation and the lease token). After the commit T builds a placeholder per
//     such player: a Client on a BufferedStream with its old entity id, loaded through the stock zone-in with its
//     packets kept out, its lease taken over from P's token. Forwarded input is run through the normal handlers in
//     order (ArrivalGate). A hello for it is held (HelloHold) until its input up to the fence has run, or the fence
//     wait is over, and then attached (case B, PlanMoveAttach): `accepted`, the placeholder's buffer, the resync
//     (reason planned move), a fresh offer.

#include "common/hailstone/resume.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone_resume.h"
#include "common/types.h"

#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::resume::move {

// --- numbers (client-resume.md 3.4, 8) ---
constexpr uint64 kFenceWaitMs       = 3000;  // P: after `move`, the player's input is forwarded up to its fence, or this long
constexpr uint64 kFenceSlackMs      = 1000;  // T: a hello waits for the fence until the commit + wait + this
constexpr uint64 kHelloHoldMaxMs    = 3000;  // T: one hello is never held longer (the client waits 4 s for its answer)
constexpr uint64 kOldSessionKeepMs  = 30000; // P: the old session is let go when the client closes it, or after this
constexpr size_t kSessionBlobMax    = 4096;  // ZoneState:SessionBlobMax's default: the queued input's budget per chunk
constexpr uint8  kSessionBlobFormat = 2;     // format 1 (S5-16) is the first 17 bytes of format 2

// --- the session blob (client-resume.md 8.2; zone-state.md section 15) ---

// What a move carries for a player whose client resumes on the target: everything the target needs to build the
// placeholder the way the zone-in builds a Client (the authorisation world gave at the zone-in), and the lease token
// it takes over.
struct MoveSlot {
	bool        seamless       = false; // the player gets `move` (ChooseMoveOut said so); false: the loading screen
	uint32      move_id        = 0;
	uint32      account_id     = 0;
	uint32      lsaccount_id   = 0;
	int16       admin          = 0;
	bool        tellsoff       = false;
	uint16      protocol       = 0;     // the Hailstone handshake
	uint32      caps           = 0;
	uint32      content        = 0;
	bool        zoning         = false;
	bool        local          = false; // world gave it the local address
	uint16      entity_id      = 0;     // its spawn id on the source: kept on the target
	uint32      wid            = 0;
	uint64      lease_token    = 0;     // the source's lease: the target's acquire replaces it (a ghost hand-over)
	uint32      generation     = 0;     // the newest token generation the client holds (the move's)
	uint8       client_version = 0;     // EQ::versions::ClientVersion
	uint32      ip             = 0;     // the client's last address (network order), for the placeholder's stream
	uint16      port           = 0;
	std::string name;                   // the character's name (at most 63)
	std::string lskey;                  // at most 29
};

struct SessionBlob {
	uint64                  session     = 0;
	uint32                  resync_seq  = 0;
	uint32                  attaches    = 0;
	std::optional<MoveSlot> slot;        // format 2, move_id zero denotes a continuous copy
};

std::string EncodeSessionBlob(const SessionBlob &blob); // format 1 without a slot, 2 with one
// Format 1 and 2 (bytes past what the format names are ignored); false with `error` on a short or unknown blob.
bool DecodeSessionBlob(std::string_view bytes, SessionBlob &out, std::string &error);

// --- which way a player leaves (client-resume.md 8.3: d for clients without resume) ---

struct MoveOutInputs {
	bool has_cap   = false; // capability bit 3 granted at the world login
	bool rule_on   = false; // World:HailstoneResume (the client holds an offer only while it is on)
	bool offered   = false; // at least one offer went out to it: its client is armed (CR3)
	bool session   = false; // a play session
	bool connected = false; // in the zone, on a live stream (not a placeholder, not held, not zoning)
	bool key       = false; // a resume key to sign the move's token
	bool target    = false; // the target host gave an endpoint the client can reach
};
enum class MoveOutWay : uint8 { Seamless, LoadingScreen };
struct MoveOutChoice {
	MoveOutWay  way = MoveOutWay::LoadingScreen;
	const char *why = "";  // the first missing input, for the log ("" when seamless)
};
MoveOutChoice ChooseMoveOut(const MoveOutInputs &in);
const char   *MoveOutWayName(MoveOutWay way);

// --- `move` (client-resume.md 4.1 kind 2) ---

// The move's bytes with a fresh token (generation, issued now, flag "for a move"), signed with the ring's current key;
// targets the target first (role owner), then the host that would take over if the target failed now (role backup),
// if any. Built like an offer (OfferIdentity, OfferBuild's answers).
OfferBuild BuildMove(
	const OfferIdentity &who, uint32 move_id, uint32 flags, uint16 deadline_s, uint32 generation, uint32 lifetime_s,
	const KeyRing &ring, uint32 now_s, const std::vector<Target> &targets, std::vector<uint8> &out,
	HailstoneResumeToken *token = nullptr
);

// --- the player's input across the move (8.2) ---

// One client packet as the zone read it (an emu opcode and its bytes). In memory the opcode is this build's emu
// number; a session chunk carries it by name (OpcodeNames), because emu numbers shift whenever a release inserts an
// opcode in emu_oplist.h, and the two hosts of a move may run different builds (a hot patch, a rolling restart).
struct InputPacket {
	uint16      opcode = 0; // EmuOpcode; 0 (OP_Unknown) after a decode: the name is not in this build (not run)
	std::string bytes;
};

// The name a chunk carries for an emu opcode ("" for one out of range), and back ("": or not known here, 0)
std::string_view OpcodeNameOf(uint16 emu_opcode);
uint16           OpcodeByName(std::string_view name);
enum class InputKind : uint8 { Position, Chat, Other };

// What P keeps of a player's input until the next chunk: position updates are left out (the client's position after the
// move comes from its own updates on the new session); past `max_bytes` the oldest chat lines go first (logged by the
// caller); item, cast and every other packet is never dropped, even over the budget.
class QueuedInput {
public:
	explicit QueuedInput(size_t max_bytes = kSessionBlobMax) : m_max(max_bytes) {}
	void Add(InputPacket p, InputKind kind);
	std::vector<InputPacket> Take(); // in order; empties the queue (the counters stay)
	bool   Empty() const { return m_items.empty(); }
	size_t Bytes() const { return m_bytes; }
	size_t DroppedPositions() const { return m_dropped_positions; }
	size_t DroppedChat() const { return m_dropped_chat; }
	static size_t CostOf(const InputPacket &p) { return p.bytes.size() + 6; } // as a chunk carries it

private:
	struct Item {
		InputPacket p;
		InputKind   kind = InputKind::Other;
	};
	size_t           m_max;
	std::deque<Item> m_items;
	size_t           m_bytes = 0;
	size_t           m_dropped_positions = 0;
	size_t           m_dropped_chat = 0;
};

// A session chunk (the state link's frame kind 6, hs::zone_move::FrameKind::Session): one player's input, in order, and
// whether it is the last (the fence came, or the wait ran out, or the client went).
constexpr uint8 kChunkLast     = 1u << 0;
constexpr uint8 kChunkFence    = 1u << 1; // the client's fence ended the forwarding
constexpr uint8 kChunkTimedOut = 1u << 2; // no fence in kFenceWaitMs
constexpr uint8 kChunkGone     = 1u << 3; // the client left before its fence (its old stream died)
constexpr uint8 kChunkCancel   = 1u << 4; // the source sent the loading-screen move after all (`move` failed): the
                                          // target lets the placeholder go
// Each packet goes as its opcode's name (at most 63 bytes) and its bytes; a name this build does not know decodes to
// opcode 0 and is counted in `unknown_opcodes` (the target leaves it out and logs it).
struct SessionChunk {
	uint32                   character_id    = 0;
	uint32                   seq             = 0; // 0, 1, 2 ... per player and move
	uint8                    flags           = 0;
	uint32                   dropped_chat    = 0; // chat lines left out so far (logs)
	std::vector<InputPacket> input;
	uint32                   unknown_opcodes = 0; // decode only: packets whose opcode name this build does not know
};
std::string EncodeSessionChunk(const SessionChunk &c);
bool        DecodeSessionChunk(std::string_view bytes, SessionChunk &out, std::string &error);

// --- the fence on P (8 step 6) ---

class FenceWait {
public:
	void Start(uint32 move_id, uint64 now_ms);
	// the client's fence: true when it names this move (a fence of another move is ignored)
	bool OnFence(uint32 move_id, uint64 now_ms);
	// the wait is over without a fence
	bool TimedOut(uint64 now_ms) const;
	bool Fenced() const { return m_fenced; }
	bool Over(uint64 now_ms) const { return m_fenced || TimedOut(now_ms); }
	uint32 MoveId() const { return m_move_id; }
	uint64 FenceMs() const { return m_fenced ? m_fence_ms - m_start_ms : 0; } // move to fence

private:
	uint32 m_move_id  = 0;
	uint64 m_start_ms = 0;
	uint64 m_fence_ms = 0;
	bool   m_started  = false;
	bool   m_fenced   = false;
};

// --- the arrival on T (8 step 8, 7.3 case B) ---

// One carried player's state on the target: its chunks in order, its placeholder built, the fence. A hello may attach
// once the placeholder is built and the input up to the fence has run (or the fence wait is over).
class ArrivalGate {
public:
	void Takeover(uint64 now_ms) { Commit(now_ms); m_last = true; } // no forwarded input after a crash
	void Commit(uint64 now_ms) { m_commit_ms = now_ms; }
	// a chunk came: false when it is out of order (a gap or a repeat: dropped by the caller, logged)
	bool OnChunk(const SessionChunk &c);
	void Built() { m_built = true; }
	void Attached() { m_attached = true; }
	bool IsBuilt() const { return m_built; }
	bool IsAttached() const { return m_attached; }
	bool LastSeen() const { return m_last; }
	uint8 LastFlags() const { return m_last_flags; }
	uint32 Chunks() const { return m_next_seq; }
	// the input up to the fence has come (and runs as it comes, once built); or the wait is over
	bool FenceDone(uint64 now_ms) const;
	// a hello held since `held_ms` may attach now (Attach), must still wait (Wait), or waited too long (GiveUp: not
	// built in time; the hello is refused 4, loading, and the client says hello again). Over is never given here: the
	// zone gives it when the placeholder failed for good or was cancelled (RefusalFor: refused 5, no retry, so the
	// client takes its fallback at once)
	enum class HelloStep : uint8 { Attach, Wait, GiveUp, Over };
	HelloStep ForHello(uint64 held_ms, uint64 now_ms) const;

private:
	uint64 m_commit_ms  = 0;
	uint32 m_next_seq   = 0;
	bool   m_last       = false;
	uint8  m_last_flags = 0;
	bool   m_built      = false;
	bool   m_attached   = false;
};
const char *HelloStepName(ArrivalGate::HelloStep s);

// The refusal a hello gets when it cannot attach: GiveUp is 4 (loading) with a retry of 500 ms, the placeholder may
// still come; Over is 5 (not here) with no retry: there will be no placeholder, the client falls back now.
struct HelloRefusal {
	uint16 reason   = 0;
	uint16 retry_ms = 0;
};
HelloRefusal RefusalFor(ArrivalGate::HelloStep s);

// Whether the target sends a built placeholder's spawn to another client of the zone (the build itself sends none):
// not to itself, not to a placeholder not attached yet (its attach's resync carries the spawn), not to a client that
// arrived seamlessly by the same move when the placeholder kept its entity id (that client still has the spawn from
// the source); to every other client, which zoned in on the target and may have had its spawn list while the
// placeholder was still loading.
struct SpawnPeer {
	bool self                 = false;
	bool unattached_placeholder = false;
	bool same_move_seamless   = false;
};
bool SpawnGoesTo(const SpawnPeer &peer, bool kept_entity_id);

// What an attach of case B does (7.3, 7.5, 10.1): the planned move's resync (reason 1, its scope; every scope when the
// buffer overflowed), no same-host flag, player.resume {move}.
AttachPlan PlanMoveAttach(bool buffer_overflowed);

} // namespace hs::resume::move
