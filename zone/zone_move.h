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

// A planned move's zone-thread side (docs/server/zone-state.md 7.1-7.6; slice S5-17). The host's coordinator
// (zone/zone_move_host.cpp) runs the move's state machines (common/hs_zone_move.h) on the host thread; each step that
// touches the zone runs on its zone thread through the runner (an Exec at the tick boundary) and calls one function
// here. What the zone thread has to say later (world's answer to a claim, the players gone) goes back through the
// move's Channel. Thread-local: each zone thread has its own move (at most one at a time).
//
// Source (the zone that moves out):
//   Quiesce     step 0: no player is zoning in or out; every player saved; then, at the same boundary, the pause
//               (step 1) with the zone's resume fenced (ZoneOwner::FenceOnResume)
//   SendFirst   shadow mode: the zone's state now (no player_full) to the target, before the freeze
//   SendFinal   steps 2-3, frozen: the test's injected tell and cross-zone signal (if asked), the final full with
//               every player's in-memory character, sent with the budget that is left
//   BeginMoveOut after step 5 (held): each player gets the decoy zone change (7.6); what world sent the zone since
//               the freeze, and still sends, goes to the target (FrozenTick)
//   ClaimHeld   zone.owner role held to world; at world's answer the held messages are forwarded and end_forward sent
// Target (the shadow):
//   ShadowBooted  Zone::Bootup: zone.owner role shadow, and the zone pauses itself (it never ticks as a shadow); world's
//                 messages to a shadow are dropped (the source has them: handled in its state, or forwarded)
//   Apply       step 4: the state checked and loaded in place (LoadForMove), references to the players who are not
//               here parked by character id or uid (ParkHate, ParkFeign, ParkTarget)
//   Commit      step 5: the epoch (ZoneOwner::TakeForMove), zone.owner role owner; world's direct messages held (the
//               gate) until EndForward
//   Forward     a held world message from the source: handled now, or kept until the character it names arrives
//   EndForward  the gate opens: world's own messages, less the copies the source already forwarded
//   Arrived     a player arrived (CompleteConnect or a resume): its parked references and messages are its again

#include "common/hailstone/resume_move.h"
#include "common/hs_zone_move.h"
#include "common/types.h"

#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

class Client;
namespace EQ::Net {
class Packet;
}

namespace hs::zone_move_z {

// Made by the host's coordinator for one move; the zone thread keeps it while the move lasts
struct Channel {
	uint32                                      move_id = 0;
	bool                                        source  = true;
	std::function<void(std::string frame)>      send;    // a frame onto the state link (any thread)
	std::function<void(std::function<void()>)>  to_host; // runs a function on the host thread (any thread)
	// the host's handlers for what the zone thread reports later (called on the host thread through to_host)
	std::function<void(uint64 forwarded)>       forward_done; // source: end_forward sent
	std::function<void()>                       players_gone; // source: every player took the zone change
	std::function<void()>                       owner_accepted; // target: world answered the owner claim
	// C5-5, source: the target host's resume endpoint for clients (client-resume.md 8 step 6): its public and local
	// address (empty: this host's own, the hosts of one machine) and its resume port
	std::string                                 client_address;
	std::string                                 client_local_address;
	uint16                                      resume_port = 0;
};
using ChannelPtr = std::shared_ptr<Channel>;

// --- boot ---
void SetBootShadow(bool shadow);
bool BootingShadow();
void ShadowBooted();
// A move's target before its commit (D5-8: no reload catch-up runs on a shadow; its state is not in yet)
bool IsShadow();

// --- steps (zone thread) ---
struct StepResult {
	bool        ok   = false;
	bool        busy = false; // Quiesce: try again
	std::string why;
	uint64      bytes   = 0;
	uint32      players = 0;
};
void       Attach(ChannelPtr channel);
void       Detach();
StepResult Quiesce(uint32 budget_ms); // step 0, then Pause{budget} at the same boundary (fenced resume)
StepResult SendFirst();
StepResult SendFinal(uint32 budget_ms, bool inject);
void       BeginMoveOut(uint64 epoch);
void       ClaimHeld(uint64 epoch);

struct ApplyResult {
	bool        ok = false;
	std::string why;
	uint64      digest      = 0;
	bool        fidelity_ok = true;
	std::string fidelity;
	uint64      apply_ms = 0;
};
ApplyResult Apply(const std::string &blob, bool final_state);
struct CommitResult {
	bool        ok = false;
	std::string why;
	uint64      epoch = 0;
};
CommitResult Commit(uint64 expected_epoch);
void         ApplyRetention(uint32 remaining_ms);
// A crash takeover (S5-20, zone/zone_takeover.cpp) loaded this shadow (LoadForTakeover, references to the players who
// are not here parked) and took the epoch: from now it is the owner as after a commit, with no forward from a source
// (there is none). The players the copy carries are awaited for ResumeWaitSeconds; the zone is claimed with world.
void TakenOver(uint64 epoch, const std::vector<std::pair<uint32, std::string>> &characters,
	const std::map<uint32, uint64> &leases, const std::map<uint32, uint64> &sessions,
	const std::map<uint32, uint32> &saved, const std::vector<std::pair<uint32, std::string>> &slots, bool fresh);
bool ReassignedArrival(uint32 cid, uint16 entity_id);
bool FreshArrival(uint32 cid, uint32 *saved = nullptr);
void         Forward(uint16 opcode, const std::string &message);
void         EndForward();

// --- hooks ---
// WorldServer::HandleMessage: world's answer on this zone's routing (read even while frozen)
bool IsRoutingAnswer(const EQ::Net::Packet &p);
// WorldServer::HandleMessage: true when the move takes the message (a shadow drops it; a new owner holds it)
bool GateWorld(uint16 opcode, const EQ::Net::Packet &p);
// World answered a zone.owner (WorldServer::HandleCluster)
void OnOwnerAnswer(uint32 request_id, bool accepted);
// World said this zone server owns the zone (zone.owner_changed, WorldServer::HandleCluster)
void OnOwnerChanged(bool mine);
// The zone loop: a frozen tick (a held source moves its players out and forwards), a running tick (a target's parked
// references and messages run out)
void FrozenTick();
void RunningTick();
void Arrived(Client *c);
// LoadForMove around ZoneAccess::Apply: the Park calls below park instead of dropping
void BeginMoveLoad();
void EndMoveLoad();
bool ParkHate(uint64 npc_uid, uint32 character_id, uint64 uid, uint16 entity_id, int64 hate, int64 damage,
	bool frenzy, int32 oor_count, uint32 age_ms, uint32 order);
bool ParkFeign(uint64 npc_uid, uint32 character_id);
bool ParkTarget(uint64 npc_uid, uint32 character_id, uint64 uid, uint16 entity_id);
// Mob::AI_Process: an NPC with parked hate holds its place
bool HoldsNpc(uint64 npc_uid);
// The entity ids the players and their companions hold, while the final is taken (zone-state.md 12)
std::vector<uint16> LeavingIds();
// #zonestate move
void Describe(std::vector<std::string> &lines);

// --- seamless moves (client-resume.md 8, 7.3 case B; slice C5-5) ---
// Source, SendFinal: the move slot of a player the final carries (its session blob's format 2); nullopt outside the
// final, or for a player the move does not know
std::optional<hs::resume::move::MoveSlot> SlotFor(uint32 character_id);
// Target, the host: a session chunk (frame kind 6) of move `move_id` for this zone thread (the move may have ended
// on the host already: the chunks come after the commit)
void SessionChunkIn(uint32 move_id, const std::string &payload);
// Target: a hello for a carried player (the resume acceptor). `known` false: no seamless arrival for this character
// and session. Else the step for a hello held since `held_ms`; with `entity_id` its placeholder's id (0: not made yet)
struct HelloHold {
	bool                                      known     = false;
	hs::resume::move::ArrivalGate::HelloStep  step      = hs::resume::move::ArrivalGate::HelloStep::GiveUp;
	uint16                                    entity_id = 0;
	uint32                                    move_id   = 0;
	std::string                               detail;
};
HelloHold ForHello(uint32 character_id, uint64 session, uint64 held_ms, uint64 now_ms);
// Target: the placeholder's zone-in finished (Client::HsMoveBuildFinished): its forwarded input runs from now
void PlaceholderBuilt(Client *c);
// Target: a hello attached to the placeholder (the arrival is over)
void MoveAttached(Client *c, uint64 held_ms);

} // namespace hs::zone_move_z
