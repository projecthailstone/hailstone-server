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

// hs-control's WebSocket (docs/server/management.md, "WebSocket"; slice M7): who is connected, what each socket
// subscribed to, and the events sent to them. Everything here runs on the event loop's thread; nothing touches a
// socket (http/server.cpp does, through the send and close functions each connection gives).
//
// Client to server:  {"type": "subscribe", "topics": ["jobs/17", "world"], "from": {"jobs/17": 1234}}
//                    {"type": "unsubscribe", "topics": ["jobs/17"]}
//                    {"type": "ping"}
// Server to client:  {"type": "event", "topic": "...", "data": {...}}
//                    {"type": "subscribed", "topics": [...], "refused": [{"topic": ..., "why": ...}]}
//                    {"type": "pong"} and {"type": "error", "message": "..."}
//
// Topics: "world" and "content.version" (status.read), "changesets" (changes.read), "audit" (audit.read),
// "processes" (cluster.read; slice D5-4a: {"op": "proc.exit"|"node.hello"|"node.lost", ...}), "cluster"
// (cluster.read; slice H5-7: {"op": "host.hello"|"host.lost"|"host.drain"|"host.undrain"|"host.failed"|"placement"|
// "zone.isolate"|"zone.clear"|"zone.started"|"zone.stopped"|..., ...}), and
// "live/positions/<host>/<zone>/<instance_id>" (live.positions.read), "live/play/<host>/<zone>/<boot-token>"
// (live.positions.read + cluster.manage), and
// "jobs/<id>" (the job's owner, or audit.read; Jobs::MayRead). A job's output streams from the byte offset asked
// for in "from" (0 by default), in pieces of at most 64 KiB, and ends with one event whose "finished" is true and
// which carries the result.

#include "hs-control/auth/service.h"

#include "common/json/json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::control {
class Jobs;
}

namespace hs::control::ws {

constexpr size_t   kMaxMessageBytes = 64u * 1024u; // a client message (the server's own are not limited by it)
constexpr size_t   kMaxTopics       = 64;          // per socket
constexpr size_t   kMaxTopicBytes   = 192;         // boot-bound live Play topic includes a UUID token
constexpr size_t   kJobChunkBytes   = 64u * 1024u; // job output per event
constexpr uint16_t kCloseSessionEnded = 4401;      // logout, expiry, a disabled account, a revoked token
constexpr uint16_t kClosePolicy       = 1008;      // a message the server does not take

// --- Messages ---

struct ClientMessage {
	std::string                     type; // subscribe, unsubscribe, ping
	std::vector<std::string>        topics;
	std::map<std::string, uint64_t> from; // job topic -> byte offset to stream from
};
// nullopt (and `error`) for anything that is not one of the messages above.
std::optional<ClientMessage> ParseClientMessage(std::string_view text, std::string& error);

// {"type": "event", "topic": ..., "data": ...}
std::string EventText(const std::string& topic, const nlohmann::json& data);

struct LivePositionsKey {
	std::string host;
	std::string zone;
	uint32_t    instance_id = 0;
};
std::optional<LivePositionsKey> ParseLivePositionsTopic(std::string_view topic);
struct LivePlayKey { std::string host; std::string zone; std::string token; };
std::optional<LivePlayKey> ParseLivePlayTopic(std::string_view topic);
bool HasMatchingLivePositionTopic(const std::set<std::string>& topics, const LivePlayKey& play);
bool HasNewLivePositionsSubscriber(const std::set<uint64_t>& previous, const std::set<uint64_t>& current);
// Validate packed actor rows before converting IDs to uint32: reject malformed, zero, out-of-range,
// duplicate IDs and snapshots larger than the zone capture bound.
std::optional<std::map<uint32_t, nlohmann::json>> ParseLivePositionRows(const nlohmann::json& rows);
bool LivePositionRowsMatchRequest(const std::map<uint32_t, nlohmann::json>& rows, bool combat, bool health);
struct LivePositionFrame {
	uint32_t seq = 0;
	bool full = false;
	std::map<uint32_t, nlohmann::json> changes;
	std::set<uint32_t> removed;
};
std::optional<LivePositionFrame> ParseLivePositionFrame(const nlohmann::json& value);

// Whether a caller may subscribe to a topic: "" when allowed, else why not. A job topic asks `jobs` (null: no jobs).
std::string TopicRefusal(const std::string& topic, const auth::Caller& caller, const Jobs* jobs,
	const std::set<std::string>* live_position_hosts = nullptr);

// "jobs/17" -> 17; nullopt for anything else.
std::optional<uint64_t> JobTopicId(std::string_view topic);

// --- The job stream ---

// What one subscriber of jobs/<id> has been sent.
struct JobCursor {
	uint64_t    job    = 0;
	size_t      offset = 0;     // the next output byte to send
	std::string state;          // the state last sent ("" before the first event)
	bool        done   = false; // the finished event was sent: nothing more comes
};

// The cursor's next event, or nullopt when nothing changed since the last one: {"state", "finished", "offset" (where
// this output starts), "output", "next" (where the next starts), "truncated", and "result" when finished}. The
// finished event comes only after all the output was sent; after it the cursor is done. A job that is gone (pruned)
// gives one event {"state": "gone", "finished": true} and the cursor is done.
std::optional<nlohmann::json> NextJobEvent(const Jobs& jobs, JobCursor& cursor, size_t max_chunk = kJobChunkBytes);

// --- The hub ---

class Hub {
public:
	using SendFn  = std::function<void(const std::string& text)>;
	using CloseFn = std::function<void(uint16_t code, const std::string& reason)>;

	explicit Hub(const Jobs* jobs = nullptr) : m_jobs(jobs) {}
	void SetLivePositionHosts(std::set<std::string> hosts) { m_live_position_hosts = std::move(hosts); }

	// A socket that passed its ticket. Returns its id (never 0).
	uint64_t Add(auth::Caller caller, SendFn send, CloseFn close);
	// The socket closed (by either side). Unknown ids are ignored.
	void     Remove(uint64_t id);
	// A text message from the client. Bad messages get an error answer; a message over kMaxMessageBytes closes
	// the socket (the transport also refuses them).
	void     OnText(uint64_t id, std::string_view text);

	// Sends an event to every socket subscribed to `topic` (and still allowed it).
	void Publish(const std::string& topic, const nlohmann::json& data);
	// Sends job output to job subscribers; call often (every 250 ms).
	void PumpJobs();

	// Closes every socket of a session or token (Caller::Key()): logout.
	void CloseKey(const std::string& key, uint16_t code, const std::string& reason);
	// The re-check of every socket's caller (a worker runs Revalidate): nullopt closes the socket with
	// kCloseSessionEnded; a caller whose permissions changed loses the topics it may no longer read.
	void UpdateCaller(uint64_t id, const std::optional<auth::Caller>& caller);
	// Play grants require recent authorization. Drop only Play topics when the auth store cannot be checked.
	void DropLivePlayTopics(uint64_t id);
	// Retire one boot-bound Play topic across every socket and notify its subscribers.
	void RetireLivePlayTopic(const std::string& topic);

	std::vector<std::pair<uint64_t, auth::Caller>> Callers() const;
	size_t Count() const { return m_conns.size(); }
	bool   HasSubscribers(const std::string& topic) const;
	std::set<std::string> TopicsOf(uint64_t id) const;

private:
	struct Conn {
		auth::Caller                       caller;
		SendFn                             send;
		CloseFn                            close;
		std::set<std::string>              topics;
		std::map<std::string, JobCursor>   jobs; // job topic -> cursor
	};
	void Subscribe(Conn& c, const ClientMessage& m);
	void Close(uint64_t id, uint16_t code, const std::string& reason);
	void Send(Conn& c, const std::string& text);

	const Jobs*              m_jobs;
	std::set<std::string>    m_live_position_hosts;
	std::map<uint64_t, Conn> m_conns;
	uint64_t                 m_next = 1;
};

} // namespace hs::control::ws
