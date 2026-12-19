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

// Crash takeover (docs/server/zone-state.md 9, 10, 11.4; slice S5-20): the message and hs-control's decision.
//
//   hs-control -> backup host   zone.takeover {zone, zone_id, instance_id, is_static, epoch, require_expired,
//                               from_host, cause, takeover_id, detected_ms} on the host's ZoneHost link (port 3011):
//                               load the zone from the copy this host keeps of it (S5-19's record map) and run it.
//                               Answered once the zone runs here (ok) or the takeover failed (reason): TakeoverResult.
//   hs-control -> "cluster"     zone.takeover events (the WebSocket topic): asked, done, given up
//
// The decision (Decider) is hs-control's alone, so two backups never both take a zone over (9.1). It never acts on a
// missed heartbeat: a zone is taken over only when its primary host's process has exited (hs-node's proc.exit, or the
// host said hello again with another pid) or the zone's owner lease has expired in the DB (hs_zone_owner, read by
// hs-control). The take itself is the backup's: epoch E -> E+1 only WHERE epoch = E (and, when the decision came
// from the lease alone, only WHERE the lease has expired), so a decision that raced a live owner changes nothing.
//
// What makes a zone a candidate:
//   lost       the primary's host link dropped (the host died, hangs, or is cut from hs-control): the lease decides,
//              unless hs-node reports the exit first; the host saying hello again with the same pid cancels it
//   exited     hs-node's proc.exit for the primary's process (or a hello with a new pid): taken over at once
//   abandoned  the zone stopped itself with Stop{abandon} on a live host (its lease lapsed: cut from the DB, 9.3; or its
//              epoch moved): the lease decides; a zone that runs again somewhere cancels it
// The backup is the one hs-control last named for the zone (zone.backup, S5-19); with no connected backup there is no
// takeover (world boots the zone fresh at the next zone-in, as before step 5).
//
// The crash-loop ladder (11.3, isolation hosts, rollback loads) is S5-21's: every takeover here is rung 1.

#include "common/json/json.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hs::zone_state { struct Header; }

namespace hs::zone_copy {
struct Assignment;
}

namespace hs::zone_takeover {

namespace op {
inline constexpr const char *kZoneTakeover = "zone.takeover"; // hs-control -> host (request); also the cluster event
} // namespace op

enum class Cause : uint8_t { Lost = 1, Exited = 2, Abandoned = 3 };
const char *CauseName(Cause c); // "lost", "exited", "abandoned"
bool        ParseCause(const std::string &name, Cause &out);

struct Request {
	std::string zone;
	uint32_t    zone_id         = 0;
	uint32_t    instance_id     = 0;
	bool        is_static       = false;
	uint64_t    epoch           = 0;     // the owner row's epoch hs-control read: the take is E -> E+1 WHERE epoch = E
	bool        require_expired = false; // the take also needs lease_until passed (a decision from the lease alone)
	std::string from_host;               // the primary that is gone
	Cause       cause           = Cause::Lost;
	uint32_t    takeover_id     = 0;
	uint64_t    detected_ms     = 0;     // hs-control: from the first sign to the decision
};
bool MatchesCopy(const Request &r, const std::string &source, const hs::zone_state::Header &header);
nlohmann::json RequestJson(const Request &r);
bool           ParseRequest(const nlohmann::json &body, Request &out, std::string &error);

// The backup's answer. Timings in ms from the request's arrival on the host.
struct Result {
	bool        ok = false;
	std::string reason;          // why not
	uint64_t    epoch        = 0; // the zone's new epoch
	uint32_t    uid_era      = 0;
	uint64_t    seq          = 0; // the copy's seq (the snapshot the zone was loaded from)
	uint64_t    digest       = 0;
	uint32_t    players      = 0; // players the copy carried (held for their resume or zone-in)
	uint32_t    leases_moved = 0; // hs_character_online rows moved to this host's holder
	uint32_t    effects      = 0; // hs_zone_effects rows applied above the copy's seq (notes of the restore)
	uint32_t    credits      = 0; // reward credits armed (10.3)
	uint64_t    boot_ms      = 0; // the zone booted (frozen)
	uint64_t    take_ms      = 0; // the epoch taken and the leases moved
	uint64_t    load_ms      = 0; // the copy loaded and the effects applied
	uint64_t    total_ms     = 0; // the request to the zone running
};
nlohmann::json ResultJson(const Result &r);
bool           ParseResult(const nlohmann::json &body, Result &out);

// hs_zone_owner as hs-control read it
struct OwnerRow {
	bool        read  = false; // false: the read failed (tried again)
	bool        found = false;
	uint64_t    epoch = 0;
	std::string host;
	bool        live  = false; // lease_until is still ahead of the DB's NOW(3)
};

// hs-control's decision. Pure: the caller passes the clock (ms), feeds it the hosts, the assignments it sent and the
// events, carries out the actions Tick returns and reports their outcome.
class Decider {
public:
	static constexpr uint64_t kReadFastMs     = 250;   // the owner row read this often for the first kFastWindowMs
	static constexpr uint64_t kReadSlowMs     = 2000;  // then this often (a host cut from hs-control but not the DB)
	static constexpr uint64_t kFastWindowMs   = 15000;
	static constexpr uint64_t kAnswerWaitMs   = 30000; // a takeover not answered in this long is given up
	static constexpr size_t   kHistoryKept    = 20;

	struct Action {
		enum class Kind : uint8_t {
			ReadLease, // read the zone's owner row; answer with LeaseRead(key, ...)
			Takeover,  // send `request` to `backup`; answer with Answered(key, ...)
			GaveUp,    // no takeover (logged and published): `note` says why
		};
		Kind        kind = Kind::ReadLease;
		std::string key;      // zone@instance
		std::string backup;
		Request     request;
		std::string note;
	};

	// The hosts as hs-control's host links have them (HostLinks::Json()["hosts"]: host, connected, pid, zones) and the
	// assignments it sent (S5-19's zone.backup, by primary). Learns which zone runs where with which backup; cancels a
	// candidate (not yet asked) whose zone runs on a connected host again.
	void Observe(const nlohmann::json &hosts, const std::vector<hs::zone_copy::Assignment> &sent, uint64_t now_ms);
	// HostLinks' host.lost
	void HostLost(const std::string &host, uint64_t now_ms);
	// HostLinks' host.hello: the same pid (a link that came back) cancels a lost candidate; another pid means the
	// process that ran the zones is gone (hs-node restarted it)
	void HostHello(const std::string &host, int pid, uint64_t now_ms);
	// hs-node's proc.exit of the host's process (`pid` 0: unknown)
	void ProcExit(const std::string &host, int pid, const std::string &reason, uint64_t now_ms);
	// zone.stopped from a host: kind "abandon" on the primary makes a candidate; any other kind (a clean stop, a move
	// out) forgets the zone there (it was saved, or runs elsewhere)
	void ZoneStopped(const std::string &host, const std::string &zone, uint32_t instance_id, const std::string &kind,
		uint64_t now_ms);
	// The answers to the actions
	void LeaseRead(const std::string &key, const OwnerRow &row, uint64_t now_ms);
	void Answered(const std::string &key, const Result &result, bool answered, const std::string &error, uint64_t now_ms);

	std::vector<Action> Tick(uint64_t now_ms, uint64_t exit_grace_ms = 0);

	// The candidates and the last outcomes (GET cluster's "takeovers", #zonestate-free diagnostics)
	nlohmann::json Json(uint64_t now_ms) const;
	size_t Candidates() const { return m_cand.size(); }
	bool   IsCandidate(const std::string &key) const { return m_cand.count(key) != 0; }
	// What hs-control knows of a zone (tests)
	bool   Knows(const std::string &key) const { return m_known.count(key) != 0; }

	static std::string Key(const std::string &zone, uint32_t instance_id);

private:
	struct Known {
		std::string zone;
		uint32_t    zone_id     = 0;
		uint32_t    instance_id = 0;
		bool        is_static   = false;
		std::string primary;
		int         primary_pid = 0;
		std::string backup;
	};
	struct Candidate {
		Known       k;
		Cause       cause   = Cause::Lost;
		bool        exited  = false;
		uint64_t    since_ms = 0;
		bool        reading  = false;
		uint64_t    next_read_ms = 0;
		bool        have_row = false;
		OwnerRow    row;
		bool        first_epoch_set = false;
		uint64_t    first_epoch = 0;
		bool        asked    = false;
		uint64_t    asked_ms = 0;
		uint32_t    id       = 0;
		bool        waiting_logged = false;
	};
	void Candidate_(const Known &k, Cause cause, bool exited, uint64_t now_ms);
	void Done(const std::string &key, const Candidate &c, bool ok, const std::string &what, uint64_t now_ms);

	std::map<std::string, Known>     m_known;     // by zone@instance
	std::map<std::string, Candidate> m_cand;      // by zone@instance
	std::set<std::string>            m_connected; // hosts connected at the last Observe
	std::map<std::string, int>       m_pids;      // host -> the pid of its last hello
	std::deque<nlohmann::json>       m_history;   // newest first
	uint32_t                         m_next_id = 1;
};

} // namespace hs::zone_takeover
