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

// A planned move of a running zone between two zone hosts (docs/server/zone-state.md 7.1-7.6, 8.1; slice S5-17).
//
// The state link (zone-state.md 8.1, step5-plan.md 1.3 and 1.9): a servertalk connection from the source host to the
// target host's TCP port with the same number as its UDP resume port, identity "ZoneState", one ServerOP
// (ServerOP_HsZoneState 0x47C9). Every message on it is a frame:
//
//   u8 kind, u8 format (1), u16 reserved (0), u32 move id, then the payload, little-endian
//     kind 1  control: one JSON object with an "op" (the ops below)
//     kind 2  state:   an HSZS blob (common/zone_state/format.h); the control message before it on the link says
//                      which (move.state {phase first|final})
//     kind 3  forward: u16 world opcode, then the world message's bytes (7.3: what the frozen source held)
//     kind 4  copy control: one JSON object (common/hs_zone_copy.h, S5-19); the id is the copy stream's
//     kind 5  copy state: an HSZS or HSZD blob of a copy stream (8.1)
//     kind 6  session: one player's input across a seamless move (client-resume.md 8.2, slice C5-5;
//                      hs::resume::move::EncodeSessionChunk), source -> target, after move.committed
//
// The move, as the hosts run it (zone-state.md 7.2; "S" the source host, "T" the target host, "Z" a zone thread):
//   hs-control -> S  zone.move {zone, instance, target, address, state_port, mode, ...} (answered when it ended)
//   S -> T           move.prepare {zone, epoch E, mode, ...}; T starts the zone frozen as a shadow (never ticks, no
//                    clients, registered with world as a shadow) and, in shadow mode, applies the first full
//   S -> T           move.state {first} + HSZS (shadow mode only)
//   T -> S           move.prepared {ok | reason}
//   S (Z)            step 0: no zone-in or zone-out in flight (retried for up to 10 s); every client saved; and at
//                    the same tick boundary (no tick between) step 1: Pause{budget}, with the zone's resume fenced
//   S (Z)            step 2: the final full with the players (player_full)
//   S -> T           move.state {final, deadline_left_ms} + HSZS
//   T (Z)            step 4: the blob checked (format, sections, digest 5.3), applied to the shadow; its fidelity
//   T -> S           move.ready {digest, apply_ms, ...}
//   T (Z)            step 5: epoch E -> E+1 only WHERE epoch = E (hs_zone_owner), zone.owner role owner to world
//   T -> S           move.committed {epoch}; T resumes (step 7) and holds world's direct messages until end_forward
//   S (Z)            Hold{E+1}; each client sent the decoy zone change (7.6)
//   T -> S           move.owner_ack (world accepted T's claim)
//   S (Z)            zone.owner role held to world; at world's answer: what it held (and holds) goes as forwards,
//                    then move.end_forward
//   T -> S           move.running (step 7)
//   S                SourceHoldSeconds later (and once the players left): Stop{moved_out}
// Before step 5 any failure aborts (move.abort either way, or the link lost): the shadow ends abandoned and the source
// resumes. After step 5 the target owns the zone; nothing goes back.
//
// The commit point is the hs_zone_owner row alone (one writer wins): the target's step 5 takes E -> E+1 only WHERE
// epoch = E; a frozen source resumes (its deadline, or an abort after the pause) only through its own fence, E -> E+1
// only WHERE epoch = E AND host = itself (ZoneOwner::FenceOnResume). The loser of the two learns it from the row: a
// target whose take failed aborts; a source whose fence failed holds and moves its players out. Once the target asked
// for its take it ignores move.abort and the link's loss: only the take's result decides.
//
// No sockets, threads, clocks or SQL here: SourceMove and TargetMove decide, an Io carries out (the host glue in
// zone/zone_move_host.cpp, a fake in tests/zone_move_test.h).

#include "common/hs_free_ids.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::zone_move {

inline constexpr const char *kIdentity    = "ZoneState";
inline constexpr uint8_t     kFrameFormat = 1;
inline constexpr size_t      kFrameHeader = 8;

// Kinds 4 and 5 are the continuous copies' (S5-19, common/hs_zone_copy.h): the frame's id is the copy stream's.
// Kind 6 is a seamless move's session chunk (C5-5; numbered 4 on its branch, renumbered at the wave 15 merge).
// Kind 7 is a kept full a zone's new primary sends its new backup after a crash takeover (S5-20, zone-state.md 9.6 and
// 11.4): the frame's id is the copy stream's, the payload one whole .hszs file.
enum class FrameKind : uint8_t {
	Control = 1, State = 2, Forward = 3, CopyControl = 4, CopyState = 5, Session = 6, CopyKept = 7
};
const char *FrameKindName(FrameKind k);

struct Frame {
	FrameKind   kind    = FrameKind::Control;
	uint32_t    move_id = 0;
	std::string payload;
};
std::string EncodeFrame(const Frame &f);
bool        DecodeFrame(std::string_view bytes, Frame &out, std::string &error);
// A control frame from a JSON body (its "op" set by the caller)
std::string ControlFrame(uint32_t move_id, const nlohmann::json &body);
// A forward's payload: u16 opcode little-endian, then the message
std::string EncodeForward(uint16_t opcode, std::string_view message);
bool        DecodeForward(std::string_view payload, uint16_t &opcode, std::string &message, std::string &error);

namespace op {
inline constexpr const char *kZoneMove   = "zone.move"; // hs-control -> source host (zone-hosts.md 6.1's link)
inline constexpr const char *kPrepare    = "move.prepare";
inline constexpr const char *kPrepared   = "move.prepared";
inline constexpr const char *kState      = "move.state";
inline constexpr const char *kReady      = "move.ready";
inline constexpr const char *kCommitted  = "move.committed";
inline constexpr const char *kOwnerAck   = "move.owner_ack";
inline constexpr const char *kEndForward = "move.end_forward";
inline constexpr const char *kRunning    = "move.running";
inline constexpr const char *kAbort      = "move.abort";
} // namespace op

// How the target is made ready (zone-state.md 7.1, owner question 4.21: both are measured)
enum class Mode : uint8_t {
	Shadow, // the first full is applied to the frozen zone before the freeze; the freeze applies the final one
	Bytes,  // the frozen zone gets the whole state only in the freeze (a load from bytes)
};
const char *ModeName(Mode m);
bool        ParseMode(const std::string &name, Mode &out);

// Faults a live test asks for (ZoneState:AllowFaultCommands on the host that acts on it)
enum class Fault : uint8_t {
	None,
	RefuseFormat,   // the target refuses the final state as of an unknown format (7.4's abort test)
	DigestMismatch, // the target takes the digest check as failed
};
const char *FaultName(Fault f);
bool        ParseFault(const std::string &name, Fault &out);

// The defaults (zone-state.md 14; the rules ZoneState:MoveFreezeBudgetMS, ShadowsPerHost, SourceHoldSeconds)
inline constexpr uint32_t kDefaultFreezeBudgetMs = 750;
inline constexpr uint32_t kMaxFreezeBudgetMs     = 10000; // a request's own budget (bytes mode measurements)
inline constexpr uint32_t kQuiesceLimitMs        = 10000; // step 0
inline constexpr uint32_t kQuiesceRetryMs        = 100;
inline constexpr uint32_t kPrepareLimitMs        = 120000; // the link, the shadow's boot and its first load
inline constexpr uint32_t kCommitMarginMs        = 100;   // the target commits only with this much budget left
inline constexpr uint32_t kForwardWaitMs         = 15000; // a target with no end_forward lets world's messages go
inline constexpr uint32_t kSourceHoldMaxS        = 60;    // the hold waits for slow players this long at most

// hs-control's half (POST zones/{zone}/{instance}/move): from the hosts' list (HostLinks::Json()["hosts"]), the host
// that runs the zone (its "zones" [{zone, instance_id, state}]) and the target's state link address (its hello's
// local_address, else address) and port (its resume_port). The target must be connected, accept zones and not run
// the zone. False with `error` (and `status`, an HTTP status: 404 no such zone, 409 the hosts cannot) otherwise.
struct MovePlan {
	std::string source;
	std::string address;
	uint16_t    state_port = 0;
	// C5-5: where the target's clients say hello (its resume endpoint: the resume port, UDP): the target's hello
	// address and local address as it gave them (the state link's address may be loopback)
	std::string client_address;
	std::string client_local_address;
};
bool PlanFromHosts(const nlohmann::json &hosts, const std::string &zone, uint32_t instance_id,
                   const std::string &target, MovePlan &out, int &status, std::string &error);

// zone.move from hs-control (to the source host)
struct MoveRequest {
	std::string zone;              // short name (the source host's zone spec)
	uint32_t    zone_id      = 0;
	uint32_t    instance_id  = 0;
	std::string target;            // the target host's name
	std::string address;           // the target host's address (its hello's local_address or address)
	uint16_t    state_port   = 0;  // the target host's resume port (TCP: the state link)
	// C5-5: the target's resume endpoint for clients (UDP, the same port): its public and local address. Empty (an
	// older hs-control): the source's own addresses (the hosts of one machine)
	std::string client_address;
	std::string client_local_address;
	Mode        mode         = Mode::Shadow;
	uint32_t    budget_ms    = 0;  // 0: ZoneState:MoveFreezeBudgetMS
	Fault       fault        = Fault::None;
	bool        inject       = false; // test: a tell and a cross-zone signal to every player during the freeze
	bool        fidelity_strict = false; // a fidelity difference (5.3 with 7.6) aborts instead of being reported
};
nlohmann::json MoveRequestJson(const MoveRequest &r);
bool           ParseMoveRequest(const nlohmann::json &body, MoveRequest &out, std::string &error);

// move.prepare (source -> target)
struct Prepare {
	std::string zone;
	uint32_t    zone_id      = 0;
	uint32_t    instance_id  = 0;
	bool        is_static    = true;
	uint64_t    epoch        = 0;  // E: the source's epoch; the target takes E + 1 only WHERE epoch = E
	std::string source;            // the source host's name
	std::string source_holder;     // the source's lease holder (MoveLeases, 7.5; seamless moves only)
	uint64_t    source_holder_epoch = 0;
	Mode        mode         = Mode::Shadow;
	Fault       fault        = Fault::None;
	bool        fidelity_strict = false;
	bool        move_leases  = false; // seamless moves (client-resume C5-5); the loading-screen move leaves them
};
nlohmann::json PrepareJson(const Prepare &p);
bool           ParsePrepare(const nlohmann::json &body, Prepare &out, std::string &error);

// The steps' times, in order (logged at the end and in the answer to hs-control)
class Timings {
public:
	void     Mark(const std::string &step, uint64_t ms);
	uint64_t Get(const std::string &step) const; // 0: not marked
	bool     Has(const std::string &step) const;
	nlohmann::json Json() const;
	std::string    Line() const; // "prepare=812ms freeze=3ms ..."
	const std::vector<std::pair<std::string, uint64_t>> &Steps() const { return m_steps; }

private:
	std::vector<std::pair<std::string, uint64_t>> m_steps;
};

// ---------------------------------------------------------------------------------------------------------------------
// The source host's side of one move.

enum class SourceStage : uint8_t {
	Connecting, // the state link to the target
	Preparing,  // move.prepare sent (and the first full): waiting for move.prepared
	Quiescing,  // step 0
	Freezing,   // step 1-2: paused at step 0's boundary; the final asked of the zone thread
	Sent,       // step 3: the final sent; waiting for move.committed
	Committed,  // step 5 done by the target: held, waiting for move.owner_ack
	Forwarding, // the held claim sent: waiting for the zone's end_forward
	Holding,    // step 9: the frozen copy kept for SourceHoldSeconds
	Resuming,   // an abort while frozen: the zone ends its pause through the fence (resumes, or holds: the target won)
	Done,
	Aborted,
};
const char *SourceStageName(SourceStage s);

class SourceIo {
public:
	virtual ~SourceIo() = default;
	virtual void Connect(const std::string &address, uint16_t port) = 0;
	virtual void Send(const nlohmann::json &control) = 0;      // a control frame on the state link
	virtual void TakeFirst() = 0;                              // Z: the first full, sent on the link (OnFirst)
	// Z: step 0 and the saves, then Pause{budget} with the fence on, at the same boundary (OnQuiesce)
	virtual void Quiesce(uint32_t budget_ms) = 0;
	virtual void SendFinal(uint32_t budget_ms) = 0;            // Z: frozen: the final full sent (OnFinal)
	// Z: the pause ends through the owner check with the fence (OnResumedByDeadline: the zone took E+1 and runs;
	// OnHeldByDeadline: the target took the zone). False: not handed to the zone thread (tried again).
	virtual bool Resume() = 0;
	virtual void Detach() = 0;                                 // Z: the zone forgets the move (an abort's end)
	virtual void Hold(uint64_t epoch) = 0;                     // Z: Hold{epoch}, the decoy zone changes, forwarding
	virtual void ClaimHeld() = 0;                              // Z: zone.owner role held; end_forward at the answer
	virtual void Stop() = 0;                                   // Z: Stop{moved_out}
	virtual void Finish(const nlohmann::json &result) = 0;     // the answer to hs-control
};

class SourceMove {
public:
	SourceMove(uint32_t move_id, MoveRequest request, Prepare prepare, uint32_t budget_ms, uint32_t hold_s,
	           SourceIo &io);

	void Start(uint64_t now_ms);
	void OnLink(bool up, uint64_t now_ms);
	void OnMessage(const std::string &op, const nlohmann::json &body, uint64_t now_ms);
	void OnFirst(bool ok, const std::string &why, uint64_t bytes, uint64_t now_ms);
	// step 0: busy (a zone-in or zone-out in flight: retried) or a failure
	void OnQuiesce(bool ok, bool busy, const std::string &why, uint64_t now_ms);
	// the final went out; `players` the characters it carried
	void OnFinal(bool ok, const std::string &why, uint64_t bytes, uint32_t players, uint64_t now_ms);
	// the zone's own pause ended at its deadline (the epoch still its own): the budget ran out
	void OnResumedByDeadline(uint64_t now_ms);
	// the zone's pause became a hold at its deadline (the target took the epoch; its move.committed was lost)
	void OnHeldByDeadline(uint64_t epoch, uint64_t now_ms);
	// the zone sent everything it held and move.end_forward
	void OnForwardDone(uint64_t forwarded, uint64_t now_ms);
	// the zone has no player left to move out (each took the decoy zone change)
	void OnPlayersGone(uint64_t now_ms);
	// the zone thread ended (a crash, a stop) while the move ran
	void OnZoneGone(const std::string &why, uint64_t now_ms);
	void Tick(uint64_t now_ms);

	SourceStage Stage() const { return m_stage; }
	bool        Ended() const { return m_stage == SourceStage::Done || m_stage == SourceStage::Aborted; }
	bool        Frozen() const { return m_frozen; }
	bool        Committed() const { return m_epoch_new != 0; }
	uint32_t    MoveId() const { return m_id; }
	const Timings &Times() const { return m_times; }
	const MoveRequest &Request() const { return m_request; }

private:
	void Abort(const std::string &reason, uint64_t now_ms, bool tell_target);
	void EndAbort(uint64_t now_ms);
	void Commit(uint64_t epoch, uint64_t now_ms);
	void EnterHolding(uint64_t now_ms);
	void MaybeFinish(uint64_t now_ms);
	nlohmann::json Result(bool ok, const std::string &reason) const;

	uint32_t       m_id;
	MoveRequest    m_request;
	Prepare        m_prepare;
	uint32_t       m_budget_ms;
	uint32_t       m_hold_s;
	SourceIo      &m_io;
	SourceStage    m_stage = SourceStage::Connecting;
	Timings        m_times;
	bool           m_frozen      = false;
	bool           m_answered    = false;
	bool           m_running     = false; // the target said move.running
	bool           m_forwarded   = false;
	bool           m_players_gone = false;
	uint64_t       m_epoch_new   = 0;
	uint64_t       m_start_ms    = 0;
	uint64_t       m_step_ms     = 0; // when the current stage began
	uint64_t       m_freeze_ms   = 0; // step 1
	uint64_t       m_commit_ms   = 0;
	uint64_t       m_quiesce_retry_ms = 0;
	uint64_t       m_resume_retry_ms  = 0; // Resuming: the fenced resume was not handed over; again at this time
	uint64_t       m_hold_until_ms = 0;
	uint64_t       m_hold_max_ms = 0;
	uint64_t       m_forwarded_count = 0;
	uint32_t       m_players     = 0;
	uint64_t       m_first_bytes = 0;
	uint64_t       m_final_bytes = 0;
	bool           m_link_up     = false;
	nlohmann::json m_ready;   // the target's move.ready
	std::string    m_abort_reason;
};

// ---------------------------------------------------------------------------------------------------------------------
// The target host's side of one move.

enum class TargetStage : uint8_t {
	Starting,   // the frozen zone is booting
	Loading,    // the first full (shadow mode)
	Prepared,   // waiting for the final
	Applying,   // step 4
	Committing, // step 5: the take asked for; only its result decides (abort and link loss are ignored)
	Running,    // step 7: ticking; world's direct messages held until end_forward
	Done,
	Aborted,
};
const char *TargetStageName(TargetStage s);

class TargetIo {
public:
	virtual ~TargetIo() = default;
	virtual void Send(const nlohmann::json &control) = 0;
	virtual void StartShadow(const Prepare &p) = 0;                // the zone thread, frozen (OnShadowStarted)
	virtual void Apply(std::string blob, bool final_state) = 0;    // Z: check and apply (OnApplied)
	virtual void Commit(uint64_t expected_epoch) = 0;              // Z: E -> E+1, the owner claim (OnCommitted)
	virtual void ApplyRetention(uint32_t remaining_ms) { (void) remaining_ms; } // Z: restore control retention after commit
	virtual void Run() = 0;                                        // Z: Resume (step 7), world held until end_forward
	virtual void Forward(uint16_t opcode, std::string message) = 0; // Z: a held world message, in order
	virtual void EndForward() = 0;                                 // Z: world's own messages go
	virtual void StopShadow() = 0;                                 // Z: Stop{abandon} (the move aborted)
	virtual void Finished(const nlohmann::json &result) = 0;       // logged by the host
};

class TargetMove {
public:
	TargetMove(uint32_t move_id, Prepare prepare, TargetIo &io);

	void Start(uint64_t now_ms);
	void OnShadowStarted(bool ok, const std::string &why, uint64_t now_ms);
	void OnMessage(const std::string &op, const nlohmann::json &body, uint64_t now_ms);
	void OnState(std::string blob, uint64_t now_ms);
	void OnForward(uint16_t opcode, std::string message, uint64_t now_ms);
	// step 4's result: the blob refused (format, sections, digest) or applied; `digest` the blob's state digest,
	// `fidelity_ok` whether the state taken again after the apply has the same zone-level sections
	void OnApplied(bool ok, const std::string &why, uint64_t digest, bool fidelity_ok, const std::string &fidelity,
	               uint64_t apply_ms, uint64_t now_ms);
	void OnCommitted(bool ok, const std::string &why, uint64_t epoch, uint64_t now_ms);
	// world answered the target's owner claim
	void OnOwnerAccepted(uint64_t now_ms);
	void OnLink(bool up, uint64_t now_ms);
	// the shadow's zone thread ended (a crash, a stop) while the move ran
	void OnZoneGone(const std::string &why, uint64_t now_ms);
	void Tick(uint64_t now_ms);

	TargetStage Stage() const { return m_stage; }
	bool        Ended() const { return m_stage == TargetStage::Done || m_stage == TargetStage::Aborted; }
	bool        Committed() const { return m_epoch_new != 0; }
	uint32_t    MoveId() const { return m_id; }
	const Prepare &Prep() const { return m_prepare; }
	const Timings &Times() const { return m_times; }

private:
	void Abort(const std::string &reason, uint64_t now_ms, bool tell_source);
	void Finish(uint64_t now_ms);
	void SendOwnerAck(uint64_t now_ms);
	nlohmann::json Result(bool ok, const std::string &reason) const;

	uint32_t    m_id;
	Prepare     m_prepare;
	TargetIo   &m_io;
	TargetStage m_stage = TargetStage::Starting;
	Timings     m_times;
	bool        m_final_announced = false; // move.state {final} came: the next blob is the final
	uint64_t    m_deadline_left_ms = 0;
	uint32_t    m_retention_remaining_ms = 0; // control retention carried from the source's final state
	uint64_t    m_final_at_ms = 0;          // when the final arrived (its budget counts from here)
	uint64_t    m_step_ms = 0;
	uint64_t    m_start_ms = 0;
	uint64_t    m_epoch_new = 0;
	uint64_t    m_run_ms = 0;
	bool        m_end_forward = false;
	bool        m_owner_accepted = false;
	bool        m_link_up = true;
	uint64_t    m_forwards = 0;
	bool        m_ack_sent = false;
	std::optional<std::string> m_pending_first; // the first full, before the shadow was up
	std::deque<std::pair<uint16_t, std::string>> m_early_forwards; // before step 7 (kept in order)
};

// ---------------------------------------------------------------------------------------------------------------------
// zone-state.md 7.6 step 6: references to players parked by character id (or, for a player's pet or bot, by uid)
// until the player arrives on the target, or ZoneState:ResumeWaitSeconds passes.

struct ParkedRef {
	uint32_t character_id = 0; // a player (0: a companion, by uid)
	uint64_t uid          = 0; // the mob's saved uid
	uint16_t entity_id    = 0; // its saved entity id (logs)
};
bool operator<(const ParkedRef &a, const ParkedRef &b);

enum class ParkKind : uint8_t {
	Hate,   // an NPC's hate entry (with its values)
	Feign,  // an NPC's feign memory
	Target, // an NPC's target
	Caster, // the caster of a buff on an NPC (slot)
};
const char *ParkKindName(ParkKind k);

struct Parked {
	ParkKind  kind = ParkKind::Hate;
	uint64_t  npc_uid = 0;  // the NPC the reference is on
	ParkedRef who;
	// Hate: the entry's values; Caster: the buff slot in `slot`
	int64_t   hate   = 0;
	int64_t   damage = 0;
	bool      frenzy = false;
	uint32_t  oor_count = 0;
	uint32_t  age_ms = 0;
	uint32_t  order  = 0; // the entry's place in its saved list
	int32_t   slot   = -1;
};

class ParkedRefs {
public:
	void Clear();
	void Park(Parked p, uint64_t until_ms);
	// Everything parked for this character (its own entries) and, for companions, their uids: taken out
	std::vector<Parked> TakeCharacter(uint32_t character_id);
	std::vector<Parked> TakeUid(uint64_t uid);
	// Entries past their time: taken out
	std::vector<Parked> Expire(uint64_t now_ms);
	// The NPCs with a parked hate entry (they hold their place while their hate list is empty otherwise)
	bool HoldsNpc(uint64_t npc_uid) const { return m_hold.count(npc_uid) != 0; }
	size_t Size() const { return m_items.size(); }
	bool   Empty() const { return m_items.empty(); }
	std::set<uint32_t> Characters() const;

private:
	void Recount();
	struct Item {
		Parked   p;
		uint64_t until_ms = 0;
	};
	std::vector<Item>            m_items;
	std::map<uint64_t, uint32_t> m_hold; // npc uid -> parked hate entries
};

// zone-state.md 7.3 with 7.6: a forwarded world message aimed at one character the move brings (a tell, a cross-zone
// signal by character) is kept on the target until that character arrives. Who it names: character id, or name.
struct ForwardAim {
	uint32_t    character_id = 0;
	std::string name;
	bool empty() const { return character_id == 0 && name.empty(); }
};
ForwardAim AimOf(uint16_t opcode, std::string_view message);

// ---------------------------------------------------------------------------------------------------------------------
// The move's digest check (zone-state.md 5.3 with 7.6): per section of a state, the records' digest. The sections that
// describe the zone without its players are compared after a load (a "fidelity" check); the players' sections and those
// that name players (buffs, hate, AI, the ids a player held) differ by design in the loading-screen move.
bool        PlayerFreeSection(uint16_t section);
// What differs between the sections of two states (section ids with their digests), for the player-free sections
std::string FidelityDiff(const std::map<uint16_t, uint64_t> &sent, const std::map<uint16_t, uint64_t> &now);

} // namespace hs::zone_move
